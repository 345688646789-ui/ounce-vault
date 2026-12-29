#!/usr/bin/env python3
"""Tests for the full SD card backup (POST /api/backup-sd) in the Mac companion."""

from __future__ import annotations

import collections
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.error
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mtp_engine as mtp
import app_server
from test_drag_drop_stream import ServerFixture

SD_SID = 0xFFFFFFFD


def http_json(port, path, body=None, method=None):
    data = None if body is None else json.dumps(body).encode("utf-8")
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=data,
                                 method=method or ("POST" if data is not None else "GET"))
    if data is not None:
        req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8"))


class BackupBase(unittest.TestCase):
    def setUp(self):
        self.fx = ServerFixture()
        self.tmp = tempfile.mkdtemp(prefix="ov-sd-backup-")
        self.dest = os.path.join(self.tmp, "Switch2-SD-Backup")
        self.expected = {}   # rel path -> bytes
        self.expected_dirs = set()

    def tearDown(self):
        self.fx.close()
        shutil.rmtree(self.tmp, ignore_errors=True)

    # mock SD helpers
    def add(self, rel, data=None, folder=False, sid=SD_SID):
        parts = rel.split("/")
        parent = mtp.ROOT_PARENT
        for i, comp in enumerate(parts):
            last = i == len(parts) - 1
            found = None
            for h, o in self.fx.tr.objects.items():
                if o["storage_id"] == sid and o["parent"] == parent and o["name"] == comp:
                    found = h
                    break
            if found is None:
                h = self.fx.tr._alloc_handle()
                is_folder = (not last) or folder
                self.fx.tr.objects[h] = {
                    "storage_id": sid, "parent": parent, "name": comp, "is_folder": is_folder,
                    "size": 0 if is_folder else len(data or b""),
                    "data": None if is_folder else (data or b""),
                }
                found = h
            parent = found
        return parent

    def seed_sd(self):
        files = {
            "hbmenu.nro": b"nro" * 100,
            "switch/ouncevault/bgm.wav": b"RIFF" * 5000,
            "switch/ouncevault/config.txt": "настройки".encode("utf-8"),
            "Nintendo/Contents/registered/0000/game.nca": bytes(range(256)) * 400,
            "Игры/Демон Соулс/сейв данные.bin": "кириллица".encode("utf-8") * 300,
            ".hidden_file": b"dot",
            "atmosphere/empty_marker": b"",
        }
        for rel, data in files.items():
            self.add(rel, data)
        for d in ("empty_dir", "switch/empty_sub", "Пустая папка"):
            self.add(d, folder=True)
        self.expected = dict(files)
        self.expected_dirs = {"empty_dir", "switch/empty_sub", "Пустая папка", "switch", "switch/ouncevault",
                              "Nintendo", "Nintendo/Contents", "Nintendo/Contents/registered",
                              "Nintendo/Contents/registered/0000", "Игры", "Игры/Демон Соулс", "atmosphere"}

    def start(self, dest=None, **extra):
        body = {"dest_dir": dest or self.dest}
        body.update(extra)
        return http_json(self.fx.port, "/api/backup-sd", body)

    def wait_done(self, timeout=30):
        deadline = time.time() + timeout
        while time.time() < deadline:
            st, s = http_json(self.fx.port, "/api/status")
            bk = s.get("backup")
            if bk and bk["phase"] in ("done", "canceled", "error") and not s["transfer"]["active"]:
                return s
            time.sleep(0.05)
        self.fail("backup did not finish: " + json.dumps(http_json(self.fx.port, "/api/status")[1].get("backup"), ensure_ascii=False))

    def read(self, rel):
        with open(os.path.join(self.dest, *rel.split("/")), "rb") as f:
            return f.read()

    def ovparts(self):
        out = []
        for root, _d, fs in os.walk(self.dest):
            out += [os.path.join(root, f) for f in fs if f.endswith(".ovpart")]
        return out


class TestSdBackup(BackupBase):
    def test_full_recursive_backup_with_empty_dirs_and_cyrillic(self):
        self.seed_sd()
        st, res = self.start()
        self.assertEqual(st, 200, res)
        self.assertEqual(res["storage_id"], SD_SID)
        s = self.wait_done()
        bk = s["backup"]
        self.assertEqual(bk["phase"], "done", bk)
        self.assertEqual(bk["failed_files"], 0, bk)
        self.assertEqual(bk["total_files"], len(self.expected))
        self.assertEqual(bk["done_files"], len(self.expected))
        self.assertEqual(bk["skipped_files"], 0)
        self.assertEqual(bk["total_bytes"], sum(len(v) for v in self.expected.values()))
        self.assertEqual(bk["done_bytes"], bk["total_bytes"])
        for rel, data in self.expected.items():
            self.assertEqual(self.read(rel), data, rel)
        for d in self.expected_dirs:
            self.assertTrue(os.path.isdir(os.path.join(self.dest, *d.split("/"))), d)
        self.assertEqual(self.ovparts(), [])
        self.assertIn("Бэкап SD завершён", bk["summary"])
        self.assertIn("ошибок 0", bk["summary"])
        self.assertEqual(s["last_notice"], bk["summary"])
        # NAND storage content must not be part of the SD backup
        self.assertFalse(os.path.exists(os.path.join(self.dest, "games")))

    def test_sd_detected_when_nand_not_mounted(self):
        # SD becomes the first storage (0xFFFFFFFE) if Project Spider is not exposed
        tr = self.fx.tr
        for o in tr.objects.values():
            if o["storage_id"] == SD_SID:
                o["storage_id"] = 0xFFFFFFFE
        tr.storages = {
            0xFFFFFFFE: {"desc": "2: SD Card", "vol": "sdmc:", "max": 1, "free": 1},
            0xFFFFFFFD: {"desc": "3: Direct NUP Install (Stream)", "vol": "stream:", "max": 1, "free": 1},
        }
        self.add("only_sd.txt", b"sd", sid=0xFFFFFFFE)
        st, res = self.start()
        self.assertEqual(st, 200, res)
        self.assertEqual(res["storage_id"], 0xFFFFFFFE)
        bk = self.wait_done()["backup"]
        self.assertEqual(bk["phase"], "done")
        self.assertEqual(self.read("only_sd.txt"), b"sd")

    def test_smart_resume_skips_same_size_and_redownloads_partial(self):
        self.seed_sd()
        self.start()
        bk = self.wait_done()["backup"]
        self.assertEqual(bk["phase"], "done")

        # Simulate an interrupted run: one file missing, one truncated (different size), one stale .ovpart
        os.remove(os.path.join(self.dest, "hbmenu.nro"))
        with open(os.path.join(self.dest, "switch", "ouncevault", "bgm.wav"), "wb") as f:
            f.write(b"RIFF")
        with open(os.path.join(self.dest, "hbmenu.nro.ovpart"), "wb") as f:
            f.write(b"stale partial")
        untouched = os.path.join(self.dest, ".hidden_file")
        old_mtime = os.stat(untouched).st_mtime_ns

        gets = []
        orig = self.fx.client.get_file

        def spy(handle, local_path, **kw):
            gets.append(os.path.relpath(local_path, self.dest))
            return orig(handle, local_path, **kw)

        self.fx.client.get_file = spy
        st, res = self.start()  # skip_existing defaults to true
        self.assertEqual(st, 200, res)
        bk = self.wait_done()["backup"]
        self.assertEqual(bk["phase"], "done", bk)
        self.assertEqual(bk["skipped_files"], len(self.expected) - 2)
        self.assertEqual(sorted(gets), sorted(["hbmenu.nro", os.path.join("switch", "ouncevault", "bgm.wav")]))
        self.assertEqual(bk["done_bytes"], bk["total_bytes"])  # progress reaches 100%
        self.assertEqual(self.read("hbmenu.nro"), self.expected["hbmenu.nro"])
        self.assertEqual(self.read("switch/ouncevault/bgm.wav"), self.expected["switch/ouncevault/bgm.wav"])
        self.assertEqual(os.stat(untouched).st_mtime_ns, old_mtime)
        self.assertEqual(self.ovparts(), [])

    def test_skip_existing_false_redownloads_everything(self):
        self.seed_sd()
        self.start()
        self.wait_done()
        self.start(skip_existing=False)
        bk = self.wait_done()["backup"]
        self.assertEqual(bk["skipped_files"], 0)
        self.assertEqual(bk["phase"], "done")

    def test_cancel_mid_file_removes_ovpart_and_resume_works(self):
        self.seed_sd()
        big = b"B" * (3 * 1024 * 1024)
        self.add("big/big.bin", big)
        self.expected["big/big.bin"] = big
        orig = self.fx.client.get_file
        state = {"cancelled": False}

        def slow(handle, local_path, progress_cb=None, cancel_event=None):
            if local_path.endswith("big.bin") and not state["cancelled"]:
                # emulate a cancel arriving while the file is streaming into .ovpart
                with open(local_path + ".ovpart", "wb") as f:
                    f.write(b"B" * 1000)
                state["cancelled"] = True
                cancel_event.set()
                try:
                    os.remove(local_path + ".ovpart")
                except OSError:
                    pass
                raise mtp.MtpCancelled("Скачивание отменено пользователем")
            return orig(handle, local_path, progress_cb=progress_cb, cancel_event=cancel_event)

        self.fx.client.get_file = slow
        self.start()
        s = self.wait_done()
        bk = s["backup"]
        self.assertEqual(bk["phase"], "canceled", bk)
        self.assertFalse(os.path.exists(os.path.join(self.dest, "big", "big.bin")))
        self.assertEqual(self.ovparts(), [])
        self.assertIn("докачка", bk["summary"])

        self.fx.client.get_file = orig
        self.start()
        bk = self.wait_done()["backup"]
        self.assertEqual(bk["phase"], "done", bk)
        self.assertEqual(bk["failed_files"], 0)
        self.assertGreater(bk["skipped_files"], 0)
        self.assertEqual(self.read("big/big.bin"), big)
        for rel, data in self.expected.items():
            self.assertEqual(self.read(rel), data, rel)

    def test_one_failing_file_does_not_abort_backup(self):
        self.seed_sd()
        bad = self.add("locked/locked.bin", b"secret")
        self.add("zzz_after.txt", b"after")
        orig = self.fx.client.get_file

        def flaky(handle, local_path, **kw):
            if handle == bad:
                raise mtp.MtpProtocolError("MTP ошибка 0x2002", response_code=0x2002)
            return orig(handle, local_path, **kw)

        self.fx.client.get_file = flaky
        self.start()
        s = self.wait_done()
        bk = s["backup"]
        self.assertEqual(bk["phase"], "done", bk)
        self.assertEqual(bk["failed_files"], 1)
        self.assertEqual(bk["failed_list"][0]["path"], "locked/locked.bin")
        self.assertFalse(os.path.exists(os.path.join(self.dest, "locked", "locked.bin")))
        self.assertEqual(self.read("zzz_after.txt"), b"after")
        for rel, data in self.expected.items():
            self.assertEqual(self.read(rel), data, rel)
        self.assertIn("ошибок 1", bk["summary"])
        self.assertIn("НЕ все файлы", bk["summary"])
        self.assertEqual(self.ovparts(), [])

    def test_insufficient_disk_space_fails_fast(self):
        self.seed_sd()
        Usage = collections.namedtuple("Usage", "total used free")
        orig = app_server.shutil.disk_usage
        app_server.shutil.disk_usage = lambda p: Usage(1000, 999, 10)
        try:
            st, res = self.start()
            self.assertEqual(st, 200, res)
            s = self.wait_done()
        finally:
            app_server.shutil.disk_usage = orig
        bk = s["backup"]
        self.assertEqual(bk["phase"], "error", bk)
        self.assertIn("Недостаточно места", bk["summary"])
        self.assertIn("нужно", bk["summary"])
        self.assertIn("свободно", bk["summary"])
        for rel in self.expected:
            self.assertFalse(os.path.exists(os.path.join(self.dest, *rel.split("/"))), rel)

    def test_path_traversal_names_are_rejected(self):
        self.seed_sd()
        outside = os.path.join(self.tmp, "evil.txt")
        for bad in ("../evil.txt", "..", "a/b"):
            h = self.fx.tr._alloc_handle()
            self.fx.tr.objects[h] = {"storage_id": SD_SID, "parent": mtp.ROOT_PARENT, "name": bad,
                                     "is_folder": False, "size": 3, "data": b"bad"}
        self.start()
        bk = self.wait_done()["backup"]
        self.assertEqual(bk["phase"], "done", bk)
        self.assertEqual(bk["failed_files"], 3)
        self.assertFalse(os.path.exists(outside))
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "a")))
        self.assertEqual(sorted(os.listdir(self.tmp)), ["Switch2-SD-Backup"])

    def test_symlink_escape_is_blocked(self):
        self.seed_sd()
        os.makedirs(self.dest)
        outside_dir = os.path.join(self.tmp, "outside")
        os.makedirs(outside_dir)
        os.symlink(outside_dir, os.path.join(self.dest, "switch"))
        self.start()
        bk = self.wait_done()["backup"]
        self.assertEqual(bk["phase"], "done", bk)
        self.assertGreaterEqual(bk["failed_files"], 1)
        self.assertEqual(os.listdir(outside_dir), [])

    def test_rejected_when_not_connected_or_busy_or_bad_dest(self):
        st, res = http_json(self.fx.port, "/api/backup-sd", {"dest_dir": ""})
        self.assertEqual(st, 400)
        f = os.path.join(self.tmp, "file.txt")
        open(f, "w").close()
        st, res = self.start(dest=f)
        self.assertEqual(st, 400)
        self.assertIn("не является папкой", res["error"])
        fx2 = ServerFixture(connected=False)
        try:
            st, res = http_json(fx2.port, "/api/backup-sd", {"dest_dir": self.dest})
            self.assertEqual(st, 400)
            self.assertIn("не подключён", res["error"])
        finally:
            fx2.close()

    def test_tilde_and_relative_expansion_and_creates_dest(self):
        self.seed_sd()
        nested = os.path.join(self.tmp, "a", "b", "Switch2-SD-Backup")
        st, res = self.start(dest=nested)
        self.assertEqual(st, 200, res)
        self.assertTrue(os.path.isdir(nested))
        self.assertEqual(self.wait_done()["backup"]["phase"], "done")


# ---- UI flow in headless Chrome -------------------------------------------------
from test_native_drop_bridge import CHROME, CDP, MinimalWS, free_port  # noqa: E402


@unittest.skipUnless(CHROME, "Chrome/Chromium not installed")
class TestSdBackupUi(BackupBase):
    @classmethod
    def setUpClass(cls):
        cls.profile = tempfile.mkdtemp(prefix="ov-chrome-bk-")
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

    def wait_for(self, expr, timeout=20):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.cdp.eval(expr):
                return
            time.sleep(0.1)
        self.fail("timeout waiting for: " + expr)

    def open_page(self):
        self.cdp.call("Page.navigate", url=f"http://127.0.0.1:{self.fx.port}/")
        self.wait_for("document.readyState === 'complete' && typeof openBackupModal === 'function'")

    def test_button_disabled_until_connected_then_modal_and_backup(self):
        self.seed_sd()
        self.open_page()
        self.wait_for("macPath !== ''")
        self.wait_for("swConnected === true")
        self.wait_for("document.getElementById('btnBackupSd').disabled === false")
        self.assertIn("Бэкап всей SD", self.cdp.eval("document.getElementById('btnBackupSd').textContent"))

        self.cdp.eval("document.getElementById('btnBackupSd').click()")
        self.assertTrue(self.cdp.eval("document.getElementById('backupModal').classList.contains('show')"))
        mac = self.cdp.eval("macPath")
        self.assertEqual(self.cdp.eval("document.getElementById('backupDest').value"),
                         os.path.join(mac, "Switch2-SD-Backup"))
        self.assertTrue(self.cdp.eval("document.getElementById('backupSkip').checked"))

        self.cdp.eval("document.getElementById('backupDest').value = " + json.dumps(self.dest))
        self.cdp.eval("document.getElementById('backupStartBtn').click()")
        self.wait_for("!document.getElementById('backupModal').classList.contains('show')")
        self.wait_for("document.getElementById('bannerText').textContent.indexOf('Бэкап SD завершён') === 0", timeout=30)
        banner = self.cdp.eval("document.getElementById('bannerText').textContent")
        self.assertIn(self.dest, banner)
        self.assertIn("ошибок 0", banner)
        self.assertIn("Бэкап SD завершён", self.cdp.eval("document.getElementById('backupDetails').textContent"))
        for rel, data in self.expected.items():
            self.assertEqual(self.read(rel), data, rel)
        self.wait_for("document.getElementById('btnBackupSd').disabled === false")

        # Second click resumes into the same folder: everything skipped
        self.cdp.eval("document.getElementById('btnBackupSd').click()")
        self.cdp.eval("document.getElementById('backupDest').value = " + json.dumps(self.dest))
        self.cdp.eval("document.getElementById('backupStartBtn').click()")
        self.wait_for("document.getElementById('bannerText').textContent.indexOf('пропущено " +
                      str(len(self.expected)) + "') > 0", timeout=30)

    def test_failed_files_are_listed_in_ui(self):
        self.seed_sd()
        bad = self.add("locked.bin", b"x")
        orig = self.fx.client.get_file

        def flaky(handle, local_path, **kw):
            if handle == bad:
                raise mtp.MtpProtocolError("MTP ошибка 0x2002")
            return orig(handle, local_path, **kw)

        self.fx.client.get_file = flaky
        self.open_page()
        self.wait_for("swConnected === true && document.getElementById('btnBackupSd').disabled === false")
        self.cdp.eval("openBackupModal()")
        self.cdp.eval("document.getElementById('backupDest').value = " + json.dumps(self.dest))
        self.cdp.eval("startSdBackup()")
        self.wait_for("document.getElementById('bannerText').textContent.indexOf('ошибок 1') > 0", timeout=30)
        self.assertTrue(self.cdp.eval("document.getElementById('banner').className.indexOf('err') > 0"))
        det = self.cdp.eval("document.getElementById('backupDetails').textContent")
        self.assertIn("locked.bin", det)

    def test_button_disabled_when_not_connected(self):
        self.fx.ctrl.client.close()
        self.open_page()
        time.sleep(1.5)
        self.assertTrue(self.cdp.eval("document.getElementById('btnBackupSd').disabled"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
