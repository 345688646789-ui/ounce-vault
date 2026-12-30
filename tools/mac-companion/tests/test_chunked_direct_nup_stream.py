#!/usr/bin/env python3
"""
Regression test for chunked Direct NUP streaming (SendPartialObject 0x95C2) to
"3: Direct NUP Install (NAND)" (stream:) and "4: Direct NUP Install (SD Card)" (streamsd:).

The mock models the Switch 2 firmware lifecycle that failed on real hardware:

  * SendObjectPropList (0x9808) declares the 64-bit size; SendObjectInfo only has a
    32-bit size and 0xFFFFFFFF means ">= 4 GiB" (unknown).
  * Every SendPartialObject does OpenFile -> WriteFile(offset) -> CloseFile.
  * CloseFile of a stream whose declared size is unknown, or whose received bytes
    reached the declared size, finishes the stream (EOF). Otherwise the stream is
    paused and kept, and the next OpenFile of the same .nup re-attaches to it.
  * A write whose offset != received bytes fails with "wrote data out of order".

Before the fix the firmware never handed the prop-list size to the stream sink, so
chunk 0's CloseFile ended the stream and chunk 1 (offset 16777216) failed.
"""

import hashlib
import io
import json
import os
import shutil
import sys
import tempfile
import unittest

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
APP_DIR = os.path.dirname(TESTS_DIR)
for p in (APP_DIR, TESTS_DIR):
    sys.path.insert(0, p)

import mtp_engine as mtp
from test_resumable_transfer import ResumableMockTransport

CHUNK = 16 * 1024 * 1024
ELDEN_RING_SIZE = 44173283560  # > 4 GiB


class FirmwareStreamMock(ResumableMockTransport):
    """Direct NUP sinks with the firmware's per-chunk Open/Write/Close lifecycle."""

    def __init__(self, propagate_declared_size=True):
        super().__init__()
        self.propagate_declared_size = propagate_declared_size
        self.streams = {}
        self.log = []
        self.declared_sizes = []
        self.partial_offsets = []
        self._declared_for_next = None
        self._declared_is_64 = False

    def _is_stream(self, sid):
        return sid in (self.STORAGE_DIRECT_NAND, self.STORAGE_DIRECT_SD)

    def _sync_resume_json_object(self, sid):
        for h, obj in list(self.objects.items()):
            if obj["storage_id"] == sid and obj["name"] == ".ov_resume.json":
                del self.objects[h]
        st = self.streams.get(sid)
        if not st or not st["paused"]:
            return
        payload = json.dumps({
            "name": st["name"],
            "total_size": st["declared"] or 0,
            "written": len(st["data"]),
            "to_sd": sid == self.STORAGE_DIRECT_SD,
            "sha256": hashlib.sha256(bytes(st["data"])).hexdigest(),
        }).encode("utf-8")
        self.add_object(sid, mtp.ROOT_PARENT, ".ov_resume.json", data=payload)

    def _finish(self, sid, st):
        if st["declared"] is None:
            st["declared"] = len(st["data"])
        ok = len(st["data"]) == st["declared"] and not st["failed"]
        st["finished"] = True
        st["paused"] = False
        if ok:
            self.completed_nup[sid] = {
                "name": st["name"], "size": len(st["data"]),
                "sha256": hashlib.sha256(bytes(st["data"])).hexdigest(),
            }
        else:
            st["failed"] = True
            self.log.append("read failed size=%d known=1 eof=1" % len(st["data"]))
        self.streams.pop(sid, None)
        self._sync_resume_json_object(sid)

    def _close(self, sid):
        st = self.streams.get(sid)
        if not st or st["finished"]:
            return
        rx = len(st["data"])
        if st["declared"] is not None and 0 < rx < st["declared"] and not st["failed"]:
            st["paused"] = True
            self.log.append("paused at %d / %d" % (rx, st["declared"]))
            self._sync_resume_json_object(sid)
            return
        self._finish(sid, st)

    def _open_write(self, sid, name):
        st = self.streams.get(sid)
        if st and st["paused"] and st["name"].lower() == name.lower() and not st["failed"]:
            st["paused"] = False
            st["attached"] = True
            self.log.append("resuming %s from byte %d" % (name, len(st["data"])))
            self._sync_resume_json_object(sid)
            return st
        if st:
            self.streams.pop(sid, None)
        decl = self._declared_for_next if self.propagate_declared_size else None
        st = {"name": name, "declared": decl, "data": bytearray(), "paused": False,
              "finished": False, "failed": False, "attached": False}
        self.streams[sid] = st
        self.log.append("receiving %s" % name)
        return st

    def _handle_command(self, code, trans_id, params):
        if code == mtp.OP_DELETE_OBJECT:
            obj = self.objects.get(params[0])
            if obj and self._is_stream(obj["storage_id"]) and obj["name"] == ".ov_resume.json":
                st = self.streams.get(obj["storage_id"])
                if st and st["paused"]:
                    self.log.append("paused stream cancelled by host")
                    self.streams.pop(obj["storage_id"], None)
        return super()._handle_command(code, trans_id, params)

    def _finish_data_out(self):
        code = self._cur_cmd
        if code in (mtp.OP_MTP_SEND_OBJECT_PROP_LIST, mtp.OP_SEND_OBJECT_INFO):
            sid_chk = self._cur_params[0] if self._cur_params else 0
            if self._is_stream(sid_chk) and mtp.STREAM_PROBE_FILENAME.encode("utf-16le") in bytes(self._data_out_buf):
                self._phase = "cmd"
                self._enqueue_response(0x200B, self._cur_trans_id)
                return
            super()._finish_data_out()
            self._declared_for_next = self._pending_send_expected_size
            self._declared_is_64 = code == mtp.OP_MTP_SEND_OBJECT_PROP_LIST
            self.declared_sizes.append(self._declared_for_next)
            h = self._pending_send_handle
            obj = self.objects.get(h) if h is not None else None
            if obj and self._is_stream(obj["storage_id"]):
                sid = obj["storage_id"]
                st = self.streams.get(sid)
                if st and st["paused"] and st["name"].lower() != obj["name"].lower():
                    self.streams.pop(sid, None)
                    self._sync_resume_json_object(sid)
                elif st and st["paused"] and self.propagate_declared_size and self._declared_for_next:
                    st["declared"] = self._declared_for_next
            return
        if code == mtp.OP_SEND_PARTIAL_OBJECT:
            h, lo, hi, _send_len = self._cur_params
            off = (hi << 32) | lo
            chunk = bytes(self._data_out_buf)
            obj = self.objects[h]
            sid = obj["storage_id"]
            if not self._is_stream(sid):
                return super()._finish_data_out()
            self.partial_offsets.append(off)
            st = self._open_write(sid, obj["name"])
            if off == 0 and st["attached"] and len(st["data"]) > 0:
                decl = st["declared"]
                self.streams.pop(sid, None)
                st = self._open_write(sid, obj["name"])
                st["declared"] = decl
            err = None
            if off != len(st["data"]):
                st["failed"] = True
                err = "The NUP transport wrote data out of order."
                self.log.append("write failed at offset %d: %s" % (off, err))
            else:
                st["data"].extend(chunk)
            self._close(sid)
            self._phase = "cmd"
            if err:
                self._enqueue_response(0x2002, self._cur_trans_id)
            else:
                self._enqueue_response(mtp.RESP_OK, self._cur_trans_id, (len(chunk),))
            return
        return super()._finish_data_out()


class TestChunkedDirectNupStream(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov_chunk_")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _client(self, tr):
        cli = mtp.MtpClient(transport=tr, chunk_size=64 * 1024)
        cli.connect()
        return cli

    def _sparse_nup(self, name, size):
        path = os.path.join(self.tmp, name)
        with open(path, "wb") as f:
            f.truncate(size)
        with open(path, "r+b") as f:
            f.write(b"NUP3" + os.urandom(4092))
        return path

    def _sha(self, path):
        h = hashlib.sha256()
        with open(path, "rb") as f:
            for b in iter(lambda: f.read(8 << 20), b""):
                h.update(b)
        return h.hexdigest()

    def test_old_firmware_without_declared_size_fails_on_second_chunk(self):
        tr = FirmwareStreamMock(propagate_declared_size=False)
        cli = self._client(tr)
        src = self._sparse_nup("elden.nup", 3 * CHUNK)
        with self.assertRaises(mtp.MtpError):
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, src, chunk_size=CHUNK)
        self.assertTrue(any("out of order" in l for l in tr.log), tr.log)
        self.assertEqual(sum(1 for l in tr.log if l.startswith("receiving")), 2)

    def test_sd_multichunk_stream_started_once_and_committed_on_last_chunk(self):
        tr = FirmwareStreamMock()
        cli = self._client(tr)
        size = 3 * CHUNK + 777
        src = self._sparse_nup("ELDEN RING.nup", size)
        res = cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, src, chunk_size=CHUNK)
        self.assertEqual(tr.declared_sizes[0], size)
        self.assertEqual(tr.partial_offsets, [0, CHUNK, 2 * CHUNK, 3 * CHUNK])
        self.assertEqual(sum(1 for l in tr.log if l.startswith("receiving")), 1, tr.log)
        self.assertEqual(sum(1 for l in tr.log if l.startswith("resuming")), 3, tr.log)
        self.assertTrue(res["verified"])
        self.assertEqual(res["sha256"], self._sha(src))
        self.assertEqual(tr.completed_nup[tr.STORAGE_DIRECT_SD]["size"], size)
        self.assertIsNone(cli.probe_paused_direct_stream(tr.STORAGE_DIRECT_SD))

    def test_prop_list_declares_full_64bit_size_for_44gb(self):
        tr = FirmwareStreamMock()
        cli = self._client(tr)
        h = cli._send_object_prop_list(tr.STORAGE_DIRECT_SD, mtp.ROOT_PARENT, "ELDEN RING.nup", ELDEN_RING_SIZE)
        self.assertTrue(h)
        self.assertEqual(tr.declared_sizes[-1], ELDEN_RING_SIZE)
        self.assertNotEqual(tr.declared_sizes[-1], 0xFFFFFFFF)

    def test_nand_disconnect_between_chunks_and_resume(self):
        tr = FirmwareStreamMock()
        cli = self._client(tr)
        size = 5 * CHUNK + 10
        src = self._sparse_nup("Cronos.nup", size)
        tr.fail_after_send_partials = 2
        with self.assertRaises(mtp.MtpError):
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_NAND, src, chunk_size=CHUNK)
        paused = cli.probe_paused_direct_stream(tr.STORAGE_DIRECT_NAND)
        self.assertIsNotNone(paused)
        self.assertEqual(paused["written"], 2 * CHUNK)
        self.assertEqual(paused["total_size"], size)
        tr.fail_after_send_partials = None
        res = cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_NAND, src, chunk_size=CHUNK)
        self.assertEqual(res["resumed_from"], 2 * CHUNK)
        self.assertTrue(res["verified"])
        self.assertEqual(tr.partial_offsets[-1], 5 * CHUNK)
        self.assertEqual(tr.completed_nup[tr.STORAGE_DIRECT_NAND]["sha256"], self._sha(src))

    def test_different_nup_replaces_paused_stream(self):
        tr = FirmwareStreamMock()
        cli = self._client(tr)
        a = self._sparse_nup("A.nup", 3 * CHUNK)
        b = self._sparse_nup("B.nup", 2 * CHUNK + 5)
        tr.fail_after_send_partials = 1
        with self.assertRaises(mtp.MtpError):
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, a, chunk_size=CHUNK)
        self.assertIsNotNone(cli.probe_paused_direct_stream(tr.STORAGE_DIRECT_SD))
        tr.fail_after_send_partials = None
        res = cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, b, chunk_size=CHUNK)
        self.assertEqual(res["resumed_from"], 0)
        self.assertTrue(res["verified"])
        self.assertEqual(tr.completed_nup[tr.STORAGE_DIRECT_SD]["name"], "B.nup")

    def test_same_nup_restart_from_zero_while_paused(self):
        tr = FirmwareStreamMock()
        cli = self._client(tr)
        size = 2 * CHUNK + 9
        src = self._sparse_nup("Same.nup", size)
        tr.fail_after_send_partials = 1
        with self.assertRaises(mtp.MtpError):
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, src, chunk_size=CHUNK)
        paused = cli.probe_paused_direct_stream(tr.STORAGE_DIRECT_SD)
        self.assertEqual(paused["written"], CHUNK)
        tr.fail_after_send_partials = None
        h = cli._send_object_prop_list(tr.STORAGE_DIRECT_SD, mtp.ROOT_PARENT, "Same.nup", size)
        with open(src, "rb") as f:
            data = f.read()
        off = 0
        while off < len(data):
            part = data[off:off + CHUNK]
            sent = cli.send_partial_object(handle=h, offset=off, stream=io.BytesIO(part), length=len(part))
            off += sent
        self.assertFalse(any("out of order" in l for l in tr.log), tr.log)
        self.assertEqual(tr.completed_nup[tr.STORAGE_DIRECT_SD]["sha256"], self._sha(src))

    def test_cancel_paused_stream(self):
        tr = FirmwareStreamMock()
        cli = self._client(tr)
        src = self._sparse_nup("Cancel.nup", 3 * CHUNK)
        tr.fail_after_send_partials = 1
        with self.assertRaises(mtp.MtpError):
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_NAND, src, chunk_size=CHUNK)
        self.assertTrue(cli.cancel_paused_direct_stream(tr.STORAGE_DIRECT_NAND))
        self.assertIsNone(cli.probe_paused_direct_stream(tr.STORAGE_DIRECT_NAND))
        self.assertNotIn(tr.STORAGE_DIRECT_NAND, tr.streams)



    def test_pyusb_transport_loops_on_short_bulk_writes(self):
        class ShortEp:
            wMaxPacketSize = 512
            def __init__(self):
                self.received = bytearray()
                self.calls = 0
            def write(self, data, timeout=None):
                self.calls += 1
                b = bytes(data)
                take = min(len(b), 1024)
                self.received.extend(b[:take])
                return take

        ep_out = ShortEp()
        ep_in = ShortEp()
        tr = mtp.PyUsbBulkTransport(None, None, ep_in, ep_out)
        payload = bytes(range(256)) * 13  # 3328 bytes -> 4 partial writes
        sent = tr.write(payload, timeout_ms=5000)
        self.assertEqual(sent, len(payload))
        self.assertEqual(bytes(ep_out.received), payload)
        self.assertEqual(ep_out.calls, 4)

    def test_libhaze_send_partial_object_finalizes_and_drains_on_error(self):
        cpp = os.path.join(
            os.path.dirname(__file__),
            "..", "..", "..", "third_party", "libhaze", "source", "ptp_responder_ptp_operations.cpp",
        )
        with open(cpp, encoding="utf-8") as f:
            src = f.read()
        idx = src.index("Result PtpResponder::SendPartialObject")
        fn = src[idx:idx + 4500]
        self.assertIn("const Result fin_res = dp.Finalize();", fn)
        self.assertIn("PtpResponseCode_GeneralError", fn)

    def test_midstream_error_forensic_sha256_distinguishes_bit_exact_vs_corruption(self):
        tr = FirmwareStreamMock()
        cli = self._client(tr)
        src = self._sparse_nup("Forensic.nup", 3 * CHUNK)
        with open(src, "rb") as f:
            prefix_hex = hashlib.sha256(f.read(CHUNK)).hexdigest()

        # Simulate Switch 2 returning GeneralError on chunk 2 while keeping session open
        # so OvGetObjectSha256 reports the exact bytes Switch 2 received before failing.
        orig_spo = cli.send_partial_object
        calls = [0]
        def fail_on_second(*args, **kwargs):
            calls[0] += 1
            if calls[0] == 2:
                raise mtp.MtpError("MTP ошибка 0x2002")
            return orig_spo(*args, **kwargs)
        cli.send_partial_object = fail_on_second
        cli.get_object_sha256 = lambda handle, max_len=0: (CHUNK, prefix_hex)
        with self.assertRaises(mtp.MtpError) as ctx:
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, src, chunk_size=CHUNK)
        self.assertIn("USB verified 100% bit-exact", str(ctx.exception))

        # Now simulate a corrupted byte on the Switch side and verify MtpIntegrityError is raised
        tr2 = FirmwareStreamMock()
        cli2 = self._client(tr2)
        orig_spo2 = cli2.send_partial_object
        calls2 = [0]
        def fail_on_second2(*args, **kwargs):
            calls2[0] += 1
            if calls2[0] == 2:
                raise mtp.MtpError("MTP ошибка 0x2002")
            return orig_spo2(*args, **kwargs)
        cli2.send_partial_object = fail_on_second2
        cli2.get_object_sha256 = lambda handle, max_len=0: (CHUNK, "0" * 64)
        with self.assertRaises(mtp.MtpIntegrityError) as ctx2:
            cli2.send_direct_nup_resumable(tr2.STORAGE_DIRECT_SD, src, chunk_size=CHUNK)
        self.assertIn("USB corruption detected", str(ctx2.exception))


if __name__ == "__main__":
    unittest.main()
