#!/usr/bin/env python3
"""
Comprehensive unit tests for OunceVault MTP engine & HTTP server.
Simulates libhaze's exact USB Bulk MTP responder (including 4 MiB buffer,
strict short-packet EOT detection, ZLP termination, and >4 GiB 0xFFFFFFFF framing).
"""

from __future__ import annotations

import io
import json
import os
import struct
import sys
import tempfile
import threading
import unittest
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import mtp_engine as mtp
import app_server


class VirtualStream:
    """Fast zero-allocation virtual stream for testing 5 GiB / 25 GiB MTP transfers."""

    def __init__(self, total_size: int, pattern: bytes = b"OV26"):
        self.total_size = total_size
        self.pos = 0
        self._block = pattern * ((4 * 1024 * 1024) // len(pattern))

    def read(self, n: int = -1) -> bytes:
        if self.pos >= self.total_size:
            return b""
        if n < 0 or n > self.total_size - self.pos:
            n = self.total_size - self.pos
        self.pos += n
        if n <= len(self._block):
            return self._block[:n]
        return self._block * (n // len(self._block)) + self._block[: n % len(self._block)]


class MockOunceVaultTransport(mtp.BulkTransport):
    """
    Faithful mock of OunceVault's libhaze PtpResponder over USB Bulk endpoints.
    Enforces libhaze's exact framing rules:
      - Command phase, optional Data OUT phase, optional Data IN phase, Response phase.
      - Strictly checks that Data OUT transfers ending on wMaxPacketSize receive a ZLP!
      - Strictly checks that 12-byte Data header is NOT sent as a standalone short packet
        when payload > 0!
      - Tracks huge (>4 GiB) files without storing 25 GiB in RAM.
    """

    def __init__(self, wMaxPacketSize: int = 512):
        self.wMaxPacketSize = wMaxPacketSize
        self.session_open = False
        self.storages = {
            0xFFFFFFFE: {
                "desc": "1: Project Spider (NAND)",
                "vol": "spider:",
                "max": 238 * (1024 ** 3),
                "free": 86 * (1024 ** 3),
            },
            0xFFFFFFFD: {
                "desc": "2: SD Card",
                "vol": "sdmc:",
                "max": 512 * (1024 ** 3),
                "free": 120 * (1024 ** 3),
            },
        }
        self.next_handle = 10
        # handle -> dict(storage_id, parent, name, is_folder, size, data_or_none)
        self.objects = {}
        self._seed_initial_objects()

        # Protocol state machine
        self._phase = "cmd"  # cmd | data_out | need_zlp_out
        self._cur_cmd = None
        self._cur_trans_id = 0
        self._cur_params = ()
        self._data_out_buf = bytearray()
        self._data_out_wire_total = 0
        self._data_out_hdr_len = 0
        self._data_out_payload_bytes = 0
        self._data_out_streaming = False
        self._pending_send_handle = None
        self._pending_send_expected_size = None
        self._in_queue = []  # list of bytes packets for ep_in.read()
        self.zlp_received_count = 0
        self.last_send_object_hdr_len = None
        self.last_prop_list_size = None

    def _seed_initial_objects(self):
        h1 = self._alloc_handle()
        self.objects[h1] = {
            "storage_id": 0xFFFFFFFE,
            "parent": mtp.ROOT_PARENT,
            "name": "games",
            "is_folder": True,
            "size": 0,
            "data": None,
        }
        h2 = self._alloc_handle()
        self.objects[h2] = {
            "storage_id": 0xFFFFFFFE,
            "parent": h1,
            "name": "Zelda_TOTK.nup",
            "is_folder": False,
            "size": 16 * (1024 ** 3) + 12345,  # >4 GiB!
            "data": None,
        }

    def _alloc_handle(self) -> int:
        h = self.next_handle
        self.next_handle += 1
        return h

    def _enqueue_container(self, ctype: int, code: int, trans_id: int, payload: bytes, force_len: int | None = None):
        wire_len = force_len if force_len is not None else (mtp.BULK_HEADER_LEN + len(payload))
        pkt = mtp.pack_container_header(wire_len, ctype, code, trans_id) + payload
        self._in_queue.append(pkt)
        # libhaze PtpDataBuilder::Commit sends a ZLP when transmitted size is aligned to 512
        if len(pkt) % 512 == 0:
            self._in_queue.append(b"")

    def _enqueue_response(self, code: int, trans_id: int, params: tuple[int, ...] = ()):
        payload = b"".join(struct.pack("<I", p & 0xFFFFFFFF) for p in params)
        self._enqueue_container(mtp.CONTAINER_RESPONSE, code, trans_id, payload)

    def read(self, size: int, timeout_ms: int = mtp.DEFAULT_TIMEOUT_MS) -> bytes:
        if not self._in_queue:
            raise AssertionError("Mock USB IN queue is empty!")
        pkt = self._in_queue.pop(0)
        if len(pkt) <= size:
            return pkt
        self._in_queue.insert(0, pkt[size:])
        return pkt[:size]

    def write(self, data: bytes, timeout_ms: int = mtp.DEFAULT_TIMEOUT_MS) -> int:
        if self._phase == "need_zlp_out":
            if len(data) != 0:
                raise AssertionError(f"Expected 0-byte ZLP, got {len(data)} bytes")
            self.zlp_received_count += 1
            self._finish_data_out()
            return 0

        if self._phase == "cmd":
            if len(data) == 0:
                # Trailing ZLP after a command packet whose length was a multiple of wMaxPacketSize
                self.zlp_received_count += 1
                return 0
            length, ctype, code, trans_id = mtp.unpack_container_header(data)
            assert ctype == mtp.CONTAINER_COMMAND, f"Expected COMMAND, got {ctype}"
            params = tuple(
                struct.unpack_from("<I", data, off)[0]
                for off in range(mtp.BULK_HEADER_LEN, length, 4)
            )
            self._handle_command(code, trans_id, params)
            return len(data)

        if self._phase == "data_out":
            if len(data) == 0:
                self.zlp_received_count += 1
                self._finish_data_out()
                return 0

            if self._data_out_wire_total == 0:
                length, ctype, code, trans_id = mtp.unpack_container_header(data)
                assert ctype == mtp.CONTAINER_DATA
                assert code == self._cur_cmd
                assert trans_id == self._cur_trans_id
                self._data_out_hdr_len = length
                if code == mtp.OP_SEND_OBJECT:
                    self.last_send_object_hdr_len = length
                    self._data_out_streaming = True
                    # Catch the standalone 12-byte header bug!
                    if (
                        self._pending_send_expected_size is not None
                        and self._pending_send_expected_size > 0
                        and len(data) == mtp.BULK_HEADER_LEN
                    ):
                        raise AssertionError(
                            "BUG: 12-byte SendObject Data header sent as a standalone short packet!"
                        )
                payload_part = data[mtp.BULK_HEADER_LEN :]
                self._data_out_wire_total = len(data)
                self._data_out_payload_bytes = len(payload_part)
                if not self._data_out_streaming or (
                    self._pending_send_expected_size is not None
                    and self._pending_send_expected_size <= 8 * 1024 * 1024
                ):
                    self._data_out_buf.extend(payload_part)
            else:
                self._data_out_wire_total += len(data)
                self._data_out_payload_bytes += len(data)
                if not self._data_out_streaming or (
                    self._pending_send_expected_size is not None
                    and self._pending_send_expected_size <= 8 * 1024 * 1024
                ):
                    self._data_out_buf.extend(data)

            # Determine if this Bulk OUT write ended the USB transfer (short packet)
            is_short = (len(data) % self.wMaxPacketSize) != 0
            if is_short:
                self._finish_data_out()
            else:
                # Could be more chunks OR could need ZLP if at exact expected length
                if self._data_out_hdr_len != mtp.SIZE_32BIT_SENTINEL:
                    if self._data_out_wire_total == self._data_out_hdr_len:
                        self._phase = "need_zlp_out"
                elif (
                    self._pending_send_expected_size is not None
                    and self._data_out_payload_bytes == self._pending_send_expected_size
                ):
                    self._phase = "need_zlp_out"
            return len(data)

        raise AssertionError(f"Unknown phase {self._phase}")

    def _begin_data_out(self, code: int, trans_id: int, params: tuple[int, ...]):
        self._phase = "data_out"
        self._cur_cmd = code
        self._cur_trans_id = trans_id
        self._cur_params = params
        self._data_out_buf = bytearray()
        self._data_out_wire_total = 0
        self._data_out_hdr_len = 0
        self._data_out_payload_bytes = 0
        self._data_out_streaming = False

    def _finish_data_out(self):
        code = self._cur_cmd
        tid = self._cur_trans_id
        params = self._cur_params
        payload = bytes(self._data_out_buf)
        total_payload = self._data_out_payload_bytes
        self._phase = "cmd"

        if code == mtp.OP_SEND_OBJECT_INFO:
            sid, parent = params[0], params[1]
            obj_fmt = struct.unpack_from("<H", payload, 4)[0]
            comp_sz = struct.unpack_from("<I", payload, 8)[0]
            name, _ = mtp.decode_ptp_string(payload, 52)
            h = self._alloc_handle()
            is_folder = obj_fmt == mtp.FMT_ASSOCIATION
            self.objects[h] = {
                "storage_id": sid,
                "parent": parent,
                "name": name,
                "is_folder": is_folder,
                "size": 0,
                "data": b"" if not is_folder else None,
            }
            self._pending_send_handle = None if is_folder else h
            self._pending_send_expected_size = None if (is_folder or comp_sz == mtp.SIZE_32BIT_SENTINEL) else comp_sz
            self._enqueue_response(mtp.RESP_OK, tid, (sid, 0 if parent == mtp.ROOT_PARENT else parent, h))

        elif code == mtp.OP_MTP_SEND_OBJECT_PROP_LIST:
            sid, parent, fmt, msb, lsb = params
            sz64 = (msb << 32) | lsb
            (nprops,) = struct.unpack_from("<I", payload, 0)
            off = 4
            filename = ""
            for _ in range(nprops):
                _oh, prop, dtype = struct.unpack_from("<IHH", payload, off)
                off += 8
                if prop == mtp.PROP_OBJECT_FILE_NAME and dtype == mtp.DTYPE_STRING:
                    filename, off = mtp.decode_ptp_string(payload, off)
                elif prop == mtp.PROP_OBJECT_SIZE and dtype == mtp.DTYPE_U64:
                    (psz,) = struct.unpack_from("<Q", payload, off)
                    off += 8
                    if psz > sz64:
                        sz64 = psz
            self.last_prop_list_size = sz64
            h = self._alloc_handle()
            is_folder = fmt == mtp.FMT_ASSOCIATION
            self.objects[h] = {
                "storage_id": sid,
                "parent": parent,
                "name": filename,
                "is_folder": is_folder,
                "size": 0,
                "data": b"" if not is_folder else None,
            }
            self._pending_send_handle = None if is_folder else h
            self._pending_send_expected_size = sz64
            self._enqueue_response(mtp.RESP_OK, tid, (sid, 0 if parent == mtp.ROOT_PARENT else parent, h))

        elif code == mtp.OP_SEND_OBJECT:
            h = self._pending_send_handle
            assert h is not None
            obj = self.objects[h]
            obj["size"] = total_payload
            obj["data"] = payload if total_payload <= 8 * 1024 * 1024 else None
            self._pending_send_handle = None
            self._pending_send_expected_size = None
            self._enqueue_response(mtp.RESP_OK, tid)

        elif code == mtp.OP_MTP_SET_OBJECT_PROP_VALUE:
            h, prop = params[0], params[1]
            assert prop == mtp.PROP_OBJECT_FILE_NAME
            new_name, _ = mtp.decode_ptp_string(payload, 0)
            self.objects[h]["name"] = new_name
            self._enqueue_response(mtp.RESP_OK, tid)

    def _handle_command(self, code: int, tid: int, params: tuple[int, ...]):
        if code == mtp.OP_OPEN_SESSION:
            self.session_open = True
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_CLOSE_SESSION:
            self.session_open = False
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_DEVICE_INFO:
            ops = [
                mtp.OP_GET_DEVICE_INFO, mtp.OP_OPEN_SESSION, mtp.OP_CLOSE_SESSION,
                mtp.OP_GET_STORAGE_IDS, mtp.OP_GET_STORAGE_INFO, mtp.OP_GET_OBJECT_HANDLES,
                mtp.OP_GET_OBJECT_INFO, mtp.OP_GET_OBJECT, mtp.OP_DELETE_OBJECT,
                mtp.OP_SEND_OBJECT_INFO, mtp.OP_SEND_OBJECT, mtp.OP_MTP_SEND_OBJECT_PROP_LIST,
            ]
            payload = (
                struct.pack("<HIH", 100, 6, 100)
                + mtp.encode_ptp_string("microsoft.com: 1.0;")
                + struct.pack("<H", 0)
                + struct.pack(f"<I{len(ops)}H", len(ops), *ops)
                + struct.pack("<IIII", 0, 0, 0, 0)
                + mtp.encode_ptp_string("Nintendo")
                + mtp.encode_ptp_string("Nintendo Switch")
                + mtp.encode_ptp_string("23.0.1")
                + mtp.encode_ptp_string("OV2026")
            )
            self._enqueue_container(mtp.CONTAINER_DATA, code, tid, payload)
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_STORAGE_IDS:
            sids = list(self.storages.keys())
            payload = struct.pack(f"<I{len(sids)}I", len(sids), *sids)
            self._enqueue_container(mtp.CONTAINER_DATA, code, tid, payload)
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_STORAGE_INFO:
            st = self.storages[params[0]]
            payload = (
                struct.pack("<HHHQQI", 3, 2, 0, st["max"], st["free"], 0)
                + mtp.encode_ptp_string(st["desc"])
                + mtp.encode_ptp_string(st["vol"])
            )
            self._enqueue_container(mtp.CONTAINER_DATA, code, tid, payload)
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT_HANDLES:
            sid, _fmt, parent = params
            hs = [h for h, o in self.objects.items() if o["storage_id"] == sid and o["parent"] == parent]
            payload = struct.pack(f"<I{len(hs)}I", len(hs), *hs)
            self._enqueue_container(mtp.CONTAINER_DATA, code, tid, payload)
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT_INFO:
            o = self.objects[params[0]]
            sz32 = mtp.SIZE_32BIT_SENTINEL if o["size"] >= mtp.SIZE_32BIT_SENTINEL else o["size"]
            payload = (
                struct.pack(
                    "<IHHIHIIIIIIIHII",
                    o["storage_id"],
                    mtp.FMT_ASSOCIATION if o["is_folder"] else mtp.FMT_UNDEFINED,
                    0, sz32, 0, 0, 0, 0, 0, 0, 0,
                    0 if o["parent"] == mtp.ROOT_PARENT else o["parent"],
                    mtp.ASSOC_GENERIC_FOLDER if o["is_folder"] else mtp.ASSOC_UNDEFINED,
                    0, 0,
                )
                + mtp.encode_ptp_string(o["name"])
                + mtp.encode_ptp_string("")
                + mtp.encode_ptp_string("")
                + mtp.encode_ptp_string("")
            )
            self._enqueue_container(mtp.CONTAINER_DATA, code, tid, payload)
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_MTP_GET_OBJECT_PROP_VALUE:
            o = self.objects[params[0]]
            assert params[1] == mtp.PROP_OBJECT_SIZE
            payload = struct.pack("<Q", o["size"])
            self._enqueue_container(mtp.CONTAINER_DATA, code, tid, payload)
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT:
            o = self.objects[params[0]]
            self._enqueue_container(mtp.CONTAINER_DATA, code, tid, o["data"] or b"")
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_DELETE_OBJECT:
            del self.objects[params[0]]
            self._enqueue_response(mtp.RESP_OK, tid)
        elif code in (
            mtp.OP_SEND_OBJECT_INFO,
            mtp.OP_MTP_SEND_OBJECT_PROP_LIST,
            mtp.OP_SEND_OBJECT,
            mtp.OP_MTP_SET_OBJECT_PROP_VALUE,
        ):
            self._begin_data_out(code, tid, params)
        else:
            self._enqueue_response(mtp.RESP_OPERATION_NOT_SUPPORTED, tid)


class TestMtpEngine(unittest.TestCase):
    def test_session_storages_listing_and_64bit_size(self):
        tr = MockOunceVaultTransport()
        client = mtp.MtpClient(transport=tr)
        info = client.connect()
        self.assertEqual(info.manufacturer, "Nintendo")
        self.assertEqual(info.model, "Nintendo Switch")

        storages = client.get_storages()
        self.assertEqual(len(storages), 2)
        self.assertEqual(storages[0].storage_id, 0xFFFFFFFE)
        self.assertEqual(storages[0].description, "1: Project Spider (NAND)")
        self.assertEqual(storages[1].storage_id, 0xFFFFFFFD)

        root = client.list_dir(0xFFFFFFFE, mtp.ROOT_PARENT)
        self.assertEqual(len(root), 1)
        self.assertTrue(root[0].is_folder)
        self.assertEqual(root[0].name, "games")

        # Inside games: >4 GiB file should report exact 64-bit size via GetObjectPropValue
        games = client.list_dir(0xFFFFFFFE, root[0].handle)
        self.assertEqual(len(games), 1)
        self.assertEqual(games[0].size, 16 * (1024 ** 3) + 12345)
        client.close()
        self.assertFalse(tr.session_open)

    def test_folder_rename_delete_and_small_roundtrip(self):
        tr = MockOunceVaultTransport()
        client = mtp.MtpClient(transport=tr)
        client.connect()

        fh = client.create_folder(0xFFFFFFFE, mtp.ROOT_PARENT, "my_dumps")
        entries = client.list_dir(0xFFFFFFFE, mtp.ROOT_PARENT)
        self.assertIn("my_dumps", [e.name for e in entries])

        payload = b"Hello Switch 2 from Mac!" * 17
        h = client.send_stream(0xFFFFFFFE, fh, "test.bin", io.BytesIO(payload), len(payload))
        self.assertEqual(tr.objects[h]["data"], payload)

        client.rename_object(h, "renamed.bin")
        self.assertEqual(client.get_object_info(h).name, "renamed.bin")

        with tempfile.TemporaryDirectory() as td:
            dst = os.path.join(td, "downloaded.bin")
            got = client.get_file(h, dst)
            self.assertEqual(got, len(payload))
            with open(dst, "rb") as f:
                self.assertEqual(f.read(), payload)

        client.delete_object(h)
        self.assertNotIn(h, tr.objects)
        client.close()

    def test_exact_packet_multiple_zlp_hs_and_ss(self):
        for pkt_sz in (512, 1024):
            tr = MockOunceVaultTransport(wMaxPacketSize=pkt_sz)
            client = mtp.MtpClient(transport=tr)
            client.connect()
            # 12 + payload_len == pkt_sz -> exact multiple -> MUST send ZLP!
            payload = bytes(range(256)) * ((pkt_sz // 256) + 1)
            payload = payload[: pkt_sz - mtp.BULK_HEADER_LEN]
            zlp_before = tr.zlp_received_count
            h = client.send_stream(0xFFFFFFFE, mtp.ROOT_PARENT, f"zlp_{pkt_sz}.bin", io.BytesIO(payload), len(payload))
            self.assertEqual(tr.zlp_received_count, zlp_before + 1)
            self.assertEqual(tr.objects[h]["data"], payload)

            # Also verify GetObject handles Switch's trailing ZLP cleanly!
            with tempfile.TemporaryDirectory() as td:
                dst = os.path.join(td, "zlp_dl.bin")
                got = client.get_file(h, dst)
                self.assertEqual(got, len(payload))
                with open(dst, "rb") as f:
                    self.assertEqual(f.read(), payload)
            client.close()

    def test_over_4gb_and_25gb_virtual_streams(self):
        tr = MockOunceVaultTransport(wMaxPacketSize=512)
        # Use 4 MiB chunks just like real OunceVault
        client = mtp.MtpClient(transport=tr, chunk_size=4 * 1024 * 1024)
        client.connect()

        # 5 GiB + 12345 bytes (non-multiple of 512)
        size_5g = 5 * (1024 ** 3) + 12345
        progress_calls = []
        h5 = client.send_stream(
            0xFFFFFFFE,
            mtp.ROOT_PARENT,
            "BigGame_5GB.nup",
            VirtualStream(size_5g),
            size_5g,
            progress_cb=lambda d, t, m, e: progress_calls.append((d, t)),
        )
        self.assertEqual(tr.last_prop_list_size, size_5g)
        self.assertEqual(tr.last_send_object_hdr_len, mtp.SIZE_32BIT_SENTINEL)
        self.assertEqual(tr.objects[h5]["size"], size_5g)
        self.assertEqual(progress_calls[-1], (size_5g, size_5g))

        # 25 GiB - 12 bytes -> total_wire == exact multiple of 512 AND 4 MiB! Must send ZLP!
        size_25g_aligned = 25 * (1024 ** 3) - mtp.BULK_HEADER_LEN
        zlp_before = tr.zlp_received_count
        h25 = client.send_stream(
            0xFFFFFFFE,
            mtp.ROOT_PARENT,
            "HugeGame_25GB.nsz",
            VirtualStream(size_25g_aligned),
            size_25g_aligned,
        )
        self.assertEqual(tr.last_prop_list_size, size_25g_aligned)
        self.assertEqual(tr.last_send_object_hdr_len, mtp.SIZE_32BIT_SENTINEL)
        self.assertEqual(tr.objects[h25]["size"], size_25g_aligned)
        self.assertEqual(tr.zlp_received_count, zlp_before + 1)
        client.close()


class TestHttpServer(unittest.TestCase):
    def test_endpoints_and_ui(self):
        tr = MockOunceVaultTransport()
        client = mtp.MtpClient(transport=tr)
        client.connect()
        ctrl = app_server.AppController(client=client)
        srv = app_server.create_server(controller=ctrl, port=0)
        port = srv.server_address[1]
        th = threading.Thread(target=srv.serve_forever, daemon=True)
        th.start()
        try:
            base = f"http://127.0.0.1:{port}"
            # 1. HTML UI
            with urllib.request.urlopen(base + "/") as resp:
                self.assertEqual(resp.status, 200)
                body = resp.read().decode("utf-8")
                self.assertIn("OunceVault MTP", body)
                self.assertIn("data:image/jpeg;base64,", body)

            # 2. /api/status
            with urllib.request.urlopen(base + "/api/status") as resp:
                st = json.loads(resp.read().decode("utf-8"))
                self.assertTrue(st["connected"])
                self.assertEqual(len(st["storages"]), 2)

            # 3. /api/local
            with urllib.request.urlopen(base + "/api/local") as resp:
                loc = json.loads(resp.read().decode("utf-8"))
                self.assertIn("entries", loc)
                self.assertIn("shortcuts", loc)

            # 4. /api/switch/ls
            with urllib.request.urlopen(base + f"/api/switch/ls?storage_id={0xFFFFFFFE}&parent_handle={mtp.ROOT_PARENT}") as resp:
                ls = json.loads(resp.read().decode("utf-8"))
                self.assertEqual(ls["entries"][0]["name"], "games")
        finally:
            ctrl.stop()
            srv.shutdown()
            srv.server_close()




class TestDirectNupStream(unittest.TestCase):
    def test_detect_stream_storage(self):
        s1 = mtp.StorageInfo(0x00010001, "1: Project Spider (NAND)", "spider:", 64 << 30, 32 << 30)
        s2 = mtp.StorageInfo(0x00020001, "2: SD Card", "sdmc:", 128 << 30, 64 << 30)
        s3 = mtp.StorageInfo(0x00030001, "3: Direct NUP Install (Stream)", "stream:", 64 << 30, 32 << 30)
        self.assertFalse(mtp.is_stream_storage(s1))
        self.assertFalse(mtp.is_stream_storage(s2))
        self.assertTrue(mtp.is_stream_storage(s3))
        self.assertEqual(mtp.find_stream_storage([s1, s2, s3]).storage_id, 0x00030001)
        self.assertIsNone(mtp.find_stream_storage([s1, s2]))

    def test_direct_install_rejects_non_nup(self):
        tr = MockOunceVaultTransport()
        client = mtp.MtpClient(transport=tr)
        client.connect()
        ctrl = app_server.AppController(client=client)
        try:
            with tempfile.NamedTemporaryFile(suffix=".nsp") as tf:
                with self.assertRaises(mtp.MtpError):
                    ctrl.enqueue_direct_nup_install([tf.name])
        finally:
            ctrl.stop()
            client.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
