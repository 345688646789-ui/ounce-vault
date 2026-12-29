#!/usr/bin/env python3
"""Tests for moving files/folders inside the Switch 2 SD card (MTP MoveObject 0x1019)
and for the Delete / New folder buttons (in-page dialogs instead of window.confirm/prompt)."""

from __future__ import annotations

import http.client
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import mtp_engine as mtp
import app_server

SD = 0xFFFFFFFD
SPIDER = 0xFFFFFFFE
STREAM = 0xFFFFFFFC
ROOT = mtp.ROOT_PARENT


class MoveMockTransport(mtp.BulkTransport):
    """Mock OunceVault responder with a path-based object model and MoveObject."""

    def __init__(self, advertise_move: bool = True):
        self.advertise_move = advertise_move
        self.storages = {
            SPIDER: ("1: Project Spider (NAND)", "spider:"),
            SD: ("2: SD Card", "sdmc:"),
            STREAM: ("3: Direct NUP Install (NAND)", "stream:"),
        }
        self.next_handle = 10
        # handle -> dict(storage_id, path, is_folder, data)
        self.objects = {}
        self.move_calls = []
        self._in = []
        self._phase = "cmd"
        self._cmd = None
        self._tid = 0
        self._params = ()
        self._out = bytearray()

    # ---- model helpers ----
    def add(self, sid, path, is_folder=False, data=b""):
        h = self.next_handle
        self.next_handle += 1
        self.objects[h] = {"storage_id": sid, "path": path.strip("/"), "is_folder": is_folder,
                           "data": None if is_folder else bytes(data)}
        return h

    def find(self, sid, path):
        path = path.strip("/")
        for h, o in self.objects.items():
            if o["storage_id"] == sid and o["path"].lower() == path.lower():
                return h
        return None

    @staticmethod
    def parent_path(path):
        return path.rsplit("/", 1)[0] if "/" in path else ""

    @staticmethod
    def base(path):
        return path.rsplit("/", 1)[-1]

    def parent_handle(self, o):
        pp = self.parent_path(o["path"])
        if not pp:
            return 0
        return self.find(o["storage_id"], pp) or 0

    # ---- wire helpers ----
    def _push(self, ctype, code, tid, payload):
        pkt = mtp.pack_container_header(mtp.BULK_HEADER_LEN + len(payload), ctype, code, tid) + payload
        self._in.append(pkt)
        if len(pkt) % 512 == 0:
            self._in.append(b"")

    def _resp(self, code, tid, params=()):
        self._push(mtp.CONTAINER_RESPONSE, code, tid, b"".join(struct.pack("<I", p & 0xFFFFFFFF) for p in params))

    def read(self, size, timeout_ms=mtp.DEFAULT_TIMEOUT_MS):
        if not self._in:
            raise AssertionError("mock IN queue empty")
        pkt = self._in.pop(0)
        if len(pkt) <= size:
            return pkt
        self._in.insert(0, pkt[size:])
        return pkt[:size]

    def write(self, data, timeout_ms=mtp.DEFAULT_TIMEOUT_MS):
        if self._phase == "data_out":
            self._out += data
            length = struct.unpack_from("<I", self._out, 0)[0] if len(self._out) >= 4 else None
            if length is not None and len(self._out) >= length:
                self._phase = "cmd"
                self._finish_out(bytes(self._out[mtp.BULK_HEADER_LEN:length]))
            return len(data)
        length, ctype, code, tid = mtp.unpack_container_header(data)
        params = tuple(struct.unpack_from("<I", data, mtp.BULK_HEADER_LEN + 4 * i)[0]
                       for i in range((len(data) - mtp.BULK_HEADER_LEN) // 4))
        self._handle(code, tid, params)
        return len(data)

    def clear_halt(self):
        pass

    def close(self):
        pass

    def _finish_out(self, payload):
        code, tid, params = self._cmd, self._tid, self._params
        if code == mtp.OP_MTP_SET_OBJECT_PROP_VALUE:
            h = params[0]
            new_name, _ = mtp.decode_ptp_string(payload, 0)
            o = self.objects[h]
            pp = self.parent_path(o["path"])
            old = o["path"]
            new = (pp + "/" if pp else "") + new_name
            o["path"] = new
            if o["is_folder"]:
                for c in self.objects.values():
                    if c["storage_id"] == o["storage_id"] and c["path"].lower().startswith(old.lower() + "/"):
                        c["path"] = new + c["path"][len(old):]
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_SEND_OBJECT_INFO:
            sid, parent = params[0], params[1]
            fmt = struct.unpack_from("<H", payload, 4)[0]
            off = 52
            name, _ = mtp.decode_ptp_string(payload, off)
            pp = "" if parent in (0, ROOT, sid) else self.objects[parent]["path"]
            path = (pp + "/" if pp else "") + name
            h = self.add(sid, path, is_folder=(fmt == mtp.FMT_ASSOCIATION))
            self._resp(mtp.RESP_OK, tid, (sid, parent, h))
        else:
            self._resp(mtp.RESP_OPERATION_NOT_SUPPORTED, tid)

    def _handle(self, code, tid, params):
        if code == mtp.OP_OPEN_SESSION:
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_CLOSE_SESSION:
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_DEVICE_INFO:
            ops = [mtp.OP_GET_DEVICE_INFO, mtp.OP_OPEN_SESSION, mtp.OP_CLOSE_SESSION,
                   mtp.OP_GET_STORAGE_IDS, mtp.OP_GET_STORAGE_INFO, mtp.OP_GET_OBJECT_HANDLES,
                   mtp.OP_GET_OBJECT_INFO, mtp.OP_GET_OBJECT, mtp.OP_DELETE_OBJECT,
                   mtp.OP_SEND_OBJECT_INFO, mtp.OP_SEND_OBJECT, mtp.OP_MTP_SET_OBJECT_PROP_VALUE]
            if self.advertise_move:
                ops.append(mtp.OP_MOVE_OBJECT)
            payload = (struct.pack("<HIH", 100, 6, 100) + mtp.encode_ptp_string("microsoft.com: 1.0;")
                       + struct.pack("<H", 0) + struct.pack("<I", len(ops)) + b"".join(struct.pack("<H", o) for o in ops)
                       + struct.pack("<IIII", 0, 0, 0, 0) + mtp.encode_ptp_string("Nintendo")
                       + mtp.encode_ptp_string("OunceVault") + mtp.encode_ptp_string("2.0.0-b1")
                       + mtp.encode_ptp_string("TEST"))
            self._push(mtp.CONTAINER_DATA, code, tid, payload)
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_STORAGE_IDS:
            sids = list(self.storages)
            self._push(mtp.CONTAINER_DATA, code, tid, struct.pack("<I", len(sids)) + b"".join(struct.pack("<I", s) for s in sids))
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_STORAGE_INFO:
            desc, vol = self.storages[params[0]]
            payload = struct.pack("<HHHQQI", 3, 2, 0, 10 ** 11, 10 ** 10, 0) + mtp.encode_ptp_string(desc) + mtp.encode_ptp_string(vol)
            self._push(mtp.CONTAINER_DATA, code, tid, payload)
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT_HANDLES:
            sid, _fmt, parent = params
            pp = "" if parent in (0, ROOT, sid) else self.objects[parent]["path"]
            hs = [h for h, o in self.objects.items()
                  if o["storage_id"] == sid and self.parent_path(o["path"]).lower() == pp.lower()]
            self._push(mtp.CONTAINER_DATA, code, tid, struct.pack("<I", len(hs)) + b"".join(struct.pack("<I", h) for h in hs))
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT_INFO:
            o = self.objects.get(params[0])
            if o is None:
                self._resp(mtp.RESP_INVALID_OBJECT_HANDLE, tid)
                return
            size = 0 if o["is_folder"] else len(o["data"])
            payload = struct.pack("<IHHIHIIIIIIIHII", o["storage_id"],
                                  mtp.FMT_ASSOCIATION if o["is_folder"] else mtp.FMT_UNDEFINED,
                                  0, size, 0, 0, 0, 0, 0, 0, 0, self.parent_handle(o),
                                  mtp.ASSOC_GENERIC_FOLDER if o["is_folder"] else mtp.ASSOC_UNDEFINED, 0, 0)
            payload += mtp.encode_ptp_string(self.base(o["path"])) + mtp.encode_ptp_string("") * 3
            self._push(mtp.CONTAINER_DATA, code, tid, payload)
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_GET_OBJECT:
            o = self.objects[params[0]]
            self._push(mtp.CONTAINER_DATA, code, tid, o["data"] or b"")
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_DELETE_OBJECT:
            h = params[0]
            o = self.objects.get(h)
            if o is None:
                self._resp(mtp.RESP_INVALID_OBJECT_HANDLE, tid)
                return
            doomed = [k for k, c in self.objects.items() if c["storage_id"] == o["storage_id"] and (
                k == h or (o["is_folder"] and c["path"].lower().startswith(o["path"].lower() + "/")))]
            for k in doomed:
                del self.objects[k]
            self._resp(mtp.RESP_OK, tid)
        elif code == mtp.OP_MOVE_OBJECT:
            if not self.advertise_move:
                self._resp(mtp.RESP_OPERATION_NOT_SUPPORTED, tid)
                return
            self.move_calls.append(params)
            h, tsid, tparent = params[0], params[1], params[2]
            o = self.objects.get(h)
            if o is None:
                self._resp(mtp.RESP_INVALID_OBJECT_HANDLE, tid)
                return
            sid = o["storage_id"]
            if tsid in (0, 0xFFFFFFFF):
                tsid = sid
            if tsid not in self.storages:
                self._resp(mtp.RESP_INVALID_STORAGE_ID, tid)
                return
            if tsid != sid or self.storages[sid][1].startswith("stream"):
                self._resp(mtp.RESP_ACCESS_DENIED, tid)
                return
            if tparent in (0, ROOT, sid):
                dp = ""
            else:
                p = self.objects.get(tparent)
                if p is None or not p["is_folder"] or p["storage_id"] != sid:
                    self._resp(mtp.RESP_INVALID_PARENT_OBJECT, tid)
                    return
                dp = p["path"]
            old = o["path"]
            if o["is_folder"] and (dp.lower() == old.lower() or dp.lower().startswith(old.lower() + "/")):
                self._resp(mtp.RESP_ACCESS_DENIED, tid)
                return
            new = (dp + "/" if dp else "") + self.base(old)
            if self.parent_path(old).lower() == dp.lower():
                self._resp(mtp.RESP_OK, tid)
                return
            if self.find(sid, new) is not None:
                self._resp(mtp.RESP_INVALID_PARAMETER, tid)
                return
            o["path"] = new
            if o["is_folder"]:
                for c in self.objects.values():
                    if c["storage_id"] == sid and c["path"].lower().startswith(old.lower() + "/"):
                        c["path"] = new + c["path"][len(old):]
            self._resp(mtp.RESP_OK, tid)
        elif code in (mtp.OP_SEND_OBJECT_INFO, mtp.OP_MTP_SET_OBJECT_PROP_VALUE):
            self._cmd, self._tid, self._params = code, tid, params
            self._out = bytearray()
            self._phase = "data_out"
        else:
            self._resp(mtp.RESP_OPERATION_NOT_SUPPORTED, tid)


def seed(tr):
    ids = {}
    ids["games"] = tr.add(SD, "games", True)
    ids["mods"] = tr.add(SD, "mods", True)
    ids["sub"] = tr.add(SD, "games/sub", True)
    ids["deep"] = tr.add(SD, "games/sub/deep", True)
    ids["a"] = tr.add(SD, "a.txt", data=b"AAA")
    ids["b"] = tr.add(SD, "games/b.txt", data=b"BBB")
    ids["dup"] = tr.add(SD, "mods/a.txt", data=b"DUP")
    ids["inner"] = tr.add(SD, "games/sub/deep/inner.bin", data=b"INNER")
    ids["spider"] = tr.add(SPIDER, "sp.txt", data=b"SP")
    return ids


class TestMoveEngine(unittest.TestCase):
    def setUp(self):
        self.tr = MoveMockTransport()
        self.ids = seed(self.tr)
        self.cli = mtp.MtpClient(transport=self.tr)
        self.cli.connect()

    def tearDown(self):
        self.cli.close()

    def names(self, parent=ROOT, sid=SD):
        return sorted(e.name for e in self.cli.list_dir(sid, parent))

    def test_device_advertises_move(self):
        self.assertIn(mtp.OP_MOVE_OBJECT, self.cli.device_info.operations)
        self.assertTrue(self.cli.supports_move())

    def test_move_file_into_folder_and_back_to_root(self):
        self.cli.list_dir(SD, ROOT)
        self.cli.move_object(self.ids["a"], SD, self.ids["games"])
        self.assertEqual(self.tr.move_calls[-1], (self.ids["a"], SD, self.ids["games"]))
        self.assertNotIn("a.txt", self.names())
        self.assertIn("a.txt", self.names(self.ids["games"]) + self.names(self.ids["mods"]))
        # handle stays valid, content intact
        self.assertEqual(self.cli.get_object_bytes(self.ids["a"]), b"AAA")
        self.cli.move_object(self.ids["a"], SD, ROOT)
        self.assertIn("a.txt", self.names())

    def test_move_folder_keeps_children_reachable(self):
        self.cli.list_dir(SD, self.ids["deep"])  # cache descendants
        self.cli.move_object(self.ids["games"], SD, self.ids["mods"])
        self.assertIn("games", self.names(self.ids["mods"]))
        self.assertEqual(self.cli.get_object_bytes(self.ids["inner"]), b"INNER")
        self.assertEqual(self.names(self.ids["sub"]), ["deep"])
        h, entry = self.cli.resolve_path(SD, "/mods/games/sub/deep/inner.bin")
        self.assertEqual(h, self.ids["inner"])

    def test_duplicate_name_rejected(self):
        with self.assertRaises(mtp.MtpError) as cm:
            self.cli.move_object(self.ids["a"], SD, self.ids["mods"])
        self.assertIn("уже есть", str(cm.exception))
        self.assertIn("a.txt", self.names())

    def test_folder_into_descendant_rejected(self):
        with self.assertRaises(mtp.MtpError) as cm:
            self.cli.move_object(self.ids["games"], SD, self.ids["deep"])
        self.assertIn("саму себя", str(cm.exception))

    def test_cross_storage_rejected(self):
        with self.assertRaises(mtp.MtpError):
            self.cli.move_object(self.ids["a"], SPIDER, ROOT)


class TestMoveEngineOldNro(unittest.TestCase):
    def test_old_nro_reports_update_message(self):
        tr = MoveMockTransport(advertise_move=False)
        ids = seed(tr)
        cli = mtp.MtpClient(transport=tr)
        cli.connect()
        try:
            self.assertFalse(cli.supports_move())
            with self.assertRaises(mtp.MtpError) as cm:
                cli.move_object(ids["a"], SD, ids["games"])
            self.assertIn("Обновите OunceVault_v2b.nro", str(cm.exception))
            self.assertEqual(tr.move_calls, [])
        finally:
            cli.close()


class ServerFixture:
    def start_server(self, advertise_move=True):
        self.tmp = tempfile.mkdtemp(prefix="ov-move-")
        os.environ["OUNCEVAULT_STATE_DIR"] = os.path.join(self.tmp, "state")
        self.tr = MoveMockTransport(advertise_move=advertise_move)
        self.ids = seed(self.tr)
        self.client = mtp.MtpClient(transport=self.tr)
        self.client.connect()
        self.ctrl = app_server.AppController(client=self.client)
        self.httpd = app_server.create_server(controller=self.ctrl, port=0)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def stop_server(self):
        self.ctrl.stop()
        self.httpd.shutdown()
        self.httpd.server_close()
        os.environ.pop("OUNCEVAULT_STATE_DIR", None)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def post(self, path, body):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        c.request("POST", path, body=json.dumps(body), headers={"Content-Type": "application/json"})
        r = c.getresponse()
        data = json.loads(r.read().decode("utf-8"))
        c.close()
        return r.status, data

    def ls(self, parent=ROOT, sid=SD):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        c.request("GET", f"/api/switch/ls?storage_id={sid}&parent_handle={parent}")
        data = json.loads(c.getresponse().read().decode("utf-8"))
        c.close()
        return sorted(e["name"] for e in data["entries"])


class TestMoveEndpoint(ServerFixture, unittest.TestCase):
    def setUp(self):
        self.start_server()

    def tearDown(self):
        self.stop_server()

    def test_single_move(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "object_ids": [self.ids["a"]], "target_parent_id": self.ids["games"]})
        self.assertEqual(st, 200, res)
        self.assertTrue(res["ok"])
        self.assertEqual(res["moved"], 1)
        self.assertIn("a.txt", self.ls(self.ids["games"]))
        self.assertNotIn("a.txt", self.ls())

    def test_single_handle_field_and_path_target(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "handle": self.ids["b"], "target_dir": "/mods"})
        self.assertEqual(st, 200, res)
        self.assertEqual(res["moved"], 1)
        self.assertIn("b.txt", self.ls(self.ids["mods"]))

    def test_multi_move_with_partial_failure(self):
        # b.txt -> root ok; games folder -> its own subfolder fails; a.txt -> root but already there (skipped)
        st, res = self.post("/api/switch/move", {"storage_id": SD, "handles": [self.ids["b"], self.ids["games"]],
                                                 "target_parent_id": self.ids["sub"]})
        self.assertEqual(st, 200, res)
        self.assertEqual(res["total"], 2)
        self.assertEqual(res["moved"], 1)
        self.assertEqual(res["failed"], 1)
        bad = [r for r in res["results"] if not r["ok"]][0]
        self.assertIn("подпапку", bad["error"])
        self.assertIn("b.txt", self.ls(self.ids["sub"]))

    def test_multi_move_to_root(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "object_ids": [self.ids["b"], self.ids["sub"]],
                                                 "target_parent_id": ROOT})
        self.assertEqual(st, 200, res)
        self.assertEqual(res["moved"], 2)
        root = self.ls()
        self.assertIn("b.txt", root)
        self.assertIn("sub", root)
        self.assertIn("deep", self.ls(self.ids["sub"]))

    def test_folder_into_itself(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "object_ids": [self.ids["games"]],
                                                 "target_parent_id": self.ids["games"]})
        self.assertEqual(st, 200, res)
        self.assertFalse(res["ok"])
        self.assertIn("саму себя", res["results"][0]["error"])

    def test_duplicate_name(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "object_ids": [self.ids["a"]],
                                                 "target_parent_id": self.ids["mods"]})
        self.assertFalse(res["ok"])
        self.assertIn("уже есть", res["results"][0]["error"])

    def test_stream_storage_rejected(self):
        st, res = self.post("/api/switch/move", {"storage_id": STREAM, "object_ids": [self.ids["a"]], "target_parent_id": ROOT})
        self.assertEqual(st, 400)
        self.assertIn("Direct NUP", res["error"])

    def test_cross_storage_rejected(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "target_storage_id": SPIDER,
                                                 "object_ids": [self.ids["a"]], "target_parent_id": ROOT})
        self.assertEqual(st, 400)
        self.assertIn("между разными", res["error"])

    def test_nothing_selected(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "object_ids": [], "target_parent_id": ROOT})
        self.assertEqual(st, 400)
        self.assertIn("Не выбраны", res["error"])

    def test_delete_single_and_multi_including_nonempty_folder(self):
        st, res = self.post("/api/switch/delete", {"handle": self.ids["a"]})
        self.assertEqual(st, 200, res)
        self.assertNotIn("a.txt", self.ls())
        st, res = self.post("/api/switch/delete", {"handles": [self.ids["games"], self.ids["dup"]]})
        self.assertEqual(st, 200, res)
        self.assertEqual(res["deleted"], 2)
        self.assertEqual(self.ls(), ["mods"])
        self.assertIsNone(self.tr.find(SD, "games/sub/deep/inner.bin"))


class TestMoveEndpointOldNro(ServerFixture, unittest.TestCase):
    def setUp(self):
        self.start_server(advertise_move=False)

    def tearDown(self):
        self.stop_server()

    def test_old_nro_error(self):
        st, res = self.post("/api/switch/move", {"storage_id": SD, "object_ids": [self.ids["a"]], "target_parent_id": self.ids["games"]})
        self.assertEqual(st, 400)
        self.assertIn("Обновите OunceVault_v2b.nro", res["error"])
        self.assertIn("a.txt", self.ls())


CHROME = next((c for c in [shutil.which("google-chrome"), shutil.which("google-chrome-stable"), shutil.which("chromium")] if c), None)


class Cdp:
    def __init__(self, ws_url):
        from test_native_drop_bridge import MinimalWS
        self.ws = MinimalWS(ws_url)
        self.n = 0

    def call(self, method, **params):
        self.n += 1
        self.ws.send(json.dumps({"id": self.n, "method": method, "params": params}))
        while True:
            msg = json.loads(self.ws.recv())
            if msg.get("id") == self.n:
                return msg.get("result", {})

    def eval(self, expr):
        r = self.call("Runtime.evaluate", expression=expr, returnByValue=True, awaitPromise=True)
        if "exceptionDetails" in r:
            raise RuntimeError(json.dumps(r["exceptionDetails"])[:600])
        return r.get("result", {}).get("value")


def free_port():
    import socket
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


@unittest.skipUnless(CHROME, "Chrome/Chromium not installed")
class TestMoveAndDeleteUi(ServerFixture, unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dbg = free_port()
        cls.profile = tempfile.mkdtemp(prefix="ov-chrome-move-")
        cls.chrome = subprocess.Popen([CHROME, "--headless=new", "--no-sandbox", "--disable-gpu",
                                       f"--remote-debugging-port={cls.dbg}", f"--user-data-dir={cls.profile}",
                                       "about:blank"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        deadline = time.time() + 20
        while time.time() < deadline:
            try:
                urllib.request.urlopen(f"http://127.0.0.1:{cls.dbg}/json/version", timeout=1).read()
                return
            except Exception:
                time.sleep(0.2)
        raise RuntimeError("Chrome did not start")

    @classmethod
    def tearDownClass(cls):
        cls.chrome.terminate()
        try:
            cls.chrome.wait(10)
        except Exception:
            cls.chrome.kill()
        shutil.rmtree(cls.profile, ignore_errors=True)

    def setUp(self):
        self.start_server()
        targets = json.loads(urllib.request.urlopen(f"http://127.0.0.1:{self.dbg}/json").read())
        page = next(t for t in targets if t["type"] == "page")
        self.cdp = Cdp(page["webSocketDebuggerUrl"])
        self.cdp.call("Page.enable")
        self.cdp.call("Runtime.enable")

    def tearDown(self):
        try:
            self.cdp.ws.close()
        except Exception:
            pass
        self.stop_server()

    def wait_for(self, expr, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                if self.cdp.eval(expr):
                    return
            except RuntimeError:
                pass
            time.sleep(0.1)
        state = self.cdp.eval("JSON.stringify({swConnected, swStorageId, names: swEntries.map(e => e.name), banner: document.getElementById('bannerText').textContent})")
        self.fail("timeout waiting for: " + expr + " | state=" + str(state))

    def open_sd(self):
        self.cdp.call("Page.navigate", url=f"http://127.0.0.1:{self.port}/")
        self.wait_for("document.readyState === 'complete' && typeof openMoveModal === 'function'")
        self.wait_for("swConnected === true")
        self.cdp.eval(f"swStorageId = {SD}; swCrumbs = [{{name: '/', handle: ROOT_PARENT}}]; loadSwitch()")
        self.wait_for("swEntries.some(e => e.name === 'a.txt')")
        # Simulate WKWebView: native dialogs do nothing.
        self.cdp.eval("window.confirm = () => false; window.prompt = () => null; window.alert = () => {};")

    def select(self, *names):
        self.cdp.eval("swSelectedHandles.clear();" + "".join(
            f"swSelectedHandles.add(swEntries.find(e => e.name === {json.dumps(n)}).handle);" for n in names) + "renderSwList(); updateButtons();")

    def enter(self, name):
        self.cdp.eval(f"(() => {{ const e = swEntries.find(e => e.name === {json.dumps(name)}); swCrumbs.push({{name: e.name, handle: e.handle}}); }})(); loadSwitch()")
        self.wait_for(f"swCrumbs[swCrumbs.length - 1].name === {json.dumps(name)}")

    def test_no_native_dialogs_in_source(self):
        ui = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "ui", "index.html")
        src = open(ui, encoding="utf-8").read()
        import re
        code = re.sub(r"//.*", "", src)
        self.assertIsNone(re.search(r"(?<![\w.])confirm\(", code))
        self.assertIsNone(re.search(r"(?<![\w.])prompt\(", code))
        swift = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "mac-native", "Sources", "main.swift")
        if os.path.exists(swift):
            sw = open(swift, encoding="utf-8").read()
            self.assertIn("runJavaScriptConfirmPanelWithMessage", sw)
            self.assertIn("runJavaScriptTextInputPanelWithPrompt", sw)

    def test_delete_single_with_in_page_confirm(self):
        self.open_sd()
        self.select("a.txt")
        self.assertFalse(self.cdp.eval("document.getElementById('btnDelete').disabled"))
        self.cdp.eval("document.getElementById('btnDelete').click()")
        self.wait_for("document.getElementById('ovDialog').classList.contains('show')")
        self.assertIn("a.txt", self.cdp.eval("document.getElementById('ovDialogText').textContent"))
        # cancel keeps the file
        self.cdp.eval("document.getElementById('ovDialogCancel').click()")
        time.sleep(0.3)
        self.assertIsNotNone(self.tr.find(SD, "a.txt"))
        self.cdp.eval("document.getElementById('btnDelete').click()")
        self.wait_for("document.getElementById('ovDialog').classList.contains('show')")
        self.cdp.eval("document.getElementById('ovDialogOk').click()")
        self.wait_for("!swEntries.some(e => e.name === 'a.txt')")
        self.assertIsNone(self.tr.find(SD, "a.txt"))

    def test_delete_multi_nonempty_folder(self):
        self.open_sd()
        self.select("games", "a.txt")
        self.cdp.eval("document.getElementById('btnDelete').click()")
        self.wait_for("document.getElementById('ovDialog').classList.contains('show')")
        self.assertIn("2", self.cdp.eval("document.getElementById('ovDialogText').textContent"))
        self.cdp.eval("document.getElementById('ovDialogOk').click()")
        self.wait_for("swEntries.length === 1 && swEntries[0].name === 'mods'")
        self.assertIsNone(self.tr.find(SD, "games/sub/deep/inner.bin"))

    def test_new_folder_with_in_page_prompt(self):
        self.open_sd()
        self.cdp.eval("document.getElementById('btnMkdir').click()")
        self.wait_for("document.getElementById('ovDialog').classList.contains('show')")
        self.cdp.eval("document.getElementById('ovDialogInput').value = 'NewDir'")
        self.cdp.eval("document.getElementById('ovDialogOk').click()")
        self.wait_for("swEntries.some(e => e.name === 'NewDir')")
        self.assertIsNotNone(self.tr.find(SD, "NewDir"))

    def test_move_button_modal_single(self):
        self.open_sd()
        self.assertTrue(self.cdp.eval("document.getElementById('btnMove').disabled"))
        self.select("a.txt")
        self.assertFalse(self.cdp.eval("document.getElementById('btnMove').disabled"))
        self.cdp.eval("document.getElementById('btnMove').click()")
        self.wait_for("document.getElementById('moveModal').classList.contains('show')")
        self.wait_for("[...document.querySelectorAll('#moveList .row .name')].some(n => n.textContent === 'games')")
        self.cdp.eval("[...document.querySelectorAll('#moveList .row')].find(r => r.querySelector('.name').textContent === 'games').click()")
        self.wait_for("document.getElementById('movePath').textContent === '/games'")
        self.cdp.eval("document.getElementById('moveConfirmBtn').click()")
        self.wait_for("!swEntries.some(e => e.name === 'a.txt')")
        self.assertIsNotNone(self.tr.find(SD, "games/a.txt"))
        self.assertIn("Перемещено", self.cdp.eval("document.getElementById('bannerText').textContent"))

    def test_move_modal_multiselect_new_folder(self):
        self.open_sd()
        self.select("a.txt", "games")
        self.cdp.eval("document.getElementById('btnMove').click()")
        self.wait_for("[...document.querySelectorAll('#moveList .row .name')].some(n => n.textContent === 'mods')")
        self.cdp.eval("document.getElementById('moveNewName').value = 'Inbox'")
        self.cdp.eval("document.getElementById('moveNewBtn').click()")
        self.wait_for("document.getElementById('movePath').textContent === '/Inbox'")
        self.cdp.eval("document.getElementById('moveConfirmBtn').click()")
        self.wait_for("swEntries.length === 2")
        self.assertIsNotNone(self.tr.find(SD, "Inbox/a.txt"))
        self.assertIsNotNone(self.tr.find(SD, "Inbox/games/sub/deep/inner.bin"))

    def drag_script(self, src_name, dst_selector):
        return f"""
        (() => {{
          const rows = [...document.querySelectorAll('#swList .row')];
          const src = rows.find(r => {{ const n = r.querySelector('.name'); return n && n.childNodes[0].textContent === {json.dumps(src_name)}; }});
          const dst = {dst_selector};
          const dt = new DataTransfer();
          src.dispatchEvent(new DragEvent('dragstart', {{bubbles: true, cancelable: true, dataTransfer: dt}}));
          dst.dispatchEvent(new DragEvent('dragover', {{bubbles: true, cancelable: true, dataTransfer: dt}}));
          const highlighted = dst.classList.contains('drop-into');
          dst.dispatchEvent(new DragEvent('drop', {{bubbles: true, cancelable: true, dataTransfer: dt}}));
          src.dispatchEvent(new DragEvent('dragend', {{bubbles: true, dataTransfer: dt}}));
          return highlighted;
        }})()
        """

    def test_drag_file_onto_folder(self):
        self.open_sd()
        ok = self.cdp.eval(self.drag_script("a.txt", "rows.find(r => { const n = r.querySelector('.name'); return n && n.childNodes[0].textContent === 'games'; })"))
        self.assertTrue(ok, "drop target highlight missing")
        self.wait_for("!swEntries.some(e => e.name === 'a.txt')")
        self.assertIsNotNone(self.tr.find(SD, "games/a.txt"))
        self.assertEqual(len(self.tr.move_calls), 1)

    def test_drag_multiselect_onto_parent_row(self):
        self.open_sd()
        self.enter("games")
        self.wait_for("!!document.getElementById('swParentRow')")
        self.select("b.txt", "sub")
        self.cdp.eval(self.drag_script("b.txt", "document.getElementById('swParentRow')"))
        self.wait_for("swEntries.length === 0")
        self.assertIsNotNone(self.tr.find(SD, "b.txt"))
        self.assertIsNotNone(self.tr.find(SD, "sub/deep/inner.bin"))

    def test_drag_folder_onto_itself_rejected(self):
        self.open_sd()
        self.select("games")
        self.cdp.eval(self.drag_script("games", "rows.find(r => { const n = r.querySelector('.name'); return n && n.childNodes[0].textContent === 'games'; })"))
        self.wait_for("document.getElementById('banner').classList.contains('err')")
        self.assertEqual(len(self.tr.move_calls), 0)
        self.assertIsNotNone(self.tr.find(SD, "games/sub"))

    def test_mac_internal_drag_still_uploads(self):
        self.open_sd()
        # A Mac-pane style internal drag carries JSON paths in text/plain and must not be treated as a Switch move.
        self.assertFalse(self.cdp.eval("isSwitchInternalDrag({dataTransfer: {types: ['text/plain']}})"))
        self.assertTrue(self.cdp.eval("isSwitchInternalDrag({dataTransfer: {types: ['application/x-ov-switch-move']}})"))


if __name__ == "__main__":
    unittest.main()
