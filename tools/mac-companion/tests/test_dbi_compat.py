import io
import os
import shutil
import struct
import sys
import tempfile
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import mtp_engine as mtp
from mtp_engine import (
    DeviceInfo,
    MtpClient,
    MtpError,
    ROOT_PARENT,
    SIZE_32BIT_SENTINEL,
    StorageInfo,
    classify_ouncevault_console,
)
import app_server
from app_server import AppController, _find_direct_storage


class MockDbiTransport:
    """Simulated Switch 1 DBI MTP responder over USB Bulk."""

    STORAGE_EXT_SD = 0x00010001
    STORAGE_NAND_INSTALL = 0x00010004
    STORAGE_SD_INSTALL = 0x00010005
    STORAGE_INSTALLED = 0x00010006
    STORAGE_SAVES = 0x00010007

    def __init__(
        self,
        *,
        model: str = "DBI",
        manufacturer: str = "Nintendo",
        version: str = "DBI 658",
        include_prop_list_op: bool = False,
        include_partial_op: bool = False,
    ):
        self.wMaxPacketSize = 512
        self.usb_product = model
        self.model = model
        self.manufacturer = manufacturer
        self.version = version
        self.include_prop_list_op = include_prop_list_op
        self.include_partial_op = include_partial_op

        self.ops_seen = []
        self.sent_files = []  # list of (storage_id, parent_handle, name, announced_size32, payload_len, op_used)
        self.created_folders = []
        self.objects = {}  # handle -> dict
        self._next_handle = 100
        self._pending_cmd = None
        self._pending_data = bytearray()
        self._pending_obj = None
        self._send_obj_hdr_len = None
        self._send_obj_bytes = 0
        self._rx_queue = []

        self.storages = {
            self.STORAGE_EXT_SD: ("1: External SD Card", "EXTSD", 512 << 30, 200 << 30),
            self.STORAGE_NAND_INSTALL: ("4: NAND Install", "", 32 << 30, 16 << 30),
            self.STORAGE_SD_INSTALL: ("5: MicroSD Install", "", 512 << 30, 200 << 30),
            self.STORAGE_INSTALLED: ("6: Installed games", "", 512 << 30, 0),
            self.STORAGE_SAVES: ("7: Saves", "", 32 << 30, 0),
        }

    def close(self):
        pass

    def _queue_resp(self, code, trans_id, params=()):
        self._rx_queue.append(mtp.pack_command(code, trans_id, params)[:4] + struct.pack("<HHI", mtp.CONTAINER_RESPONSE, code, trans_id) + b"".join(struct.pack("<I", p) for p in params))

    def _queue_response(self, code, trans_id, params=()):
        length = 12 + 4 * len(params)
        pkt = struct.pack("<IHHI", length, mtp.CONTAINER_RESPONSE, code, trans_id)
        for p in params:
            pkt += struct.pack("<I", p)
        self._rx_queue.append(pkt)

    def _queue_data(self, op_code, trans_id, payload: bytes):
        length = 12 + len(payload)
        pkt = struct.pack("<IHHI", length, mtp.CONTAINER_DATA, op_code, trans_id) + payload
        self._rx_queue.append(pkt)

    def read(self, size, timeout_ms=5000):
        if not self._rx_queue:
            raise AssertionError("MockDbiTransport: unexpected read with empty queue")
        pkt = self._rx_queue.pop(0)
        return pkt

    def write(self, data: bytes, timeout_ms=5000):
        if self._pending_cmd == mtp.OP_SEND_OBJECT:
            if self._send_obj_hdr_len is None:
                hdr_len, ctype, code, tid = struct.unpack_from("<IHHI", data, 0)
                assert ctype == mtp.CONTAINER_DATA and code == mtp.OP_SEND_OBJECT
                self._send_obj_hdr_len = hdr_len
                self._send_obj_tid = tid
                payload = data[12:]
                self._send_obj_bytes = len(payload)
                self._pending_data.extend(payload)
            else:
                self._send_obj_bytes += len(data)
                self._pending_data.extend(data)
            # Check if transfer complete
            expected = self._pending_obj["expected_len"]
            if self._send_obj_bytes >= expected:
                if len(data) == 0 or ((12 + expected) % self.wMaxPacketSize != 0):
                    self._finish_send_object()
            return len(data)

        if self._pending_cmd in (mtp.OP_SEND_OBJECT_INFO, mtp.OP_MTP_SEND_OBJECT_PROP_LIST):
            hdr_len, ctype, code, tid = struct.unpack_from("<IHHI", data, 0)
            assert ctype == mtp.CONTAINER_DATA
            payload = data[12:]
            if self._pending_cmd == mtp.OP_SEND_OBJECT_INFO:
                self._handle_send_object_info(tid, payload)
            else:
                self._handle_send_object_prop_list(tid, payload)
            self._pending_cmd = None
            return len(data)

        # Command container
        length, ctype, code, tid = struct.unpack_from("<IHHI", data, 0)
        assert ctype == mtp.CONTAINER_COMMAND
        nparams = (length - 12) // 4
        params = struct.unpack_from(f"<{nparams}I", data, 12) if nparams else ()
        self.ops_seen.append(code)

        if code == mtp.OP_OPEN_SESSION:
            self._queue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_CLOSE_SESSION:
            self._queue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_DEVICE_INFO:
            ops = [
                mtp.OP_GET_DEVICE_INFO,
                mtp.OP_OPEN_SESSION,
                mtp.OP_CLOSE_SESSION,
                mtp.OP_GET_STORAGE_IDS,
                mtp.OP_GET_STORAGE_INFO,
                mtp.OP_GET_OBJECT_HANDLES,
                mtp.OP_GET_OBJECT_INFO,
                mtp.OP_SEND_OBJECT_INFO,
                mtp.OP_SEND_OBJECT,
                mtp.OP_DELETE_OBJECT,
            ]
            if self.include_prop_list_op:
                ops.append(mtp.OP_MTP_SEND_OBJECT_PROP_LIST)
            if self.include_partial_op:
                ops.append(mtp.OP_SEND_PARTIAL_OBJECT)
                ops.append(mtp.OP_GET_PARTIAL_OBJECT_64)
            body = (
                struct.pack("<HIH", 100, 6, 100)
                + mtp.encode_ptp_string("microsoft.com: 1.0;")
                + struct.pack("<H", 0)
                + struct.pack("<I", len(ops))
                + b"".join(struct.pack("<H", op) for op in ops)
                + struct.pack("<IIII", 0, 0, 0, 0)
                + mtp.encode_ptp_string(self.manufacturer)
                + mtp.encode_ptp_string(self.model)
                + mtp.encode_ptp_string(self.version)
                + mtp.encode_ptp_string("XAW10000000000")
            )
            self._queue_data(code, tid, body)
            self._queue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_STORAGE_IDS:
            sids = list(self.storages.keys())
            body = struct.pack("<I", len(sids)) + b"".join(struct.pack("<I", s) for s in sids)
            self._queue_data(code, tid, body)
            self._queue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_STORAGE_INFO:
            sid = params[0]
            desc, vol, cap, free = self.storages[sid]
            body = (
                struct.pack("<HHHQQI", 3, 2, 0, cap, free, 0xFFFFFFFF)
                + mtp.encode_ptp_string(desc)
                + mtp.encode_ptp_string(vol)
            )
            self._queue_data(code, tid, body)
            self._queue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT_HANDLES:
            sid, _fmt, parent = params[0], params[1], params[2]
            handles = [
                h for h, o in self.objects.items()
                if o["storage_id"] == sid and o["parent"] == parent
            ]
            body = struct.pack("<I", len(handles)) + b"".join(struct.pack("<I", h) for h in handles)
            self._queue_data(code, tid, body)
            self._queue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT_INFO:
            h = params[0]
            o = self.objects[h]
            fmt = mtp.FMT_ASSOCIATION if o["is_folder"] else mtp.FMT_UNDEFINED
            assoc = mtp.ASSOC_GENERIC_FOLDER if o["is_folder"] else mtp.ASSOC_UNDEFINED
            body = (
                struct.pack(
                    "<IHHIHIIIIIIIHII",
                    o["storage_id"], fmt, 0, min(o["size"], SIZE_32BIT_SENTINEL),
                    0, 0, 0, 0, 0, 0, 0,
                    0 if o["parent"] == ROOT_PARENT else o["parent"],
                    assoc, 0, 0,
                )
                + mtp.encode_ptp_string(o["name"])
                + mtp.encode_ptp_string("")
                + mtp.encode_ptp_string("")
                + mtp.encode_ptp_string("")
            )
            self._queue_data(code, tid, body)
            self._queue_response(mtp.RESP_OK, tid)
        elif code == mtp.OP_SEND_OBJECT_INFO:
            self._pending_cmd = code
            self._pending_params = params
        elif code == mtp.OP_MTP_SEND_OBJECT_PROP_LIST:
            self._pending_cmd = code
            self._pending_params = params
        elif code == mtp.OP_SEND_OBJECT:
            self._pending_cmd = code
            self._pending_data = bytearray()
            self._send_obj_hdr_len = None
            self._send_obj_bytes = 0
        elif code == mtp.OP_DELETE_OBJECT:
            self.objects.pop(params[0], None)
            self._queue_response(mtp.RESP_OK, tid)
        else:
            raise AssertionError(f"DBI responder received forbidden/unsupported opcode 0x{code:04X}")
        return len(data)

    def _handle_send_object_info(self, tid, payload: bytes):
        sid, parent = self._pending_params[0], self._pending_params[1]
        _st, obj_fmt, _prot, size32 = struct.unpack_from("<IHHI", payload, 0)
        name, _ = mtp.decode_ptp_string(payload, 52)
        h = self._next_handle
        self._next_handle += 1
        is_folder = obj_fmt == mtp.FMT_ASSOCIATION
        self.objects[h] = {
            "storage_id": sid,
            "parent": parent,
            "name": name,
            "is_folder": is_folder,
            "size": 0 if is_folder else size32,
        }
        if is_folder:
            self.created_folders.append((sid, parent, name, h))
        else:
            self._pending_obj = {
                "handle": h,
                "storage_id": sid,
                "parent": parent,
                "name": name,
                "announced_size32": size32,
                "expected_len": 0 if size32 == SIZE_32BIT_SENTINEL else size32,
                "op": mtp.OP_SEND_OBJECT_INFO,
            }
        self._queue_response(mtp.RESP_OK, tid, (sid, parent, h))

    def _handle_send_object_prop_list(self, tid, payload: bytes):
        sid, parent, _fmt, size_msb, size_lsb = self._pending_params[:5]
        size64 = (size_msb << 32) | size_lsb
        # Parse first property (ObjectFileName)
        # count (4) + handle (4) + prop (2) + dtype (2) + ptp_string
        name, _ = mtp.decode_ptp_string(payload, 12)
        h = self._next_handle
        self._next_handle += 1
        self.objects[h] = {
            "storage_id": sid,
            "parent": parent,
            "name": name,
            "is_folder": False,
            "size": size64,
        }
        self._pending_obj = {
            "handle": h,
            "storage_id": sid,
            "parent": parent,
            "name": name,
            "announced_size32": size64,
            "expected_len": size64,
            "op": mtp.OP_MTP_SEND_OBJECT_PROP_LIST,
        }
        self._queue_response(mtp.RESP_OK, tid, (sid, parent, h))

    def _finish_send_object(self):
        o = self._pending_obj
        self.objects[o["handle"]]["size"] = self._send_obj_bytes
        self.sent_files.append(
            (o["storage_id"], o["parent"], o["name"], o["announced_size32"], self._send_obj_bytes, o["op"], self._send_obj_hdr_len)
        )
        tid = self._send_obj_tid
        self._pending_cmd = None
        self._pending_obj = None
        self._send_obj_hdr_len = None
        self._queue_response(mtp.RESP_OK, tid)


class TestDbiDetection(unittest.TestCase):
    def setUp(self):
        self.dbi_storages = [
            StorageInfo(0x00010001, "1: External SD Card", "EXTSD", 512 << 30, 200 << 30),
            StorageInfo(0x00010004, "4: NAND Install", "", 32 << 30, 16 << 30),
            StorageInfo(0x00010005, "5: MicroSD Install", "", 512 << 30, 200 << 30),
            StorageInfo(0x00010006, "6: Installed games", "", 512 << 30, 0),
            StorageInfo(0x00010007, "7: Saves", "", 32 << 30, 0),
        ]

    def test_detect_dbi_by_model_name(self):
        info = DeviceInfo(manufacturer="Nintendo", model="DBI", version="658")
        res = classify_ouncevault_console(info, [])
        self.assertTrue(res["is_dbi"])
        self.assertFalse(res["is_ouncevault"])
        self.assertEqual(res["device_kind"], "dbi")
        self.assertEqual(res["device_label"], "Switch 1 (DBI MTP)")

    def test_detect_dbi_by_version_or_manufacturer(self):
        info = DeviceInfo(manufacturer="DBI", model="Nintendo Switch", version="1.0")
        res = classify_ouncevault_console(info, [])
        self.assertTrue(res["is_dbi"])
        self.assertEqual(res["device_label"], "Switch 1 (DBI MTP)")

        info2 = DeviceInfo(manufacturer="Nintendo", model="Switch", version="DBI 658")
        res2 = classify_ouncevault_console(info2, [])
        self.assertTrue(res2["is_dbi"])
        self.assertEqual(res2["device_label"], "Switch 1 (DBI MTP)")

    def test_detect_dbi_by_storage_labels_even_with_generic_model(self):
        info = DeviceInfo(manufacturer="Nintendo", model="Nintendo Switch", version="1.0")
        res = classify_ouncevault_console(info, self.dbi_storages)
        self.assertTrue(res["is_dbi"])
        self.assertFalse(res["is_ouncevault"])
        self.assertEqual(res["device_kind"], "dbi")
        self.assertEqual(res["device_label"], "Switch 1 (DBI MTP)")

    def test_ouncevault_labels_preserved(self):
        sw2 = [
            StorageInfo(0xFFFFFFFE, "1: Project Spider (NAND)", "", 32 << 30, 16 << 30),
            StorageInfo(0xFFFFFFFD, "2: SD Card", "", 512 << 30, 200 << 30),
            StorageInfo(0xFFFFFFFC, "3: Direct Game Install (NAND)", "", 32 << 30, 16 << 30),
            StorageInfo(0xFFFFFFFB, "4: Direct Game Install (SD Card)", "", 512 << 30, 200 << 30),
        ]
        sw1 = [
            StorageInfo(0xFFFFFFFE, "2: SD Card", "", 512 << 30, 200 << 30),
            StorageInfo(0xFFFFFFFD, "3: Direct Game Install (NAND)", "", 32 << 30, 16 << 30),
            StorageInfo(0xFFFFFFFC, "4: Direct Game Install (SD Card)", "", 512 << 30, 200 << 30),
        ]
        r2 = classify_ouncevault_console(DeviceInfo(model="OunceVault"), sw2)
        self.assertFalse(r2["is_dbi"])
        self.assertTrue(r2["is_ouncevault"])
        self.assertEqual(r2["device_label"], "Switch 2 (OunceVault)")

        r1 = classify_ouncevault_console(DeviceInfo(model="OunceVault NX"), sw1)
        self.assertFalse(r1["is_dbi"])
        self.assertTrue(r1["is_ouncevault"])
        self.assertEqual(r1["device_label"], "Switch 1 (OunceVault NX)")

    def test_direct_storage_mapping_for_dbi(self):
        nand = _find_direct_storage(self.dbi_storages, "nand")
        sd = _find_direct_storage(self.dbi_storages, "sd")
        self.assertIsNotNone(nand)
        self.assertIsNotNone(sd)
        self.assertEqual(nand.storage_id, 0x00010004)
        self.assertEqual(sd.storage_id, 0x00010005)


class TestDbiUploads(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov-dbi-test-")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_plain_file_upload_on_dbi_no_ovpart_no_partial_no_proplist(self):
        # Even if DBI advertised 0x95C2, we must NEVER use .ovpart / SendPartialObject / RenameObject on DBI.
        tr = MockDbiTransport(model="DBI", include_partial_op=True, include_prop_list_op=True)
        cli = MtpClient(transport=tr)
        cli.connect()
        cli.get_storages()

        self.assertTrue(cli.is_dbi_device())
        self.assertFalse(cli.is_ouncevault_device())
        self.assertFalse(cli.supports_resumable())

        src = os.path.join(self.tmp, "Pokémon™: Save.bin")
        with open(src, "wb") as f:
            f.write(b"hello-dbi" * 100)

        res = cli.send_file_resumable(tr.STORAGE_EXT_SD, ROOT_PARENT, src)
        self.assertEqual(res["name"], "Pokemon_ Save.bin")
        self.assertEqual(len(tr.sent_files), 1)
        sid, parent, name, ann_sz, payload_len, op_used, _hdr = tr.sent_files[0]
        self.assertEqual(sid, tr.STORAGE_EXT_SD)
        self.assertEqual(name, "Pokemon_ Save.bin")
        self.assertEqual(payload_len, 900)
        self.assertEqual(op_used, mtp.OP_SEND_OBJECT_INFO)
        self.assertNotIn(mtp.OP_SEND_PARTIAL_OBJECT, tr.ops_seen)
        self.assertNotIn(mtp.OP_MTP_SEND_OBJECT_PROP_LIST, tr.ops_seen)
        self.assertNotIn(mtp.OP_MTP_SET_OBJECT_PROP_VALUE, tr.ops_seen)
        for o in tr.objects.values():
            self.assertFalse(o["name"].endswith(".ovpart"))

    def test_over_4gb_size_uses_0xffffffff_send_object_info_when_0x9808_unsupported(self):
        tr = MockDbiTransport(model="DBI", include_prop_list_op=False)
        cli = MtpClient(transport=tr)
        cli.connect()
        cli.get_storages()

        # Verify _should_use_prop_list for >= 4 GiB without 0x9808
        big_size = SIZE_32BIT_SENTINEL + 1024
        self.assertFalse(cli._should_use_prop_list(big_size))

        # Test _send_object_info_file packs 0xFFFFFFFF for >= 4 GiB
        h = cli._send_object_info_file(tr.STORAGE_SD_INSTALL, ROOT_PARENT, "BigGame.nsp", big_size)
        self.assertGreater(h, 0)
        self.assertEqual(tr._pending_obj["announced_size32"], SIZE_32BIT_SENTINEL)
        self.assertEqual(tr._pending_obj["op"], mtp.OP_SEND_OBJECT_INFO)
        self.assertNotIn(mtp.OP_MTP_SEND_OBJECT_PROP_LIST, tr.ops_seen)

    def test_over_4gb_size_uses_0x9808_only_when_explicitly_supported(self):
        tr = MockDbiTransport(model="DBI", include_prop_list_op=True)
        cli = MtpClient(transport=tr)
        cli.connect()
        cli.get_storages()

        self.assertFalse(cli._should_use_prop_list(1024 * 1024))
        self.assertTrue(cli._should_use_prop_list(SIZE_32BIT_SENTINEL))
        self.assertTrue(cli._should_use_prop_list(SIZE_32BIT_SENTINEL + 4096))

    def test_folder_upload_on_dbi_skips_turbo_and_uploads_per_file(self):
        tr = MockDbiTransport(model="DBI")
        cli = MtpClient(transport=tr)
        cli.connect()
        ctrl = AppController(client=cli)
        try:
            st = ctrl.get_status()
            self.assertTrue(st["is_dbi"])
            self.assertFalse(st["is_ouncevault"])
            self.assertEqual(st["device_label"], "Switch 1 (DBI MTP)")
            self.assertFalse(st["capabilities"]["resumable"])
            self.assertFalse(st["capabilities"]["sha256"])

            folder = os.path.join(self.tmp, "ModPack")
            os.makedirs(folder)
            # Create 12 files (>= TURBO_FOLDER_MIN_FILES=8)
            for i in range(12):
                with open(os.path.join(folder, f"file_{i:02d}.bin"), "wb") as f:
                    f.write(f"data-{i}".encode("ascii"))

            ctrl.enqueue_upload(tr.STORAGE_EXT_SD, ROOT_PARENT, [folder])
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                s = ctrl.get_status()
                if not s["transfer"]["active"] and s["transfer"]["queue_len"] == 0 and len(tr.sent_files) >= 12:
                    break
                time.sleep(0.05)

            self.assertEqual(len(tr.sent_files), 12)
            sent_names = [f[2] for f in tr.sent_files]
            self.assertNotIn(mtp.TURBO_FOLDER_FILENAME, sent_names)
            for f in tr.sent_files:
                self.assertEqual(f[5], mtp.OP_SEND_OBJECT_INFO)
            self.assertNotIn(mtp.OP_MTP_SEND_OBJECT_PROP_LIST, tr.ops_seen)
            self.assertNotIn(mtp.OP_SEND_PARTIAL_OBJECT, tr.ops_seen)
        finally:
            ctrl.stop()

    def test_direct_install_single_and_bundle_on_dbi_no_probes_no_trailers(self):
        tr = MockDbiTransport(model="Nintendo Switch", version="1.0")
        cli = MtpClient(transport=tr)
        cli.connect()
        ctrl = AppController(client=cli)
        ctrl.direct_bundle_pace_sec = 0.0
        try:
            st = ctrl.get_status()
            # Detected purely from DBI storage descriptions!
            self.assertTrue(st["is_dbi"])
            self.assertEqual(st["device_label"], "Switch 1 (DBI MTP)")
            self.assertEqual(st["stream_storage_id"], tr.STORAGE_NAND_INSTALL)
            self.assertEqual(st["stream_sd_storage_id"], tr.STORAGE_SD_INSTALL)

            # 1. .nup is cleanly rejected on DBI
            nup_path = os.path.join(self.tmp, "Switch2Game.nup")
            with open(nup_path, "wb") as f:
                f.write(b"NUP!")
            with self.assertRaises(MtpError):
                ctrl.enqueue_direct_nup_install([nup_path], target="sd")

            # 2. Single .nsp direct install to NAND ("4: NAND Install") with accented name
            single_nsp = os.path.join(self.tmp, "Pokémon™: Pokopia.nsp")
            with open(single_nsp, "wb") as f:
                f.write(b"NSP-DATA-NAND")
            res_single = ctrl.enqueue_direct_nup_install([single_nsp], target="nand")
            self.assertEqual(res_single["storage_id"], tr.STORAGE_NAND_INSTALL)
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                s = ctrl.get_status()
                if not s["transfer"]["active"] and s["transfer"]["queue_len"] == 0 and len(tr.sent_files) >= 1:
                    break
                time.sleep(0.05)

            self.assertEqual(len(tr.sent_files), 1)
            self.assertEqual(tr.sent_files[0][0], tr.STORAGE_NAND_INSTALL)
            self.assertEqual(tr.sent_files[0][2], "Pokemon_ Pokopia.nsp")
            self.assertEqual(tr.sent_files[0][5], mtp.OP_SEND_OBJECT_INFO)

            # 3. Folder bundle (Base -> Update -> DLC) to SD ("5: MicroSD Install")
            bundle_dir = os.path.join(self.tmp, "GameBundle")
            os.makedirs(os.path.join(bundle_dir, "DLC"))
            base = os.path.join(bundle_dir, "Game [0100000000000000].nsp")
            upd = os.path.join(bundle_dir, "Game [0100000000000800][v65536].nsz")
            dlc = os.path.join(bundle_dir, "DLC", "Game DLC [0100000000001001].nsp")
            for p, content in ((base, b"BASE"), (upd, b"UPDATE"), (dlc, b"DLC")):
                with open(p, "wb") as f:
                    f.write(content)

            res_bundle = ctrl.enqueue_direct_nup_install([bundle_dir], target="sd")
            self.assertTrue(res_bundle.get("bundle"))
            self.assertEqual(res_bundle["storage_id"], tr.STORAGE_SD_INSTALL)
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                s = ctrl.get_status()
                if s.get("direct_bundle") and s["direct_bundle"].get("phase") == "done":
                    break
                time.sleep(0.05)

            self.assertEqual(len(tr.sent_files), 4)
            bundle_sent = tr.sent_files[1:]
            self.assertEqual([x[0] for x in bundle_sent], [tr.STORAGE_SD_INSTALL] * 3)
            self.assertEqual(
                [x[2] for x in bundle_sent],
                [
                    "Game [0100000000000000].nsp",
                    "Game [0100000000000800][v65536].nsz",
                    "Game DLC [0100000000001001].nsp",
                ],
            )
            # Zero OunceVault probes, trailers, partial objects, or prop lists!
            all_names = [x[2] for x in tr.sent_files]
            self.assertNotIn(mtp.STREAM_PROBE_FILENAME, all_names)
            self.assertNotIn(mtp.NUP_TRAILER_FILENAME, all_names)
            self.assertNotIn(mtp.TURBO_FOLDER_FILENAME, all_names)
            self.assertNotIn(mtp.OP_SEND_PARTIAL_OBJECT, tr.ops_seen)
            self.assertNotIn(mtp.OP_MTP_SEND_OBJECT_PROP_LIST, tr.ops_seen)
        finally:
            ctrl.stop()


if __name__ == "__main__":
    unittest.main()
