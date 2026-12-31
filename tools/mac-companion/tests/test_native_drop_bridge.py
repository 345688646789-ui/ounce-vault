#!/usr/bin/env python3
"""Headless-Chrome test for the native macOS drop bridge (window.__ovNativeDrop / __ovNativeDragState).

The Swift app passes absolute local paths of files dropped from Finder; the page must send them
to app_server.py's local-path APIs (POST /api/upload, POST /api/direct-install) without dialogs.
Skipped automatically when Google Chrome / Chromium is not installed.
"""

from __future__ import annotations

import base64
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mtp_engine as mtp
import app_server
from test_drag_drop_stream import STREAM_SID, ServerFixture

CHROME = next((p for p in (
    shutil.which("google-chrome"), shutil.which("google-chrome-stable"),
    shutil.which("chromium"), shutil.which("chromium-browser"),
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
) if p and os.path.exists(p)), None)


class CDP:
    def __init__(self, ws_url):
        import websocket  # optional dependency
        self.ws = websocket.create_connection(ws_url, timeout=30)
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


class MinimalWS:
    """Tiny RFC 6455 client (text frames only) so the test needs no third-party packages."""

    def __init__(self, url, timeout=30):
        from urllib.parse import urlparse
        u = urlparse(url)
        self.sock = socket.create_connection((u.hostname, u.port), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        req = (f"GET {u.path} HTTP/1.1\r\nHost: {u.hostname}:{u.port}\r\nUpgrade: websocket\r\n"
               f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n")
        self.sock.sendall(req.encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("websocket handshake failed")
            buf += chunk
        if b" 101 " not in buf.split(b"\r\n", 1)[0]:
            raise RuntimeError("websocket handshake rejected: " + buf[:100].decode(errors="replace"))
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
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        self.sock.sendall(bytes(header) + mask + masked)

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
            if opcode == 0x9:  # ping
                continue
            if opcode == 0x8:
                raise RuntimeError("websocket closed by peer")
            parts.append(payload)
            if fin:
                return b"".join(parts).decode("utf-8")

    def close(self):
        self.sock.close()


@unittest.skipUnless(CHROME, "Chrome/Chromium not installed")
class TestNativeDropBridge(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fx = ServerFixture()
        cls.profile = tempfile.mkdtemp(prefix="ov-chrome-")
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
        cls.fx.close()

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov-native-drop-")
        self.cdp.call("Page.navigate", url=f"http://127.0.0.1:{self.fx.port}/")
        self.wait_for("document.readyState === 'complete' && typeof window.__ovNativeDrop === 'function'")
        self.wait_for("swConnected === true && swStorageId !== null")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    # helpers
    def wait_for(self, expr, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.cdp.eval(expr):
                return
            time.sleep(0.1)
        self.fail("timeout waiting for: " + expr)

    def make_file(self, rel, data=b"native drop"):
        p = os.path.join(self.tmp, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
        return p

    def find_obj(self, name):
        for h, o in self.fx.tr.objects.items():
            if o["name"] == name:
                return h, o
        return None, None

    def wait_obj(self, name, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            h, o = self.find_obj(name)
            if o is not None and not self.fx.ctrl.transfer_active and not self.fx.ctrl.transfer_queue:
                return o
            time.sleep(0.05)
        return self.find_obj(name)[1]

    def zone_center(self):
        return self.cdp.eval("(function(){var r=document.getElementById('directDropZone').getBoundingClientRect();"
                             "return [r.left + r.width/2, r.top + r.height/2];})()")

    def native_drop(self, paths, x, y, force=False):
        expr = ("window.__ovNativeDrop(" + json.dumps(paths) + ", " + json.dumps(x) + ", "
                + json.dumps(y) + ", " + ("true" if force else "false") + ")")
        return self.cdp.eval(expr)

    def dialog_shown(self):
        return self.cdp.eval("document.getElementById('dropChoice').classList.contains('show')")

    # tests
    def test_bridge_functions_exist_and_browser_fallback_kept(self):
        self.assertTrue(self.cdp.eval("typeof window.__ovNativeDrop === 'function'"))
        self.assertTrue(self.cdp.eval("typeof window.__ovNativeDragState === 'function'"))
        with open(app_server.UI_INDEX, encoding="utf-8") as f:
            html = f.read()
        self.assertIn('window.addEventListener("drop"', html)
        self.assertIn("/api/upload-stream?", html)

    def test_drop_outside_zone_uploads_local_path_into_open_folder(self):
        p = self.make_file("native_outside.bin", b"outside" * 100)
        res = self.native_drop([p], 900, 500)
        self.assertEqual(res["action"], "upload", res)
        o = self.wait_obj("native_outside.bin")
        self.assertIsNotNone(o)
        self.assertEqual(o["data"], b"outside" * 100)
        self.assertEqual(o["parent"], mtp.ROOT_PARENT)
        self.assertFalse(self.dialog_shown())

    def test_drop_into_open_subfolder(self):
        games = next(h for h, o in self.fx.tr.objects.items() if o["name"] == "games")
        self.cdp.eval("swCrumbs = [{name:'/', handle: ROOT_PARENT}, {name:'games', handle: " + str(games) + "}];")
        p = self.make_file("native_in_games.bin", b"games")
        res = self.native_drop([p], 900, 500)
        self.assertEqual(res["action"], "upload", res)
        o = self.wait_obj("native_in_games.bin")
        self.assertIsNotNone(o)
        self.assertEqual(o["parent"], games)

    def test_drop_folder_uploads_recursively(self):
        self.make_file("NativeFolder/inner.txt", b"inner")
        folder = os.path.join(self.tmp, "NativeFolder")
        res = self.native_drop([folder], 900, 500)
        self.assertEqual(res["action"], "upload", res)
        o = self.wait_obj("inner.txt")
        self.assertIsNotNone(o)
        _, fo = self.find_obj("NativeFolder")
        self.assertIsNotNone(fo)
        self.assertEqual(o["parent"], self.find_obj("NativeFolder")[0])

    def test_nup_on_direct_zone_starts_direct_install(self):
        p = self.make_file("Native Direct.nup", b"nup" * 1000)
        x, y = self.zone_center()
        res = self.native_drop([p], x, y)
        self.assertEqual(res["action"], "direct-install", res)
        o = self.wait_obj("Native Direct.nup")
        self.assertIsNotNone(o)
        self.assertEqual(o["storage_id"], STREAM_SID)
        self.assertFalse(self.dialog_shown())

    def test_nup_outside_zone_goes_to_open_folder(self):
        p = self.make_file("native_plain.nup", b"nup")
        res = self.native_drop([p], 900, 500)
        self.assertEqual(res["action"], "upload", res)
        o = self.wait_obj("native_plain.nup")
        self.assertIsNotNone(o)
        self.assertNotEqual(o["storage_id"], STREAM_SID)

    def test_force_direct_install_from_dock_icon(self):
        p = self.make_file("Dock Drop.nup", b"dock" * 10)
        res = self.native_drop([p], -1, -1, force=True)
        self.assertEqual(res["action"], "direct-install", res)
        o = self.wait_obj("Dock Drop.nup")
        self.assertIsNotNone(o)
        self.assertEqual(o["storage_id"], STREAM_SID)

    def test_non_nup_on_direct_zone_uploads_to_open_folder(self):
        p = self.make_file("native_not_game.txt", b"nsp")
        x, y = self.zone_center()
        res = self.native_drop([p], x, y)
        self.assertEqual(res["action"], "upload", res)
        o = self.wait_obj("native_not_game.txt")
        self.assertIsNotNone(o)
        self.assertNotEqual(o["storage_id"], STREAM_SID)

    def test_drag_state_toggles_highlight(self):
        x, y = self.zone_center()
        st = self.cdp.eval(f"window.__ovNativeDragState(true, {x}, {y})")
        self.assertTrue(st["direct"])
        self.assertTrue(self.cdp.eval("document.getElementById('directDropZone').classList.contains('drop-target')"))
        self.assertTrue(self.cdp.eval("document.getElementById('dropOverlay').classList.contains('show')"))
        st = self.cdp.eval("window.__ovNativeDragState(true, 900, 500)")
        self.assertFalse(st["direct"])
        self.assertFalse(self.cdp.eval("document.getElementById('directDropZone').classList.contains('drop-target')"))
        self.assertTrue(self.cdp.eval("document.getElementById('swPane').classList.contains('drop-target')"))
        self.cdp.eval("window.__ovNativeDragState(false, 0, 0)")
        self.assertFalse(self.cdp.eval("document.getElementById('dropOverlay').classList.contains('show')"))
        self.assertFalse(self.cdp.eval("document.getElementById('swPane').classList.contains('drop-target')"))

    def test_paths_with_quotes_and_unicode(self):
        p = self.make_file("Тест 'quote' & \"dq\".bin", b"u")
        res = self.native_drop([p], 900, 500)
        self.assertEqual(res["action"], "upload", res)
        o = self.wait_obj("""Test 'quote' & _dq_.bin""")
        self.assertIsNotNone(o)
        self.assertTrue(os.path.isfile(p))


if __name__ == "__main__":
    unittest.main(verbosity=2)
