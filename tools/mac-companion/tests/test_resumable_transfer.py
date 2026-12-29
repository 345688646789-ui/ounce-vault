#!/usr/bin/env python3
"""
End-to-end tests for:
  1. Resumable USB-C uploads (NAND / SD) with SHA-256 verification & atomic .ovpart rename
  2. Corrupted upload / SHA-256 mismatch rejection (.ovpart NOT renamed)
  3. Resumable Direct USB-C NUP streaming (.ov_resume.json pause/resume + SHA-256)
  4. Resumable downloads (Switch 2 -> Mac) via GetPartialObject64 + SHA-256
  5. Small & growing .log file download fix (no Bulk IN desync + immediate UI feedback)
  6. Multi-select (checkboxes, Select All, Shift-click) + batch download (files & folders),
     batch upload, and batch delete in headless Chrome.
"""

import hashlib
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
APP_DIR = os.path.dirname(TESTS_DIR)
if APP_DIR not in sys.path:
    sys.path.insert(0, APP_DIR)
if TESTS_DIR not in sys.path:
    sys.path.insert(0, TESTS_DIR)

import mtp_engine as mtp
import app_server as srv
from test_mtp_engine import MockOunceVaultTransport
from test_sd_backup import CDP, MinimalWS


class ResumableMockTransport(MockOunceVaultTransport):
    """Extends MockOunceVaultTransport with 0x95C1, 0x95C2, 0x95C3, 0x95F0 and Direct NUP pause/resume."""

    STORAGE_NAND = 0xFFFFFFFE
    STORAGE_SD = 0xFFFFFFFD
    STORAGE_DIRECT_NAND = 0xFFFFFFFC
    STORAGE_DIRECT_SD = 0xFFFFFFFB

    def __init__(self, wMaxPacketSize=512):
        super().__init__(wMaxPacketSize=wMaxPacketSize)
        self.storages[self.STORAGE_DIRECT_NAND] = {
            "desc": "3: Direct NUP Install (NAND)",
            "vol": "stream:",
            "max": 64 * (1024 ** 3),
            "free": 64 * (1024 ** 3),
        }
        self.storages[self.STORAGE_DIRECT_SD] = {
            "desc": "4: Direct NUP Install (SD Card)",
            "vol": "streamsd:",
            "max": 256 * (1024 ** 3),
            "free": 256 * (1024 ** 3),
        }
        self.corrupt_next_sha256 = False
        self.growing_log_extra = b""
        self.paused_nup = {}     # sid -> {"name", "total_size", "data": bytearray}
        self.completed_nup = {}  # sid -> {"name", "size", "sha256"}
        self.send_partial_calls = 0
        self.get_partial_calls = 0
        self.fail_after_send_partials = None
        self.fail_after_get_partials = None

    def add_object(self, storage_id, parent, name, is_folder=False, data=b""):
        h = self._alloc_handle()
        self.objects[h] = {
            "storage_id": storage_id,
            "parent": parent,
            "name": name,
            "is_folder": is_folder,
            "size": 0 if is_folder else len(data),
            "data": None if is_folder else bytes(data),
        }
        return h

    def _sync_resume_json_object(self, sid):
        for h, obj in list(self.objects.items()):
            if obj["storage_id"] == sid and obj["name"] == ".ov_resume.json":
                del self.objects[h]
        st = self.paused_nup.get(sid)
        if not st:
            return
        payload = json.dumps({
            "name": st["name"],
            "total_size": st["total_size"],
            "written": len(st["data"]),
            "to_sd": sid == self.STORAGE_DIRECT_SD,
            "sha256": hashlib.sha256(bytes(st["data"])).hexdigest(),
        }).encode("utf-8")
        self.add_object(sid, mtp.ROOT_PARENT, ".ov_resume.json", data=payload)

    def _handle_command(self, code, trans_id, params):
        if code == mtp.OP_GET_DEVICE_INFO:
            ops = [
                mtp.OP_GET_DEVICE_INFO, mtp.OP_OPEN_SESSION, mtp.OP_CLOSE_SESSION,
                mtp.OP_GET_STORAGE_IDS, mtp.OP_GET_STORAGE_INFO, mtp.OP_GET_OBJECT_HANDLES,
                mtp.OP_GET_OBJECT_INFO, mtp.OP_GET_OBJECT, mtp.OP_DELETE_OBJECT,
                mtp.OP_SEND_OBJECT_INFO, mtp.OP_SEND_OBJECT,
                mtp.OP_MTP_GET_OBJECT_PROP_VALUE, mtp.OP_MTP_SET_OBJECT_PROP_VALUE,
                mtp.OP_MTP_SEND_OBJECT_PROP_LIST,
                mtp.OP_GET_PARTIAL_OBJECT_64, mtp.OP_SEND_PARTIAL_OBJECT,
                mtp.OP_TRUNCATE_OBJECT, mtp.OP_OV_GET_OBJECT_SHA256,
            ]
            body = (
                struct.pack("<HIH", 100, 6, 100)
                + mtp.encode_ptp_string("microsoft.com: 1.0;")
                + struct.pack("<H", 0)
                + struct.pack("<I", len(ops))
                + b"".join(struct.pack("<H", o) for o in ops)
                + struct.pack("<IIII", 0, 0, 0, 0)
                + mtp.encode_ptp_string("CATLANTERN")
                + mtp.encode_ptp_string("OunceVault")
                + mtp.encode_ptp_string("2.0.0-b1")
                + mtp.encode_ptp_string("SW2-RESUME-TEST")
            )
            self._enqueue_container(mtp.CONTAINER_DATA, code, trans_id, body)
            self._enqueue_response(mtp.RESP_OK, trans_id)
            return

        if code == mtp.OP_OV_GET_OBJECT_SHA256:
            h, lo, hi = params[0], params[1], params[2]
            max_len = (hi << 32) | lo
            obj = self.objects.get(h)
            if obj is None:
                self._enqueue_response(mtp.RESP_INVALID_OBJECT_HANDLE, trans_id)
                return
            sid = obj["storage_id"]
            if sid in (self.STORAGE_DIRECT_NAND, self.STORAGE_DIRECT_SD):
                comp = self.completed_nup.get(sid)
                p = self.paused_nup.get(sid)
                if p and p["name"].lower() == obj["name"].lower():
                    raw = bytes(p["data"])
                    digest = hashlib.sha256(raw).digest()
                    hsz = len(raw)
                elif comp and comp["name"].lower() == obj["name"].lower():
                    digest = bytes.fromhex(comp["sha256"])
                    hsz = comp["size"]
                else:
                    self._enqueue_response(mtp.RESP_INVALID_OBJECT_HANDLE, trans_id)
                    return
            else:
                raw = bytes(obj["data"] or b"")
                target = min(len(raw), max_len) if max_len > 0 else len(raw)
                digest = hashlib.sha256(raw[:target]).digest()
                hsz = target
            if self.corrupt_next_sha256:
                self.corrupt_next_sha256 = False
                digest = bytes([digest[0] ^ 0xFF]) + digest[1:]
            self._enqueue_container(mtp.CONTAINER_DATA, code, trans_id, struct.pack("<Q", hsz) + digest)
            self._enqueue_response(mtp.RESP_OK, trans_id)
            return

        if code == mtp.OP_GET_PARTIAL_OBJECT_64:
            self.get_partial_calls += 1
            if self.fail_after_get_partials is not None and self.get_partial_calls > self.fail_after_get_partials:
                raise mtp.MtpError("USB cable disconnected (simulated during download)")
            h, lo, hi, max_bytes = params[0], params[1], params[2], params[3]
            off = (hi << 32) | lo
            obj = self.objects.get(h)
            if obj is None:
                self._enqueue_response(mtp.RESP_INVALID_OBJECT_HANDLE, trans_id)
                return
            chunk = bytes((obj["data"] or b"")[off:off + max_bytes])
            self._enqueue_container(mtp.CONTAINER_DATA, code, trans_id, chunk)
            self._enqueue_response(mtp.RESP_OK, trans_id, (len(chunk),))
            return

        if code == mtp.OP_SEND_PARTIAL_OBJECT:
            self.send_partial_calls += 1
            if self.fail_after_send_partials is not None and self.send_partial_calls > self.fail_after_send_partials:
                raise mtp.MtpError("USB cable disconnected (simulated during upload)")
            self._cur_cmd = code
            self._cur_trans_id = trans_id
            self._cur_params = params
            self._data_out_buf = bytearray()
            self._data_out_wire_total = 0
            self._data_out_hdr_len = 0
            self._data_out_payload_bytes = 0
            self._data_out_streaming = False
            self._phase = "data_out"
            return

        if code == mtp.OP_DELETE_OBJECT:
            h = params[0]
            obj = self.objects.get(h)
            if obj and obj["name"] == ".ov_resume.json":
                self.paused_nup.pop(obj["storage_id"], None)
            return super()._handle_command(code, trans_id, params)

        if code == mtp.OP_GET_OBJECT and self.growing_log_extra:
            h = params[0]
            obj = self.objects.get(h)
            if obj and obj["name"].endswith(".log"):
                obj["data"] = bytes(obj["data"] or b"") + self.growing_log_extra
                obj["size"] = len(obj["data"])
                self.growing_log_extra = b""

        return super()._handle_command(code, trans_id, params)

    def _finish_data_out(self):
        if self._cur_cmd == mtp.OP_SEND_PARTIAL_OBJECT:
            h, lo, hi, _send_len = self._cur_params
            off = (hi << 32) | lo
            chunk = bytes(self._data_out_buf)
            obj = self.objects[h]
            sid = obj["storage_id"]
            if sid in (self.STORAGE_DIRECT_NAND, self.STORAGE_DIRECT_SD):
                st = self.paused_nup.get(sid)
                if st is None or st["name"].lower() != obj["name"].lower():
                    st = {"name": obj["name"], "total_size": self._pending_send_expected_size or obj["size"], "data": bytearray()}
                    self.paused_nup[sid] = st
                assert off == len(st["data"]), f"Out-of-order NUP write: {off} != {len(st['data'])}"
                st["data"].extend(chunk)
                if len(st["data"]) >= st["total_size"]:
                    self.completed_nup[sid] = {
                        "name": st["name"],
                        "size": len(st["data"]),
                        "sha256": hashlib.sha256(bytes(st["data"])).hexdigest(),
                    }
                    self.paused_nup.pop(sid, None)
                    self._sync_resume_json_object(sid)
                else:
                    self._sync_resume_json_object(sid)
            else:
                buf = bytearray(obj["data"] or b"")
                if off > len(buf):
                    buf.extend(b"\x00" * (off - len(buf)))
                buf[off:off + len(chunk)] = chunk
                obj["data"] = bytes(buf)
                obj["size"] = len(buf)
            self._phase = "cmd"
            self._enqueue_response(mtp.RESP_OK, self._cur_trans_id, (len(chunk),))
            return
        return super()._finish_data_out()


class TestResumableProtocol(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov-resume-test-")
        os.environ["OUNCEVAULT_STATE_DIR"] = os.path.join(self.tmp, "state")

    def tearDown(self):
        os.environ.pop("OUNCEVAULT_STATE_DIR", None)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _make_client(self, tr: ResumableMockTransport) -> mtp.MtpClient:
        cli = mtp.MtpClient(transport=tr, chunk_size=64 * 1024)
        cli.connect()
        return cli

    def test_upload_resume_after_disconnect_and_sha256_verified(self):
        tr = ResumableMockTransport()
        cli = self._make_client(tr)

        src = os.path.join(self.tmp, "huge_game.bin")
        payload = os.urandom(512 * 1024 + 12345)
        with open(src, "wb") as f:
            f.write(payload)

        tr.fail_after_send_partials = 4
        with self.assertRaises(mtp.MtpError):
            cli.send_file_resumable(tr.STORAGE_NAND, mtp.ROOT_PARENT, src, chunk_size=64 * 1024)

        entries = cli.list_dir(tr.STORAGE_NAND, mtp.ROOT_PARENT)
        names = {e.name: e for e in entries}
        self.assertIn("huge_game.bin.ovpart", names)
        self.assertNotIn("huge_game.bin", names)
        self.assertEqual(names["huge_game.bin.ovpart"].size, 4 * 64 * 1024)

        tr.fail_after_send_partials = None
        tr.send_partial_calls = 0
        res = cli.send_file_resumable(tr.STORAGE_NAND, mtp.ROOT_PARENT, src, chunk_size=64 * 1024)
        self.assertEqual(res["resumed_from"], 4 * 64 * 1024)
        self.assertTrue(res["verified"])
        self.assertEqual(res["sha256"], hashlib.sha256(payload).hexdigest())
        self.assertEqual(tr.send_partial_calls, 5)

        entries2 = cli.list_dir(tr.STORAGE_NAND, mtp.ROOT_PARENT)
        names2 = {e.name: e for e in entries2}
        self.assertNotIn("huge_game.bin.ovpart", names2)
        self.assertIn("huge_game.bin", names2)
        self.assertEqual(tr.objects[names2["huge_game.bin"].handle]["data"], payload)

    def test_upload_sha256_mismatch_rejects_and_keeps_ovpart(self):
        tr = ResumableMockTransport()
        cli = self._make_client(tr)

        src = os.path.join(self.tmp, "corrupt.nsp")
        with open(src, "wb") as f:
            f.write(b"Switch2Data" * 10000)

        tr.corrupt_next_sha256 = True
        with self.assertRaises(mtp.MtpIntegrityError) as ctx:
            cli.send_file_resumable(tr.STORAGE_NAND, mtp.ROOT_PARENT, src, chunk_size=64 * 1024)
        self.assertIn("SHA-256", str(ctx.exception))

        names = {e.name for e in cli.list_dir(tr.STORAGE_NAND, mtp.ROOT_PARENT)}
        self.assertIn("corrupt.nsp.ovpart", names)
        self.assertNotIn("corrupt.nsp", names)

    def test_direct_nup_stream_pause_and_resume_with_sha256(self):
        tr = ResumableMockTransport()
        cli = self._make_client(tr)

        src = os.path.join(self.tmp, "DemonsSouls.nup")
        payload = os.urandom(600 * 1024)
        with open(src, "wb") as f:
            f.write(payload)

        tr.fail_after_send_partials = 5
        with self.assertRaises(mtp.MtpError):
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_NAND, src, chunk_size=64 * 1024)

        paused = cli.probe_paused_direct_stream(tr.STORAGE_DIRECT_NAND)
        self.assertIsNotNone(paused)
        self.assertEqual(paused["name"], "DemonsSouls.nup")
        self.assertEqual(paused["written"], 5 * 64 * 1024)
        self.assertEqual(paused["sha256"], hashlib.sha256(payload[:5 * 64 * 1024]).hexdigest())

        tr.fail_after_send_partials = None
        tr.send_partial_calls = 0
        res = cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_NAND, src, chunk_size=64 * 1024)
        self.assertEqual(res["resumed_from"], 5 * 64 * 1024)
        self.assertTrue(res["verified"])
        self.assertEqual(res["sha256"], hashlib.sha256(payload).hexdigest())
        self.assertIsNone(cli.probe_paused_direct_stream(tr.STORAGE_DIRECT_NAND))

    def test_download_resume_after_disconnect_and_sha256_verified(self):
        tr = ResumableMockTransport()
        cli = self._make_client(tr)

        payload = os.urandom(400 * 1024 + 777)
        h = tr.add_object(tr.STORAGE_NAND, mtp.ROOT_PARENT, "save_dump.bin", data=payload)
        dst = os.path.join(self.tmp, "save_dump.bin")

        tr.fail_after_get_partials = 3
        with self.assertRaises(mtp.MtpError):
            cli.get_file(h, dst, chunk_size=64 * 1024)

        self.assertTrue(os.path.isfile(dst + ".ovpart"))
        self.assertFalse(os.path.exists(dst))
        self.assertEqual(os.path.getsize(dst + ".ovpart"), 3 * 64 * 1024)

        tr.fail_after_get_partials = None
        tr.get_partial_calls = 0
        got = cli.get_file(h, dst, chunk_size=64 * 1024)
        self.assertEqual(got, len(payload))
        self.assertFalse(os.path.exists(dst + ".ovpart"))
        with open(dst, "rb") as f:
            self.assertEqual(f.read(), payload)
        self.assertEqual(tr.get_partial_calls, 4)

    def test_small_and_growing_log_download_does_not_desync(self):
        tr = ResumableMockTransport()
        cli = self._make_client(tr)

        initial = b"[INFO] OunceVault boot\n" * 40
        extra = b"[INFO] MTP ReadBegin ouncevault.log\n"
        h = tr.add_object(tr.STORAGE_NAND, mtp.ROOT_PARENT, "ouncevault.log", data=initial)
        tr.growing_log_extra = extra

        dst = os.path.join(self.tmp, "ouncevault.log")
        got = cli.get_file(h, dst, resume=False)
        self.assertEqual(got, len(initial) + len(extra))
        with open(dst, "rb") as f:
            self.assertEqual(f.read(), initial + extra)
        self.assertTrue(len(cli.get_storages()) >= 2)


class TestMultiSelectAndDownloadUi(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        chrome_bin = shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")
        if not chrome_bin:
            raise unittest.SkipTest("Headless Chrome not installed")
        cls.profile = tempfile.mkdtemp(prefix="ov-chrome-ms-")
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        cls.dbg = s.getsockname()[1]
        s.close()
        cls.chrome = subprocess.Popen(
            [
                chrome_bin, "--headless=new", "--no-sandbox", "--disable-gpu",
                f"--remote-debugging-port={cls.dbg}",
                f"--user-data-dir={cls.profile}",
                "--window-size=1280,840", "about:blank",
            ],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        ws_url = None
        deadline = time.time() + 30
        while time.time() < deadline and ws_url is None:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{cls.dbg}/json", timeout=2) as r:
                    for t in json.loads(r.read()):
                        if t.get("type") == "page":
                            ws_url = t["webSocketDebuggerUrl"]
                            break
            except Exception:
                time.sleep(0.2)
        if not ws_url:
            raise RuntimeError("Chrome DevTools did not start")
        cls.cdp = CDP.__new__(CDP)
        cls.cdp.ws = MinimalWS(ws_url)
        cls.cdp.n = 0
        cls.cdp.call("Page.enable")
        cls.cdp.call("Runtime.enable")

    @classmethod
    def tearDownClass(cls):
        cls.cdp.close()
        cls.chrome.terminate()
        try:
            cls.chrome.wait(10)
        except Exception:
            cls.chrome.kill()
        shutil.rmtree(cls.profile, ignore_errors=True)

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov-ui-ms-")
        self.mac_dir = os.path.join(self.tmp, "mac")
        os.makedirs(self.mac_dir, exist_ok=True)
        os.environ["OUNCEVAULT_STATE_DIR"] = os.path.join(self.tmp, "state")

        with open(os.path.join(self.mac_dir, "alpha.txt"), "wb") as f:
            f.write(b"ALPHA-12345")
        with open(os.path.join(self.mac_dir, "beta.txt"), "wb") as f:
            f.write(b"BETA-67890")

        self.tr = ResumableMockTransport()
        self.tr.objects.clear()
        self.client = mtp.MtpClient(transport=self.tr, chunk_size=64 * 1024)
        self.client.connect()

        self.tr.add_object(self.tr.STORAGE_NAND, mtp.ROOT_PARENT, "ouncevault.log", data=b"LINE1\nLINE2\n")
        self.tr.add_object(self.tr.STORAGE_NAND, mtp.ROOT_PARENT, "crash.log", data=b"CRASH-TRACE-OK\n")
        logs_dir = self.tr.add_object(self.tr.STORAGE_NAND, mtp.ROOT_PARENT, "logs", is_folder=True)
        self.tr.add_object(self.tr.STORAGE_NAND, logs_dir, "nested.log", data=b"NESTED-LOG-DATA")

        self.ctrl = srv.AppController(client=self.client)
        self.httpd = srv.create_server(controller=self.ctrl, port=0)
        self.port = self.httpd.server_address[1]
        self.th = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.th.start()

    def tearDown(self):
        self.ctrl.stop()
        self.httpd.shutdown()
        self.httpd.server_close()
        os.environ.pop("OUNCEVAULT_STATE_DIR", None)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def wait_for(self, expr, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.cdp.eval(expr):
                return
            time.sleep(0.1)
        state = self.cdp.eval("JSON.stringify({swConnected, swStorageId, swLen: swEntries.length, macLen: macEntries.length, banner: document.getElementById('bannerText').textContent})")
        self.fail("timeout waiting for: " + expr + " | state=" + str(state))

    def open_page(self):
        self.cdp.call("Page.navigate", url=f"http://127.0.0.1:{self.port}/")
        self.wait_for("document.readyState === 'complete' && typeof downloadSelected === 'function'")
        self.cdp.eval(f"loadMac({json.dumps(self.mac_dir)})")
        self.wait_for(f"macPath === {json.dumps(self.mac_dir)}")
        self.wait_for("swConnected === true && swEntries.length === 3")

    def test_small_log_download_and_multiselect_batch_download_upload_delete(self):
        self.open_page()

        # 1. Select All on Switch 2 (2 .log files + 1 logs/ folder) via header checkbox
        self.cdp.eval("document.getElementById('swSelectAll').click()")
        self.wait_for("swSelectedHandles.size === 3")
        self.assertIn("(3)", self.cdp.eval("document.getElementById('btnDownload').textContent"))
        self.assertIn("(3)", self.cdp.eval("document.getElementById('btnDelete').textContent"))
        self.assertFalse(self.cdp.eval("document.getElementById('btnDownload').disabled"))

        # 2. Batch download all 3 items (including logs/ folder recursively!) -> Mac pane auto-refreshes!
        self.cdp.eval("document.getElementById('btnDownload').click()")
        self.wait_for("document.getElementById('banner').classList.contains('ok')", timeout=15)
        self.wait_for("macEntries.some(e => e.name === 'ouncevault.log') && macEntries.some(e => e.name === 'logs')", timeout=15)

        with open(os.path.join(self.mac_dir, "ouncevault.log"), "rb") as f:
            self.assertEqual(f.read(), b"LINE1\nLINE2\n")
        with open(os.path.join(self.mac_dir, "crash.log"), "rb") as f:
            self.assertEqual(f.read(), b"CRASH-TRACE-OK\n")
        with open(os.path.join(self.mac_dir, "logs", "nested.log"), "rb") as f:
            self.assertEqual(f.read(), b"NESTED-LOG-DATA")

        # 3. Multi-select on Mac pane via checkboxes -> batch upload with SHA-256 verified badge!
        self.cdp.eval("""
          (() => {
            const rows = [...document.querySelectorAll('#macList .row')];
            rows.filter(r => r.textContent.includes('alpha.txt') || r.textContent.includes('beta.txt'))
                .forEach(r => r.querySelector('.sel-chk').click());
          })()
        """)
        self.wait_for("macSelected.size === 2")
        self.assertIn("(2)", self.cdp.eval("document.getElementById('btnUpload').textContent"))
        self.cdp.eval("document.getElementById('btnUpload').click()")
        self.wait_for("swEntries.some(e => e.name === 'alpha.txt') && swEntries.some(e => e.name === 'beta.txt')", timeout=15)
        banner = self.cdp.eval("document.getElementById('bannerText').textContent")
        self.assertIn("SHA-256", banner)

        # 4. Multi-select 2 files on Switch 2 -> batch delete (auto-confirm in test)
        # The app uses an in-page confirmation modal (WKWebView ignores window.confirm).
        self.cdp.eval("window.confirm = () => { throw new Error('window.confirm must not be used'); };")
        self.cdp.eval("""
          (() => {
            const rows = [...document.querySelectorAll('#swList .row')];
            rows.filter(r => r.textContent.includes('alpha.txt') || r.textContent.includes('beta.txt'))
                .forEach(r => r.querySelector('.sel-chk').click());
          })()
        """)
        self.wait_for("swSelectedHandles.size === 2")
        self.cdp.eval("document.getElementById('btnDelete').click()")
        self.wait_for("document.getElementById('ovDialog').classList.contains('show')", timeout=5)
        self.cdp.eval("document.getElementById('ovDialogOk').click()")
        self.wait_for("!swEntries.some(e => e.name === 'alpha.txt') && !swEntries.some(e => e.name === 'beta.txt')", timeout=15)

    def test_resume_banner_shown_for_paused_transfer(self):
        self.open_page()
        with self.ctrl.state_lock:
            self.ctrl.paused_transfer = {
                "kind": "upload",
                "local_path": os.path.join(self.mac_dir, "alpha.txt"),
                "storage_id": self.tr.STORAGE_NAND,
                "parent_handle": mtp.ROOT_PARENT,
                "remote_name": "BigGame_80GB.nsp",
                "total_size": 80 * 1024**3,
                "bytes_done": 44 * 1024**3,
                "status": "paused",
            }
        self.cdp.eval("poll()")
        self.wait_for("document.getElementById('resumeBanner').classList.contains('visible')")
        txt = self.cdp.eval("document.getElementById('resumeText').textContent")
        btn = self.cdp.eval("document.getElementById('btnResumeGo').textContent")
        self.assertIn("BigGame_80GB.nsp", txt)
        self.assertIn("55.0%", btn)


if __name__ == "__main__":
    unittest.main()
