#!/usr/bin/env python3
"""Tests for drag-and-drop streaming uploads (PUT /api/upload-stream) in the Mac companion."""

from __future__ import annotations

import http.client
import io
import json
import os
import socket
import sys
import tempfile
import threading
import time
import unittest
import urllib.parse
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import mtp_engine as mtp
import app_server
from test_mtp_engine import MockOunceVaultTransport

STREAM_SID = 0x00030001


class ShortReadFile:
    """rfile stand-in that returns at most a few bytes per read (like small socket reads)."""

    def __init__(self, data: bytes, step: int):
        self.data = data
        self.step = step
        self.pos = 0
        self.max_request = 0

    def read(self, n=-1):
        self.max_request = max(self.max_request, n)
        if n is None or n < 0:
            n = len(self.data) - self.pos
        n = min(n, self.step)
        out = self.data[self.pos:self.pos + n]
        self.pos += len(out)
        return out


class StreamMockTransport(MockOunceVaultTransport):
    """Mock OunceVault responder that also exposes the Direct NUP Install (Stream) storage."""

    def __init__(self):
        super().__init__()
        self.storages[STREAM_SID] = {
            "desc": "3: Direct NUP Install (Stream)",
            "vol": "stream:",
            "max": 238 * (1024 ** 3),
            "free": 86 * (1024 ** 3),
        }


class ServerFixture:
    def __init__(self, connected=True):
        self.tr = StreamMockTransport()
        self.client = mtp.MtpClient(transport=self.tr)
        if connected:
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

    def put_stream(self, query, chunks, method="PUT"):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=120)
        conn.putrequest(method, "/api/upload-stream?" + urllib.parse.urlencode(query))
        total = sum(len(c) for c in chunks)
        conn.putheader("Content-Type", "application/octet-stream")
        conn.putheader("Content-Length", str(total))
        conn.endheaders()
        for c in chunks:
            conn.send(c)
        resp = conn.getresponse()
        body = resp.read()
        conn.close()
        return resp.status, json.loads(body.decode("utf-8"))


def pattern_chunks(total, chunk=1024 * 1024):
    sent = 0
    idx = 0
    while sent < total:
        n = min(chunk, total - sent)
        block = bytes(((i + idx) * 31 + 7) & 0xFF for i in range(4096))
        data = (block * (n // 4096 + 1))[:n]
        yield data
        sent += n
        idx += 1


class TestBodyReader(unittest.TestCase):
    def test_reader_fills_exactly_despite_short_reads(self):
        data = bytes(range(256)) * 1000
        src = ShortReadFile(data, 7)
        r = app_server.HttpBodyReader(src, len(data))
        got = b""
        while True:
            part = r.read(1000)
            if not part:
                break
            if len(part) != 1000 and len(got) + len(part) != len(data):
                self.fail("short intermediate read returned")
            got += part
        self.assertEqual(got, data)
        self.assertTrue(r.complete)
        self.assertLessEqual(src.max_request, app_server.STREAM_READ_CHUNK)

    def test_reader_stops_at_content_length(self):
        src = io.BytesIO(b"abcdefEXTRA")
        r = app_server.HttpBodyReader(src, 6)
        self.assertEqual(r.read(-1), b"abcdef")
        self.assertEqual(r.read(10), b"")

    def test_reader_reports_truncated_body(self):
        src = io.BytesIO(b"abc")
        r = app_server.HttpBodyReader(src, 10)
        self.assertEqual(r.read(10), b"abc")
        self.assertFalse(r.complete)

    def test_sanitize_remote_name(self):
        self.assertEqual(app_server.sanitize_remote_name("../../etc/Game.nup"), "Game.nup")
        self.assertEqual(app_server.sanitize_remote_name("Resident Evil 4.nup"), "Resident Evil 4.nup")
        for bad in ("", "..", "/", "a/"):
            with self.assertRaises(mtp.MtpError):
                app_server.sanitize_remote_name(bad)


class TestStreamUploadEndpoint(unittest.TestCase):
    def setUp(self):
        self.fx = ServerFixture()

    def tearDown(self):
        self.fx.close()

    def find_obj(self, name, sid=None):
        for h, o in self.fx.tr.objects.items():
            if o["name"] == name and (sid is None or o["storage_id"] == sid):
                return h, o
        return None, None

    def test_regular_drop_upload_small(self):
        payload = b"hello dropped from Finder" * 100
        st, res = self.fx.put_stream(
            {"name": "desktop.txt", "storage_id": 0xFFFFFFFE, "parent_handle": mtp.ROOT_PARENT}, [payload]
        )
        self.assertEqual(st, 200, res)
        self.assertTrue(res["ok"])
        h, o = self.find_obj("desktop.txt", 0xFFFFFFFE)
        self.assertIsNotNone(o)
        self.assertEqual(o["data"], payload)
        self.assertEqual(o["parent"], mtp.ROOT_PARENT)

    def test_regular_drop_into_subfolder(self):
        games = next(h for h, o in self.fx.tr.objects.items() if o["name"] == "games")
        st, res = self.fx.put_stream(
            {"name": "in_folder.bin", "storage_id": 0xFFFFFFFE, "parent_handle": games}, [b"x" * 5000]
        )
        self.assertEqual(st, 200, res)
        _, o = self.find_obj("in_folder.bin")
        self.assertEqual(o["parent"], games)

    def test_post_also_accepted_and_unicode_name(self):
        st, res = self.fx.put_stream(
            {"name": "Pragmata тест.nsp", "storage_id": 0xFFFFFFFD, "parent_handle": mtp.ROOT_PARENT},
            [b"z" * 1234], method="POST",
        )
        self.assertEqual(st, 200, res)
        _, o = self.find_obj("Pragmata test.nsp", 0xFFFFFFFD)
        self.assertIsNotNone(o)

    def test_multi_chunk_upload_crosses_usb_chunk_boundary(self):
        total = 9 * 1024 * 1024 + 333  # > 2 x 4 MiB USB chunks
        chunks = list(pattern_chunks(total, 64 * 1024))  # small HTTP writes
        st, res = self.fx.put_stream(
            {"name": "big_drop.nsz", "storage_id": 0xFFFFFFFE, "parent_handle": mtp.ROOT_PARENT}, chunks
        )
        self.assertEqual(st, 200, res)
        _, o = self.find_obj("big_drop.nsz")
        self.assertEqual(o["size"], total)
        self.assertIsNone(o["data"])  # mock does not keep > 8 MiB payloads

    def test_direct_install_nup_drop_streams_to_stream_storage(self):
        total = 5 * 1024 * 1024 + 77
        chunks = list(pattern_chunks(total, 256 * 1024))
        st, res = self.fx.put_stream({"name": "Resident Evil 4.nup", "direct": 1}, chunks)
        self.assertEqual(st, 200, res)
        self.assertTrue(res["direct"])
        _, o = self.find_obj("Resident Evil 4.nup", STREAM_SID)
        self.assertIsNotNone(o, "dropped .nup must land in '3: Direct NUP Install (Stream)'")
        self.assertEqual(o["size"], total)
        self.assertEqual(self.fx.tr.last_prop_list_size, total)

    def test_direct_install_rejects_non_nup(self):
        st, res = self.fx.put_stream({"name": "notes.txt", "direct": 1}, [b"abc"])
        self.assertEqual(st, 400)
        self.assertIn(".nup", res["error"])

    def test_path_traversal_name_is_reduced_to_basename(self):
        st, res = self.fx.put_stream(
            {"name": "../../evil.bin", "storage_id": 0xFFFFFFFE, "parent_handle": mtp.ROOT_PARENT}, [b"abc"]
        )
        self.assertEqual(st, 200, res)
        self.assertEqual(res["name"], "evil.bin")

    def test_empty_file(self):
        st, res = self.fx.put_stream(
            {"name": "empty.txt", "storage_id": 0xFFFFFFFE, "parent_handle": mtp.ROOT_PARENT}, []
        )
        self.assertEqual(st, 200, res)
        _, o = self.find_obj("empty.txt")
        self.assertIsNotNone(o)
        self.assertEqual(o["size"], 0)

    def test_truncated_body_reports_error(self):
        conn = socket.create_connection(("127.0.0.1", self.fx.port), timeout=30)
        q = urllib.parse.urlencode({"name": "cut.bin", "storage_id": 0xFFFFFFFE, "parent_handle": mtp.ROOT_PARENT})
        req = ("PUT /api/upload-stream?" + q + " HTTP/1.1\r\nHost: x\r\nContent-Length: 1000\r\n\r\n").encode() + b"a" * 100
        conn.sendall(req)
        conn.shutdown(socket.SHUT_WR)
        data = b""
        while True:
            part = conn.recv(65536)
            if not part:
                break
            data += part
        conn.close()
        self.assertIn(b" 400 ", data.split(b"\r\n", 1)[0] + b" ")
        self.assertFalse(self.fx.ctrl.transfer_active)

    def test_missing_content_length_rejected(self):
        conn = http.client.HTTPConnection("127.0.0.1", self.fx.port, timeout=30)
        conn.putrequest("PUT", "/api/upload-stream?name=a.bin&storage_id=1")
        conn.putheader("Transfer-Encoding", "chunked")
        conn.endheaders()
        conn.send(b"0\r\n\r\n")
        resp = conn.getresponse()
        self.assertEqual(resp.status, 411)
        resp.read()
        conn.close()

    def test_progress_visible_during_stream(self):
        seen = []
        orig = self.fx.ctrl._on_progress

        def spy(done, total, mbps, eta):
            seen.append((done, total))
            orig(done, total, mbps, eta)

        self.fx.ctrl._on_progress = spy
        total = 6 * 1024 * 1024
        st, res = self.fx.put_stream(
            {"name": "progress.bin", "storage_id": 0xFFFFFFFE, "parent_handle": mtp.ROOT_PARENT},
            list(pattern_chunks(total)),
        )
        self.assertEqual(st, 200, res)
        self.assertTrue(any(0 < d < total for d, _ in seen), "progress should be reported mid-transfer")
        self.assertEqual(seen[-1], (total, total))

    def test_path_based_upload_still_works(self):
        with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tf:
            tf.write(b"path based" * 1000)
            path = tf.name
        try:
            res = self.fx.ctrl.enqueue_upload(0xFFFFFFFE, mtp.ROOT_PARENT, [path])
            self.assertEqual(res["queued"], 1)
            deadline = time.time() + 10
            name = os.path.basename(path)
            while time.time() < deadline:
                _, o = self.find_obj(name)
                if o is not None and not self.fx.ctrl.transfer_active:
                    break
                time.sleep(0.05)
            _, o = self.find_obj(name)
            self.assertIsNotNone(o)
            self.assertEqual(o["data"], b"path based" * 1000)
        finally:
            os.unlink(path)


class TestStreamUploadNotConnected(unittest.TestCase):
    def test_rejected_when_switch_not_connected(self):
        fx = ServerFixture(connected=False)
        try:
            st, res = fx.put_stream({"name": "a.bin", "storage_id": 0xFFFFFFFE}, [b"abc"])
            self.assertEqual(st, 400)
            self.assertIn("не подключён", res["error"])
        finally:
            fx.close()


class TestUiDragDrop(unittest.TestCase):
    def test_ui_has_external_drop_handlers(self):
        with open(app_server.UI_INDEX, encoding="utf-8") as f:
            html = f.read()
        self.assertIn('window.addEventListener("drop"', html)
        self.assertIn('window.addEventListener("dragover"', html)
        self.assertIn("/api/upload-stream?", html)
        self.assertIn('id="directDropZone"', html)
        self.assertIn("isExternalFileDrag", html)
        self.assertIn("pickFinderFiles()", html)  # Finder picker button unchanged
        self.assertIn('id="btnDirectInstall"', html)


if __name__ == "__main__":
    unittest.main(verbosity=2)
