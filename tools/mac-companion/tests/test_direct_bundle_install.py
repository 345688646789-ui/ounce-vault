#!/usr/bin/env python3
"""Tests for Folder & Multi-File Bundle Direct Install (Base -> Update -> DLC)."""

from __future__ import annotations

import http.client
import json
import os
import shutil
import sys
import tempfile
import threading
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mtp_engine as mtp
import app_server
from test_direct_target_sd import Fixture, NewNroTransport, NAND_SID, SD_STREAM_SID


def _make_file(root: str, rel: str, size: int = 64, payload: bytes | None = None) -> str:
    p = os.path.join(root, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        if payload is not None:
            f.write(payload)
        else:
            f.write(b"\x00" * size)
    return p


class TestDirectBundlePlanner(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov-bundle-test-")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_recursive_scan_skips_macos_junk_and_deduplicates(self):
        folder = os.path.join(self.tmp, "GameBundle")
        base = _make_file(folder, "Game [0100111122220000][v0].nsp", size=5000)
        _make_file(folder, "._Game [0100111122220000][v0].nsp", size=4096)
        _make_file(folder, ".DS_Store", size=128)
        _make_file(folder, "__MACOSX/Game [0100111122220000][v0].nsp", size=4096)
        _make_file(folder, ".hidden_dir/secret.nsp", size=2048)
        _make_file(folder, "readme.txt", size=32)
        dlc = _make_file(folder, "DLC/Bonus.nsp", size=500)
        _make_file(folder, "DLC/._Bonus.nsp", size=128)

        # Pass both the folder and a duplicate explicit file path
        plan = app_server.plan_direct_install_bundle([folder, base, dlc])
        self.assertEqual([it.name for it in plan], ["Game [0100111122220000][v0].nsp", "Bonus.nsp"])
        self.assertEqual([it.phase_label for it in plan], ["Base", "DLC"])

    def test_south_park_realistic_bundle_layout(self):
        sp = os.path.join(self.tmp, "South Park The Fractured But Whole")
        # Root base (larger) + root update (smaller) + DLC/ subfolder with 6 .nsp files
        _make_file(sp, "South Park The Fractured But Whole.nsz", size=93600)
        _make_file(sp, "South Park The Fractured But Whole [UPD].nsz", size=46200)
        for i in (6, 2, 10, 1, 4, 3):
            _make_file(sp, f"DLC/South Park DLC {i}.nsp", size=1000 + i)

        info = app_server.inspect_direct_install_paths([sp])
        plan = info["items"]
        self.assertEqual(len(plan), 8)
        self.assertEqual(info["counts"], {"base": 1, "update": 1, "dlc": 6})
        self.assertEqual(plan[0].name, "South Park The Fractured But Whole.nsz")
        self.assertEqual(plan[0].phase_label, "Base")
        self.assertEqual(plan[1].name, "South Park The Fractured But Whole [UPD].nsz")
        self.assertEqual(plan[1].phase_label, "Update")
        self.assertEqual(
            [it.name for it in plan[2:]],
            [
                "South Park DLC 1.nsp",
                "South Park DLC 2.nsp",
                "South Park DLC 3.nsp",
                "South Park DLC 4.nsp",
                "South Park DLC 6.nsp",
                "South Park DLC 10.nsp",
            ],
        )
        self.assertTrue(all(it.phase_label == "DLC" for it in plan[2:]))

    def test_unlabelled_root_files_tiebreak_by_size_descending(self):
        sp = os.path.join(self.tmp, "SouthParkUnlabelled")
        _make_file(sp, "a_smaller_patch.nsz", size=46200)
        _make_file(sp, "z_bigger_base.nsz", size=93600)
        _make_file(sp, "DLC/pack1.nsp", size=1200)

        plan = app_server.plan_direct_install_bundle([sp])
        self.assertEqual(
            [it.name for it in plan],
            ["z_bigger_base.nsz", "a_smaller_patch.nsz", "pack1.nsp"],
        )

    def test_explicit_title_ids_and_version_ordering(self):
        d = os.path.join(self.tmp, "TidBundle")
        _make_file(d, "Title [010074F003996000][v0].nsp", size=20000)       # Base ...000
        _make_file(d, "Title [010074F003996800][v131072].nsp", size=8000)   # Update ...800 v2
        _make_file(d, "Title [010074F003996800][v65536].nsp", size=7000)    # Update ...800 v1
        _make_file(d, "Title [010074F003997001][v0].nsp", size=500)         # DLC ...001
        _make_file(d, "Title [010074F003997000][v0].nsp", size=600)         # Sibling base +0x1000 DLC

        plan = app_server.plan_direct_install_bundle([d])
        self.assertEqual(
            [(it.name, it.phase_label) for it in plan],
            [
                ("Title [010074F003996000][v0].nsp", "Base"),
                ("Title [010074F003996800][v65536].nsp", "Update"),
                ("Title [010074F003996800][v131072].nsp", "Update"),
                ("Title [010074F003997000][v0].nsp", "DLC"),
                ("Title [010074F003997001][v0].nsp", "DLC"),
            ],
        )

    def test_mixed_folder_and_loose_files_and_non_games(self):
        dlc_dir = os.path.join(self.tmp, "DLC")
        _make_file(dlc_dir, "extra_a.nsp", size=300)
        _make_file(dlc_dir, "extra_b.nsp", size=400)
        base = _make_file(self.tmp, "main_game.nup", size=50000)
        upd = _make_file(self.tmp, "main_game [v65536].nsz", size=5000)
        txt = _make_file(self.tmp, "notes.txt", size=50)

        info = app_server.inspect_direct_install_paths([dlc_dir, upd, txt, base])
        self.assertEqual(info["game_count"], 4)
        self.assertEqual(info["counts"], {"base": 1, "update": 1, "dlc": 2})
        self.assertEqual(
            [it.name for it in info["items"]],
            ["main_game.nup", "main_game [v65536].nsz", "extra_a.nsp", "extra_b.nsp"],
        )
        self.assertEqual(info["other_paths"], [os.path.abspath(txt)])


class TestDirectBundleExecution(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov-bundle-exec-")
        self.fx = Fixture(NewNroTransport)
        self.fx.ctrl.direct_bundle_pace_sec = 0.01

    def tearDown(self):
        self.fx.close()
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_sequential_bundle_install_order_and_summary(self):
        sp = os.path.join(self.tmp, "South Park")
        _make_file(sp, "BaseGame.nsz", payload=b"BASE" * 200)
        _make_file(sp, "Patch [v65536].nsz", payload=b"UPDT" * 100)
        for i in range(1, 7):
            _make_file(sp, f"DLC/dlc_{i}.nsp", payload=f"DLC{i}".encode() * 20)

        sent_order = []
        seen_labels = []
        orig_send = self.fx.ctrl.client.send_direct_nup_resumable

        def spy_send(**kwargs):
            sent_order.append(kwargs["remote_name"])
            seen_labels.append(self.fx.ctrl.transfer_file)
            return orig_send(**kwargs)

        self.fx.ctrl.client.send_direct_nup_resumable = spy_send

        # Inspect endpoint
        code, insp = self.fx.post_json("/api/direct-install/inspect", {"local_paths": [sp]})
        self.assertEqual(code, 200)
        self.assertEqual(insp["game_count"], 8)
        self.assertEqual(insp["counts"], {"base": 1, "update": 1, "dlc": 6})

        # Enqueue via HTTP API -> SD target
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [sp], "target": "sd"})
        self.assertEqual(code, 200)
        self.assertTrue(res["ok"])
        self.assertTrue(res["bundle"])
        self.assertEqual(res["queued"], 8)
        self.assertEqual(res["storage_id"], SD_STREAM_SID)

        self.fx.wait_idle(timeout=20)

        self.assertEqual(
            sent_order,
            ["BaseGame.nsz", "Patch [v65536].nsz", "dlc_1.nsp", "dlc_2.nsp", "dlc_3.nsp", "dlc_4.nsp", "dlc_5.nsp", "dlc_6.nsp"],
        )
        self.assertEqual(seen_labels[0], "[1/8 Base] BaseGame.nsz")
        self.assertEqual(seen_labels[1], "[2/8 Update] Patch [v65536].nsz")
        self.assertEqual(seen_labels[2], "[3/8 DLC] dlc_1.nsp")

        st = self.fx.status()
        self.assertEqual(st["last_error"], "")
        self.assertEqual(st["last_notice"], "Installed 8/8: 1 Base, 1 Update, 6 DLC")
        self.assertEqual(st["direct_bundle"]["phase"], "done")
        self.assertEqual(st["direct_bundle"]["succeeded"], 8)
        self.assertEqual(st["direct_bundle"]["failed"], 0)
        self.assertEqual(self.fx.storage_of("BaseGame.nsz"), SD_STREAM_SID)
        self.assertEqual(self.fx.storage_of("dlc_6.nsp"), SD_STREAM_SID)

    def test_bundle_partial_failure_reports_clear_summary(self):
        d = os.path.join(self.tmp, "FailBundle")
        _make_file(d, "Base [0100AAAA00000000].nsp", payload=b"B" * 100)
        _make_file(d, "Upd [0100AAAA00000800].nsp", payload=b"U" * 80)
        _make_file(d, "DLC/good.nsp", payload=b"G" * 40)
        _make_file(d, "DLC/broken.nsp", payload=b"X" * 40)

        orig_send = self.fx.ctrl.client.send_direct_nup_resumable

        def flaky_send(**kwargs):
            if kwargs["remote_name"] == "broken.nsp":
                raise mtp.MtpError("corrupt NCA header")
            return orig_send(**kwargs)

        self.fx.ctrl.client.send_direct_nup_resumable = flaky_send

        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [d], "target": "nand"})
        self.assertEqual(code, 200)
        self.assertEqual(res["queued"], 4)
        self.fx.wait_idle(timeout=20)

        st = self.fx.status()
        self.assertEqual(st["direct_bundle"]["succeeded"], 3)
        self.assertEqual(st["direct_bundle"]["failed"], 1)
        self.assertIn("Installed 3/4: 1 Base, 1 Update, 1 DLC", st["last_error"])
        self.assertIn("1 failed: broken.nsp", st["last_error"])

    def test_single_file_direct_install_preserved(self):
        p = _make_file(self.tmp, "SingleGame.nup", payload=b"NUP" * 100)
        code, res = self.fx.post_json("/api/direct-install", {"local_paths": [p], "target": "nand"})
        self.assertEqual(code, 200)
        self.assertTrue(res["ok"])
        self.assertEqual(res["queued"], 1)
        self.assertFalse(res.get("bundle", False))
        self.assertEqual(res["storage_id"], NAND_SID)
        self.fx.wait_idle(timeout=15)
        self.assertEqual(self.fx.storage_of("SingleGame.nup"), NAND_SID)


if __name__ == "__main__":
    unittest.main(verbosity=2)
