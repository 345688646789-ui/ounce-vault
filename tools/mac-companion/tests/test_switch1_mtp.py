#!/usr/bin/env python3
"""Switch 1 (OunceVault NX) MTP discovery, storage list without user:/, and Direct Install routing."""

import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

import mtp_engine as mtp
from mtp_engine import DeviceInfo, StorageInfo, select_ouncevault_usb_device, classify_ouncevault_console
from app_server import _find_direct_storage, AppController


class FakeUsb:
    def __init__(self, vid, pid, product="", mtp=True):
        self.idVendor = vid
        self.idProduct = pid
        self.product = product
        self.mtp = mtp


def fake_find_mtp(dev):
    if getattr(dev, "mtp", False):
        return object(), object(), object()
    return None, None, None


class Switch1UsbMatchTests(unittest.TestCase):
    def test_prefers_haze_pid_used_by_both_consoles(self):
        sw = FakeUsb(0x057E, 0x201D, "OunceVault NX")
        other = FakeUsb(0x1234, 0x0001, "Camera", mtp=True)
        picked = select_ouncevault_usb_device([other, sw], fake_find_mtp)
        self.assertIs(picked, sw)

    def test_matches_switch1_default_nintendo_pid_with_mtp_interface(self):
        sw1 = FakeUsb(0x057E, 0x2000, "Nintendo Switch", mtp=True)
        camera = FakeUsb(0x04A9, 0x0001, "Camera", mtp=True)
        picked = select_ouncevault_usb_device([camera, sw1], fake_find_mtp)
        self.assertIs(picked, sw1)

    def test_matches_nintendo_mtp_even_when_pid_is_unknown(self):
        sw1 = FakeUsb(0x057E, 0x3000, "OunceVault NX", mtp=True)
        picked = select_ouncevault_usb_device([sw1], fake_find_mtp)
        self.assertIs(picked, sw1)

    def test_ignores_nintendo_device_without_mtp_interface(self):
        dock = FakeUsb(0x057E, 0x2000, "Nintendo Switch", mtp=False)
        picked = select_ouncevault_usb_device([dock], fake_find_mtp)
        self.assertIsNone(picked)

    def test_keeps_201d_if_interface_probe_fails(self):
        sw = FakeUsb(0x057E, 0x201D, "Nintendo Switch", mtp=False)
        picked = select_ouncevault_usb_device([sw], fake_find_mtp)
        self.assertIs(picked, sw)


class Switch1StorageTests(unittest.TestCase):
    def setUp(self):
        # Switch 1 does not mount user:/, so Project Spider is absent and IDs shift.
        self.sw1 = [
            StorageInfo(0xFFFFFFFE, "2: SD Card", "", 512 << 30, 200 << 30),
            StorageInfo(0xFFFFFFFD, "3: Direct Game Install (NAND)", "", 32 << 30, 16 << 30),
            StorageInfo(0xFFFFFFFC, "4: Direct Game Install (SD Card)", "", 512 << 30, 200 << 30),
        ]
        self.sw2 = [
            StorageInfo(0xFFFFFFFE, "1: Project Spider (NAND)", "", 32 << 30, 16 << 30),
            StorageInfo(0xFFFFFFFD, "2: SD Card", "", 512 << 30, 200 << 30),
            StorageInfo(0xFFFFFFFC, "3: Direct Game Install (NAND)", "", 32 << 30, 16 << 30),
            StorageInfo(0xFFFFFFFB, "4: Direct Game Install (SD Card)", "", 512 << 30, 200 << 30),
        ]

    def test_switch1_label_from_storages_without_user_nand(self):
        info = DeviceInfo(manufacturer="Nintendo", model="Nintendo Switch")
        got = classify_ouncevault_console(info, self.sw1)
        self.assertEqual(got["device_kind"], "switch1")
        self.assertEqual(got["device_label"], "Switch 1 (OunceVault NX)")

    def test_switch1_label_from_model_string(self):
        info = DeviceInfo(manufacturer="Nintendo", model="OunceVault NX")
        got = classify_ouncevault_console(info, self.sw2)
        self.assertEqual(got["device_kind"], "switch1")

    def test_switch2_label_unchanged_when_spider_present(self):
        info = DeviceInfo(manufacturer="Nintendo", model="Nintendo Switch")
        got = classify_ouncevault_console(info, self.sw2)
        self.assertEqual(got["device_kind"], "switch2")
        self.assertEqual(got["device_label"], "Switch 2 (OunceVault)")

    def test_direct_install_routes_by_description_not_shifted_id(self):
        nand = _find_direct_storage(self.sw1, "nand")
        sd = _find_direct_storage(self.sw1, "sd")
        self.assertIsNotNone(nand)
        self.assertIsNotNone(sd)
        self.assertEqual(nand.storage_id, 0xFFFFFFFD)
        self.assertEqual(sd.storage_id, 0xFFFFFFFC)
        self.assertIn("SD Card", sd.description)
        self.assertNotIn("Project Spider", " ".join(s.description for s in self.sw1))

    def test_switch2_direct_install_ids_unchanged(self):
        self.assertEqual(_find_direct_storage(self.sw2, "nand").storage_id, 0xFFFFFFFC)
        self.assertEqual(_find_direct_storage(self.sw2, "sd").storage_id, 0xFFFFFFFB)


class Switch1DirectInstallQueueTests(unittest.TestCase):
    def test_folder_bundle_targets_switch1_direct_storages(self):
        class FakeClient:
            connected = True
            device_info = DeviceInfo(manufacturer="Nintendo", model="OunceVault NX")
            transport = None

            def get_storages(self):
                return [
                    StorageInfo(0xFFFFFFFE, "2: SD Card", "", 512 << 30, 200 << 30),
                    StorageInfo(0xFFFFFFFD, "3: Direct Game Install (NAND)", "", 32 << 30, 16 << 30),
                    StorageInfo(0xFFFFFFFC, "4: Direct Game Install (SD Card)", "", 512 << 30, 200 << 30),
                ]

        ctl = AppController.__new__(AppController)
        # Minimal controller state used by enqueue_direct_nup_install.
        import threading, collections
        ctl.state_lock = threading.RLock()
        ctl.transfer_queue = collections.deque()
        ctl._job_signal = threading.Event()
        ctl.cancel_event = threading.Event()
        ctl.client = FakeClient()
        ctl._direct_storage_ids = {}
        ctl.direct_bundle = None
        captured = []

        def fake_upload(storage_id, parent, paths, direct_target=""):
            captured.append((storage_id, list(paths), direct_target))
            return {"ok": True, "queued": len(paths)}

        ctl.enqueue_upload = fake_upload
        tmp = tempfile.mkdtemp(prefix="ov-sw1-bundle-")
        base = os.path.join(tmp, "Game [0100000000000000].nsp")
        upd = os.path.join(tmp, "Game [0100000000000800][v65536].nsp")
        dlc_dir = os.path.join(tmp, "DLC")
        os.makedirs(dlc_dir)
        dlc = os.path.join(dlc_dir, "Game DLC [0100000000001001].nsp")
        for p in (base, upd, dlc):
            with open(p, "wb") as f:
                f.write(b"nsp")
        res = ctl.enqueue_direct_nup_install([tmp], target="sd")
        self.assertTrue(res.get("bundle"))
        self.assertEqual(res.get("storage_id"), 0xFFFFFFFC)
        self.assertEqual(len(ctl.transfer_queue), 1)
        job = ctl.transfer_queue[0]
        self.assertEqual(job.storage_id, 0xFFFFFFFC)
        self.assertEqual(job.direct_target, "sd")
        self.assertEqual([it.phase_label for it in job.bundle_items], ["Base", "Update", "DLC"])


if __name__ == "__main__":
    unittest.main()
