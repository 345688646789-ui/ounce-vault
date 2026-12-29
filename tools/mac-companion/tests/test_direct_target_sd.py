#!/usr/bin/env python3
"""Tests for Direct NUP Install target selection: NAND (HOME) vs SD Card (HOME)."""

from __future__ import annotations

import base64
import http.client
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mtp_engine as mtp
import app_server
from test_drag_drop_stream import STREAM_SID, ServerFixture
from test_mtp_engine import MockOunceVaultTransport

SD_STREAM_SID = 0x00040001
NAND_SID = 0x00030001
SD_MISSING = "На Switch 2 не найдено хранилище Direct NUP → SD Card. Обновите OunceVault_v2b.nro на консоли или выберите NAND."


def st(sid, desc, vol=""):
    return mtp.StorageInfo(storage_id=sid, description=desc, volume_label=vol,
                           max_capacity=100, free_space=50)


class NewNroTransport(MockOunceVaultTransport):
    """New OunceVault: NAND + SD Card Direct NUP storages."""

    def __init__(self):
        super().__init__()
        self.storages[NAND_SID] = {"desc": "3: Direct NUP Install (NAND)", "vol": "stream:",
                                   "max": 238 * (1024 ** 3), "free": 80 * (1024 ** 3)}
        self.storages[SD_STREAM_SID] = {"desc": "4: Direct NUP Install (SD Card)", "vol": "streamsd:",
                                        "max": 512 * (1024 ** 3), "free": 300 * (1024 ** 3)}


class NewNroSdFirstTransport(NewNroTransport):
    """Same, but the SD stream storage is enumerated before the NAND one."""

    def __init__(self):
        super().__init__()
        items = list(self.storages.items())
        sd = [kv for kv in items if kv[0] == SD_STREAM_SID]
        rest = [kv for kv in items if kv[0] != SD_STREAM_SID]
        self.storages = dict(sd + rest)


class Fixture:
    def __init__(self, transport_cls):
        self.tr = transport_cls()
        self.client = mtp.MtpClient(transport=self.tr)
        self.client.connect()
        self.ctrl = app_server.AppController(client=self.client)
        self.srv = app_server.create_server(controller=self.ctrl, port=0)
        self.port = self.srv.server_address[1]
        self.th = threading.Thread(target=self.srv.serve_forever, daemon=True)
        self.th.start()

    def close(self):
        self.ctrl.stop()
        self.srv.shutdown()
        self.srv.server_close()
        self.client.close()

    def request(self, method, path, body=None, headers=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=60)
        conn.request(method, path, body=body, headers=headers or {})
        resp = conn.getresponse()
        data = resp.read()
        conn.close()
        return resp.status, json.loads(data.decode("utf-8"))

    def post_json(self, path, obj):
        return self.request("POST", path, json.dumps(obj).encode(), {"Content-Type": "application/json"})

    def put_stream(self, query, data):
        return self.request("PUT", "/api/upload-stream?" + urllib.parse.urlencode(query), data,
                            {"Content-Type": "application/octet-stream"})

    def status(self):
        return self.request("GET", "/api/status")[1]

    def wait_idle(self, timeout=20):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if not self.ctrl.transfer_active and not self.ctrl.transfer_queue:
                return
            time.sleep(0.05)

    def storage_of(self, name):
        for o in self.tr.objects.values():
            if o["name"] == name:
                return o["storage_id"]
        return None


class TestFindDirectStorage(unittest.TestCase):
    def test_new_names(self):
        lst = [st(1, "1: Project Spider (NAND)", "spider:"), st(2, "2: SD Card", "sdmc:"),
               st(NAND_SID, "3: Direct NUP Install (NAND)", "stream:"),
               st(SD_STREAM_SID, "4: Direct NUP Install (SD Card)", "streamsd:")]
        self.assertEqual(app_server._find_direct_storage(lst, "nand").storage_id, NAND_SID)
        self.assertEqual(app_server._find_direct_storage(lst).storage_id, NAND_SID)
        self.assertEqual(app_server._find_direct_storage(lst, "sd").storage_id, SD_STREAM_SID)
        # order must not matter
        lst.reverse()
        self.assertEqual(app_server._find_direct_storage(lst, "nand").storage_id, NAND_SID)
        self.assertEqual(app_server._find_direct_storage(lst, "sd").storage_id, SD_STREAM_SID)

    def test_legacy_name(self):
        lst = [st(2, "2: SD Card", "sdmc:"), st(STREAM_SID, "3: Direct NUP Install (Stream)", "stream:")]
        self.assertEqual(app_server._find_direct_storage(lst, "nand").storage_id, STREAM_SID)
        self.assertIsNone(app_server._find_direct_storage(lst, "sd"))

    def test_plain_sd_card_is_not_a_direct_storage(self):
        lst = [st(2, "2: SD Card", "sdmc:")]
        self.assertIsNone(app_server._find_direct_storage(lst, "sd"))
        self.assertIsNone(app_server._find_direct_storage(lst, "nand"))

    def test_normalize(self):
        self.assertEqual(app_server.normalize_direct_target(None), "nand")
        self.assertEqual(app_server.normalize_direct_target("SD"), "sd")
        self.assertEqual(app_server.normalize_direct_target("nand"), "nand")
        with self.assertRaises(mtp.MtpError):
            app_server.normalize_direct_target("usb")


class TargetCaseMixin:
    transport_cls = NewNroTransport

    def setUp(self):
        self.fx = Fixture(self.transport_cls)
        self.tmp = tempfile.mkdtemp(prefix="ov-target-")

    def tearDown(self):
        self.fx.close()
        shutil.rmtree(self.tmp, ignore_errors=True)

    def nup(self, name):
        p = os.path.join(self.tmp, name)
        with open(p, "wb") as f:
            f.write(b"NUP0" + os.urandom(4096))
        return p


class TestDirectTargetNewNro(TargetCaseMixin, unittest.TestCase):
    def test_status_reports_targets(self):
        s = self.fx.status()
        self.assertEqual(s["stream_storage_id"], NAND_SID)
        self.assertEqual(s["stream_sd_storage_id"], SD_STREAM_SID)
        self.assertEqual(s["direct_targets"], {"nand": True, "sd": True})

    def test_direct_install_default_nand(self):
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [self.nup("a.nup")]})
        self.assertEqual(code, 200, res)
        self.fx.wait_idle()
        self.assertEqual(self.fx.storage_of("a.nup"), NAND_SID)

    def test_direct_install_nand_explicit(self):
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [self.nup("b.nup")], "target": "nand"})
        self.assertEqual(code, 200, res)
        self.fx.wait_idle()
        self.assertEqual(self.fx.storage_of("b.nup"), NAND_SID)

    def test_direct_install_sd(self):
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [self.nup("c.nup")], "target": "sd"})
        self.assertEqual(code, 200, res)
        self.assertEqual(res["target"], "sd")
        self.fx.wait_idle()
        self.assertEqual(self.fx.storage_of("c.nup"), SD_STREAM_SID)

    def test_stream_upload_sd(self):
        code, res = self.fx.put_stream({"name": "d.nup", "direct": "1", "target": "sd"}, b"x" * 10000)
        self.assertEqual(code, 200, res)
        self.assertEqual(self.fx.storage_of("d.nup"), SD_STREAM_SID)

    def test_stream_upload_default_nand(self):
        code, res = self.fx.put_stream({"name": "e.nup", "direct": "1"}, b"y" * 10000)
        self.assertEqual(code, 200, res)
        self.assertEqual(self.fx.storage_of("e.nup"), NAND_SID)

    def test_bad_target(self):
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [self.nup("f.nup")], "target": "usb"})
        self.assertEqual(code, 400)
        self.assertIn("nand", res["error"])


class TestDirectTargetSdFirst(TargetCaseMixin, unittest.TestCase):
    transport_cls = NewNroSdFirstTransport

    def test_nand_not_confused_with_sd(self):
        s = self.fx.status()
        self.assertEqual(s["stream_storage_id"], NAND_SID)
        code, res = self.fx.put_stream({"name": "g.nup", "direct": "1"}, b"z" * 5000)
        self.assertEqual(code, 200, res)
        self.assertEqual(self.fx.storage_of("g.nup"), NAND_SID)


class LegacyTransport(MockOunceVaultTransport):
    def __init__(self):
        super().__init__()
        self.storages[STREAM_SID] = {"desc": "3: Direct NUP Install (Stream)", "vol": "stream:",
                                     "max": 238 * (1024 ** 3), "free": 86 * (1024 ** 3)}


class TestDirectTargetLegacyNro(TargetCaseMixin, unittest.TestCase):
    transport_cls = LegacyTransport

    def test_status_legacy(self):
        s = self.fx.status()
        self.assertEqual(s["stream_storage_id"], STREAM_SID)
        self.assertIsNone(s["stream_sd_storage_id"])
        self.assertEqual(s["direct_targets"], {"nand": True, "sd": False})

    def test_legacy_nand_routes_to_stream(self):
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [self.nup("h.nup")], "target": "nand"})
        self.assertEqual(code, 200, res)
        self.fx.wait_idle()
        self.assertEqual(self.fx.storage_of("h.nup"), STREAM_SID)
        code, res = self.fx.put_stream({"name": "i.nup", "direct": "1", "target": "nand"}, b"q" * 3000)
        self.assertEqual(code, 200, res)
        self.assertEqual(self.fx.storage_of("i.nup"), STREAM_SID)

    def test_legacy_sd_direct_install_clear_error(self):
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [self.nup("j.nup")], "target": "sd"})
        self.assertEqual(code, 400)
        self.assertEqual(res["error"], SD_MISSING)
        self.assertIsNone(self.fx.storage_of("j.nup"))

    def test_legacy_sd_stream_clear_error(self):
        code, res = self.fx.put_stream({"name": "k.nup", "direct": "1", "target": "sd"}, b"w" * 3000)
        self.assertEqual(code, 400)
        self.assertEqual(res["error"], SD_MISSING)
        self.assertIsNone(self.fx.storage_of("k.nup"))


CHROME = next((p for p in (
    shutil.which("google-chrome"), shutil.which("google-chrome-stable"),
    shutil.which("chromium"), shutil.which("chromium-browser"),
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
) if p and os.path.exists(p)), None)


class MinimalWS:
    def __init__(self, url, timeout=30):
        u = urllib.parse.urlparse(url)
        self.sock = socket.create_connection((u.hostname, u.port), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((f"GET {u.path} HTTP/1.1\r\nHost: {u.hostname}:{u.port}\r\nUpgrade: websocket\r\n"
                           f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("websocket handshake failed")
            buf += chunk
        self.rest = buf.split(b"\r\n\r\n", 1)[1]

    def _recv_exact(self, n):
        while len(self.rest) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise RuntimeError("websocket closed")
            self.rest += chunk
        out, self.rest = self.rest[:n], self.rest[n:]
        return out

    def send(self, text):
        data = text.encode()
        mask = os.urandom(4)
        header = bytearray([0x81])
        n = len(data)
        if n < 126:
            header.append(0x80 | n)
        elif n < 65536:
            header.append(0x80 | 126)
            header += n.to_bytes(2, "big")
        else:
            header.append(0x80 | 127)
            header += n.to_bytes(8, "big")
        self.sock.sendall(bytes(header) + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def recv(self):
        parts = []
        while True:
            b0, b1 = self._recv_exact(2)
            fin, opcode = b0 & 0x80, b0 & 0x0F
            n = b1 & 0x7F
            if n == 126:
                n = int.from_bytes(self._recv_exact(2), "big")
            elif n == 127:
                n = int.from_bytes(self._recv_exact(8), "big")
            payload = self._recv_exact(n)
            if opcode == 0x9:
                continue
            if opcode == 0x8:
                raise RuntimeError("websocket closed by peer")
            parts.append(payload)
            if fin:
                return b"".join(parts).decode("utf-8")

    def close(self):
        self.sock.close()


class CDP:
    def __init__(self, ws_url):
        self.ws = MinimalWS(ws_url)
        self.n = 0

    def call(self, method, **params):
        self.n += 1
        self.ws.send(json.dumps({"id": self.n, "method": method, "params": params}))
        while True:
            msg = json.loads(self.ws.recv())
            if msg.get("id") == self.n:
                if "error" in msg:
                    raise RuntimeError(msg["error"])
                return msg.get("result", {})

    def eval(self, expr):
        res = self.call("Runtime.evaluate", expression=expr, awaitPromise=True, returnByValue=True)
        if "exceptionDetails" in res:
            raise RuntimeError(json.dumps(res["exceptionDetails"])[:800])
        return res["result"].get("value")

    def close(self):
        try:
            self.ws.close()
        except Exception:
            pass


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@unittest.skipUnless(CHROME, "Chrome/Chromium not installed")
class TestDirectTargetUiToggle(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fx = Fixture(NewNroTransport)
        cls.profile = tempfile.mkdtemp(prefix="ov-chrome-target-")
        cls.dbg = free_port()
        cls.chrome = subprocess.Popen([
            CHROME, "--headless=new", "--no-sandbox", "--disable-gpu", "--no-first-run",
            f"--user-data-dir={cls.profile}", f"--remote-debugging-port={cls.dbg}",
            "--window-size=1240,800", "about:blank",
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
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
        if ws_url is None:
            raise RuntimeError("Chrome DevTools endpoint did not come up")
        cls.cdp = CDP(ws_url)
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
        cls.fx.close()

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov-target-ui-")
        self.load()

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def load(self):
        self.cdp.call("Page.navigate", url=f"http://127.0.0.1:{self.fx.port}/")
        self.wait_for("document.readyState === 'complete' && typeof window.__ovNativeDrop === 'function'")
        self.wait_for("swConnected === true && swStreamSdStorageId !== null && swStorages.length > 0")

    def wait_for(self, expr, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.cdp.eval(expr):
                return
            time.sleep(0.1)
        self.fail("timeout waiting for: " + expr)

    def click(self, element_id):
        x, y = self.cdp.eval("(function(){var r=document.getElementById(%s).getBoundingClientRect();"
                             "return [r.left + r.width/2, r.top + r.height/2];})()" % json.dumps(element_id))
        for t in ("mousePressed", "mouseReleased"):
            self.cdp.call("Input.dispatchMouseEvent", type=t, x=x, y=y, button="left", clickCount=1)

    def zone_center(self):
        return self.cdp.eval("(function(){var r=document.getElementById('directDropZone').getBoundingClientRect();"
                             "return [r.left + r.width/2, r.top + r.height/2];})()")

    def make_nup(self, name):
        p = os.path.join(self.tmp, name)
        with open(p, "wb") as f:
            f.write(b"NUP0" + os.urandom(2048))
        return p

    def wait_storage(self, name, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            sid = self.fx.storage_of(name)
            if sid is not None and not self.fx.ctrl.transfer_active and not self.fx.ctrl.transfer_queue:
                return sid
            time.sleep(0.05)
        return self.fx.storage_of(name)

    def test_toggle_sd_routes_native_drop_and_persists(self):
        self.cdp.eval("localStorage.removeItem('ovDirectInstallTarget')")
        self.load()
        self.assertEqual(self.cdp.eval("directTarget"), "nand")
        self.click("directTargetSd")
        self.assertEqual(self.cdp.eval("directTarget"), "sd")
        self.assertTrue(self.cdp.eval("document.getElementById('directTargetSd').classList.contains('active')"))
        self.assertEqual(self.cdp.eval("localStorage.getItem('ovDirectInstallTarget')"), "sd")
        self.assertIn("свободно", self.cdp.eval("document.getElementById('directTargetSpace').textContent"))
        # clicking the toggle must not open any dialog
        self.assertFalse(self.cdp.eval("document.getElementById('dropChoice').classList.contains('show')"))

        x, y = self.zone_center()
        res = self.cdp.eval("window.__ovNativeDrop(%s, %s, %s, false)" % (json.dumps([self.make_nup("ui_sd.nup")]), x, y))
        self.assertEqual(res["action"], "direct-install", res)
        self.assertEqual(self.wait_storage("ui_sd.nup"), SD_STREAM_SID)

        # Dock drop (forceDirectInstall) follows the toggle too
        res = self.cdp.eval("window.__ovNativeDrop(%s, -1, -1, true)" % json.dumps([self.make_nup("dock_sd.nup")]))
        self.assertEqual(res["action"], "direct-install", res)
        self.assertEqual(self.wait_storage("dock_sd.nup"), SD_STREAM_SID)

        # choice survives a reload
        self.load()
        self.assertEqual(self.cdp.eval("directTarget"), "sd")

        self.click("directTargetNand")
        self.assertEqual(self.cdp.eval("directTarget"), "nand")
        x, y = self.zone_center()
        res = self.cdp.eval("window.__ovNativeDrop(%s, %s, %s, false)" % (json.dumps([self.make_nup("ui_nand.nup")]), x, y))
        self.assertEqual(res["action"], "direct-install", res)
        self.assertEqual(self.wait_storage("ui_nand.nup"), NAND_SID)

    def test_browser_drop_stream_uses_target(self):
        self.cdp.eval("setDirectTarget('sd')")
        ok = self.cdp.eval("""
          (async function(){
            const f = new File([new Uint8Array(5000)], 'browser_sd.nup');
            await streamDroppedFiles({files: [{file: f, dir: []}], dirs: []}, true);
            return true;
          })()
        """)
        self.assertTrue(ok)
        self.assertEqual(self.wait_storage("browser_sd.nup"), SD_STREAM_SID)
        self.cdp.eval("setDirectTarget('nand')")


if __name__ == "__main__":
    unittest.main()
