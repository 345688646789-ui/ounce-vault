#!/usr/bin/env python3
"""Root USER NAND storage detection, SD backup isolation, and Mac UI warning."""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import app_server
from test_move_and_delete import (
    CHROME, Cdp, SD, SPIDER, STREAM, ServerFixture, free_port,
)

ROOT_SID = 0xFFFFFFFB


class St:
    def __init__(self, description, volume_label=""):
        self.description = description
        self.volume_label = volume_label
        self.storage_id = 1


class TestRootUserDetection(unittest.TestCase):
    def test_root_user_is_not_sd_or_direct(self):
        root = St("5: Root USER NAND (user:/)", "user:")
        sd = St("2: SD Card", "sdmc:")
        spider = St("1: Project Spider (NAND)", "spider:")
        direct_sd = St("4: Direct NUP Install (SD Card)", "streamsd:")
        direct_nand = St("3: Direct NUP Install (NAND)", "stream:")
        self.assertTrue(app_server.is_root_user_nand_storage(root))
        self.assertFalse(app_server.is_root_user_nand_storage(sd))
        self.assertFalse(app_server.is_root_user_nand_storage(spider))
        self.assertFalse(app_server.is_root_user_nand_storage(direct_sd))
        self.assertFalse(app_server.is_root_user_nand_storage(direct_nand))
        self.assertFalse(app_server.is_stream_storage_desc(root.description))
        self.assertIsNone(app_server._find_direct_storage([root, sd], "sd"))
        found = app_server._find_direct_storage([root, direct_sd, direct_nand], "sd")
        self.assertIs(found, direct_sd)
        found_nand = app_server._find_direct_storage([root, direct_sd, direct_nand], "nand")
        self.assertIs(found_nand, direct_nand)


class TestBackupSkipsRootUser(ServerFixture, unittest.TestCase):
    def setUp(self):
        self.start_server()

    def tearDown(self):
        self.stop_server()

    def test_auto_backup_prefers_sd_card(self):
        self.tr.storages[ROOT_SID] = ("5: Root USER NAND (user:/)", "user:")
        sid, desc = self.ctrl.find_sd_storage_id()
        self.assertEqual(sid, SD)
        self.assertIn("SD Card", desc)
        self.assertNotIn("Root USER NAND", desc)

    def test_requested_root_user_is_rejected(self):
        self.tr.storages[ROOT_SID] = ("5: Root USER NAND (user:/)", "user:")
        with self.assertRaises(Exception) as cm:
            self.ctrl.find_sd_storage_id(ROOT_SID)
        self.assertIn("Root USER NAND", str(cm.exception))


@unittest.skipUnless(CHROME, "Chrome/Chromium not installed")
class TestRootUserUi(ServerFixture, unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dbg = free_port()
        cls.profile = tempfile.mkdtemp(prefix="ov-chrome-root-")
        cls.chrome = subprocess.Popen(
            [CHROME, "--headless=new", "--no-sandbox", "--disable-gpu",
             f"--remote-debugging-port={cls.dbg}", f"--user-data-dir={cls.profile}",
             "about:blank"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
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
        self.tr.storages[ROOT_SID] = ("5: Root USER NAND (user:/)", "user:")
        self.tr.add(ROOT_SID, "Indiana Jones.nup", data=b"nup")
        self.tr.add(SD, "a.txt", data=b"sd")
        targets = json.loads(urllib.request.urlopen(f"http://127.0.0.1:{self.dbg}/json").read())
        page = next(t for t in targets if t["type"] == "page")
        self.cdp = Cdp(page["webSocketDebuggerUrl"])
        self.cdp.call("Page.enable")
        self.cdp.call("Runtime.enable")
        self.cdp.call("Page.navigate", url=f"http://127.0.0.1:{self.port}/")
        self.wait_for("document.readyState === 'complete' && typeof selectSwitchStorage === 'function'")
        self.wait_for("swConnected === true && swStorages.length >= 4")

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
        state = self.cdp.eval("JSON.stringify({swConnected, swStorageId, names: swEntries.map(e => e.name)})")
        self.fail("timeout waiting for: " + expr + " | state=" + str(state))

    def test_detection_warning_cancel_and_banner(self):
        det = self.cdp.eval("""(() => {
          const root = swStorages.find(s => (s.description || '').indexOf('Root USER NAND') >= 0);
          const sd = swStorages.find(s => (s.description || '').indexOf('SD Card') >= 0 && (s.description || '').indexOf('Direct') < 0);
          const direct = swStorages.find(s => (s.description || '').indexOf('Direct NUP') >= 0);
          return {
            root: isRootUserNandStorage(root),
            rootIsSd: isSdCardStorage(root),
            sd: isSdCardStorage(sd),
            sdIsRoot: isRootUserNandStorage(sd),
            directIsRoot: isRootUserNandStorage(direct),
            labels: Array.from(document.querySelectorAll('#storageTabs button')).map(b => b.textContent)
          };
        })()""")
        self.assertTrue(det["root"])
        self.assertFalse(det["rootIsSd"])
        self.assertTrue(det["sd"])
        self.assertFalse(det["sdIsRoot"])
        self.assertFalse(det["directIsRoot"])
        self.assertTrue(any("SD Card" in x for x in det["labels"]))
        self.assertTrue(any("Root USER NAND" in x for x in det["labels"]))

        # Start on SD Card, then cancel the root warning: selection must revert to SD.
        self.cdp.eval(f"swStorageId = {SD}; swCrumbs = [{{name: '/', handle: ROOT_PARENT}}]; rootUserNandConfirmed = false; renderStorages(); loadSwitch();")
        self.wait_for("swEntries.some(e => e.name === 'a.txt')")
        self.cdp.eval("""
          window.__confirmText = '';
          ovConfirm = async (text) => { window.__confirmText = text; return false; };
          var rootSt = swStorages.find(s => isRootUserNandStorage(s));
          selectSwitchStorage(rootSt);
        """)
        self.wait_for("window.__confirmText.indexOf('USER NAND') >= 0")
        text = self.cdp.eval("window.__confirmText")
        self.assertIn("Contents / save", text)
        self.wait_for(f"swStorageId === {SD}")
        shown = self.cdp.eval("document.getElementById('rootUserWarn').classList.contains('show')")
        self.assertFalse(shown)

        # Accept: banner appears and root listing loads.
        self.cdp.eval("""
          ovConfirm = async (text) => { window.__confirmText = text; return true; };
          var rootSt = swStorages.find(s => isRootUserNandStorage(s));
          selectSwitchStorage(rootSt);
        """)
        self.wait_for(f"swStorageId === {ROOT_SID}")
        self.wait_for("document.getElementById('rootUserWarn').classList.contains('show')")
        self.wait_for("swEntries.some(e => e.name === 'Indiana Jones.nup')")
        banner = self.cdp.eval("document.getElementById('rootUserWarn').textContent")
        self.assertIn("user:/", banner)

        # Switching back to SD hides the banner and SD stays selectable.
        self.cdp.eval(f"""
          const sd = swStorages.find(s => s.storage_id === {SD});
          selectSwitchStorage(sd);
        """)
        self.wait_for(f"swStorageId === {SD}")
        self.wait_for("!document.getElementById('rootUserWarn').classList.contains('show')")


if __name__ == "__main__":
    unittest.main()
