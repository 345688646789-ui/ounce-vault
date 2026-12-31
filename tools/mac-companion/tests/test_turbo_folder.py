#!/usr/bin/env python3
"""Unit tests for Turbo Folder Upload (OVPK1) in mtp_engine and app_server."""

import os
import struct
import sys
import tempfile
import unittest
from unittest import mock

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(TESTS_DIR))
sys.path.insert(0, TESTS_DIR)

import app_server
import mtp_engine as mtp


def parse_ovpk1_stream(raw: bytes):
    """Reference OVPK1 parser returning (header_dict, dirs_list, files_dict)."""
    if len(raw) < 24:
        raise AssertionError(f"Stream too short: {len(raw)}")
    magic, total_files, total_dirs, total_payload = struct.unpack_from("<8sIIQ", raw, 0)
    if magic != b"OVPK1\x00\x00\x00":
        raise AssertionError(f"Bad magic: {magic!r}")
    pos = 24
    dirs = []
    files = {}
    saw_eof = False
    while pos < len(raw):
        rtype, plen, size = struct.unpack_from("<BHQ", raw, pos)
        pos += 11
        if rtype == 0:
            if plen != 0 or size != 0:
                raise AssertionError("Malformed EOF record")
            saw_eof = True
            break
        rel = raw[pos : pos + plen].decode("utf-8")
        pos += plen
        if rtype == 1:
            if size != 0:
                raise AssertionError("Dir record has non-zero size")
            dirs.append(rel)
        elif rtype == 2:
            payload = raw[pos : pos + size]
            if len(payload) != size:
                raise AssertionError("Truncated file payload")
            pos += size
            files[rel] = payload
        else:
            raise AssertionError(f"Unknown record type: {rtype}")
    if not saw_eof:
        raise AssertionError("Missing EOF record")
    if pos != len(raw):
        raise AssertionError(f"Trailing bytes after EOF: {len(raw) - pos}")
    return {
        "total_files": total_files,
        "total_dirs": total_dirs,
        "total_payload_bytes": total_payload,
    }, dirs, files


class TestTurboFolderPlanAndStream(unittest.TestCase):
    def test_protocol_filename_preserved(self):
        self.assertEqual(mtp.sanitize_mtp_filename(mtp.TURBO_FOLDER_FILENAME), ".ov_turbo_upload.ovpack")
        self.assertEqual(mtp.sanitize_mtp_filename(mtp.STREAM_PROBE_FILENAME), ".ov_stream_probe.bin")
        self.assertEqual(mtp.sanitize_mtp_filename(mtp.NUP_TRAILER_FILENAME), ".ov_nup_trailer.bin")

    def test_plan_stream_roundtrip_sanitization_and_skips(self):
        with tempfile.TemporaryDirectory() as outer:
            outside_file = os.path.join(outer, "secret.txt")
            with open(outside_file, "wb") as f:
                f.write(b"TOP_SECRET")

            root = os.path.join(outer, "Poke\u0301mon™: ModPack")
            os.makedirs(os.path.join(root, "romfs", "sub_dir"))
            os.makedirs(os.path.join(root, "__MACOSX", "junk"))
            os.makedirs(os.path.join(root, "empty_folder"))

            # Junk files that must be skipped
            with open(os.path.join(root, ".DS_Store"), "wb") as f:
                f.write(b"junk1")
            with open(os.path.join(root, "._appledouble"), "wb") as f:
                f.write(b"junk2")
            with open(os.path.join(root, "__MACOSX", "junk", "x.bin"), "wb") as f:
                f.write(b"junk3")

            # Outside symlink that must be skipped
            os.symlink(outside_file, os.path.join(root, "escape_link.txt"))

            # Real files (including 0-byte file and Unicode filename)
            with open(os.path.join(root, "empty.txt"), "wb") as f:
                pass
            with open(os.path.join(root, "romfs", "Pokémon™.bin"), "wb") as f:
                f.write(b"\x01\x02\x03\x04" * 2048)
            with open(os.path.join(root, "romfs", "sub_dir", "data.dat"), "wb") as f:
                f.write(b"hello turbo world!")

            plan = mtp.plan_turbo_folder(root)
            self.assertEqual(plan.root_name, "Pokemon_ ModPack")
            self.assertEqual(plan.total_files, 3)
            self.assertEqual(plan.total_dirs, 4)  # root, empty_folder, romfs, romfs/sub_dir
            self.assertEqual(plan.total_payload_bytes, 8192 + len(b"hello turbo world!"))

            for chunk_sz in (4096, 65536, 1024 * 1024):
                with self.subTest(chunk_sz=chunk_sz):
                    chunks = list(mtp.iter_turbo_folder_stream(plan, chunk_size=chunk_sz))
                    raw = b"".join(chunks)
                    self.assertEqual(len(raw), plan.total_stream_bytes)

                    hdr, dirs, files = parse_ovpk1_stream(raw)
                    self.assertEqual(hdr["total_files"], 3)
                    self.assertEqual(hdr["total_dirs"], 4)
                    self.assertEqual(hdr["total_payload_bytes"], plan.total_payload_bytes)
                    self.assertIn("Pokemon_ ModPack/empty_folder", dirs)
                    self.assertEqual(files["Pokemon_ ModPack/empty.txt"], b"")
                    self.assertEqual(files["Pokemon_ ModPack/romfs/Pokemon.bin"], b"\x01\x02\x03\x04" * 2048)
                    self.assertEqual(files["Pokemon_ ModPack/romfs/sub_dir/data.dat"], b"hello turbo world!")
                    self.assertNotIn("Pokemon_ ModPack/.DS_Store", files)
                    self.assertNotIn("Pokemon_ ModPack/._appledouble", files)
                    self.assertNotIn("Pokemon_ ModPack/escape_link.txt", files)

    def test_send_folder_turbo_calls_send_stream_with_exact_size(self):
        with tempfile.TemporaryDirectory() as tmp:
            for i in range(10):
                with open(os.path.join(tmp, f"f_{i:02d}.bin"), "wb") as f:
                    f.write(bytes([i]) * (100 + i))

            client = mtp.MtpClient()
            captured = {}

            def fake_send_stream(storage_id, parent_handle, filename, stream, total_size, **kwargs):
                data = stream.read()
                captured["filename"] = filename
                captured["total_size"] = total_size
                captured["data"] = data
                return 0x1234

            client.send_stream = fake_send_stream
            res = client.send_folder_turbo(0x00020001, 0xFFFFFFFF, tmp, stream_chunk_size=4096)
            self.assertEqual(res["mode"], "turbo")
            self.assertEqual(res["total_files"], 10)
            self.assertEqual(captured["filename"], ".ov_turbo_upload.ovpack")
            self.assertEqual(captured["total_size"], len(captured["data"]))
            hdr, _, files = parse_ovpk1_stream(captured["data"])
            self.assertEqual(hdr["total_files"], 10)
            self.assertEqual(len(files), 10)


class _FakeUploadClient:
    def __init__(self, *, is_ov=True, fail_turbo=None):
        self._is_ov = is_ov
        self._fail_turbo = fail_turbo
        self.turbo_calls = 0
        self.file_calls = []
        self.folders_created = []
        self.deleted_handles = []
        self._next_handle = 100

    def is_ouncevault_device(self):
        return self._is_ov

    def list_dir(self, storage_id, parent_handle):
        return []

    def create_folder(self, storage_id, parent_handle, name):
        self._next_handle += 1
        self.folders_created.append((parent_handle, name))
        return self._next_handle

    def delete_object(self, handle):
        self.deleted_handles.append(handle)

    def send_folder_turbo(self, storage_id, parent_handle, local_dir, *, plan=None, progress_cb=None, cancel_event=None, **kwargs):
        self.turbo_calls += 1
        if self._fail_turbo is not None:
            raise self._fail_turbo
        if progress_cb and plan:
            progress_cb(plan.total_stream_bytes, plan.total_stream_bytes, 42.0, 0.0)
        return {"mode": "turbo", "total_files": plan.total_files if plan else 0}

    def send_file(self, storage_id, parent_handle, local_path, remote_name=None, progress_cb=None, cancel_event=None):
        self.file_calls.append(remote_name or os.path.basename(local_path))
        self._next_handle += 1
        return self._next_handle


class TestAppServerTurboAutoAndFallback(unittest.TestCase):
    def _make_state(self, client, device_kind="switch2"):
        st = app_server.AppController.__new__(app_server.AppController)
        st.state_lock = app_server.threading.RLock()
        st.cancel_event = app_server.threading.Event()
        st.client = client
        st._direct_storage_ids = {}
        st._device_kind = device_kind
        st.transfer_file = ""
        st.transfer_phase = ""
        st.transfer_done = 0
        st.transfer_total = 0
        st.transfer_mbps = 0.0
        st.transfer_eta = 0.0
        st.last_notice = ""
        st._active_resume_meta = None
        return st

    def _make_folder_with_n_files(self, base, n):
        folder = os.path.join(base, "my_mod")
        os.makedirs(folder)
        for i in range(n):
            with open(os.path.join(folder, f"file_{i:02d}.bin"), "wb") as f:
                f.write(b"abc" * (i + 1))
        return folder

    def test_below_threshold_uses_normal_upload(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = self._make_folder_with_n_files(tmp, mtp.TURBO_FOLDER_MIN_FILES - 1)
            client = _FakeUploadClient(is_ov=True)
            st = self._make_state(client, device_kind="switch2")
            st._upload_item_recursive(0x00020001, 0xFFFFFFFF, folder)
            self.assertEqual(client.turbo_calls, 0)
            self.assertEqual(len(client.file_calls), mtp.TURBO_FOLDER_MIN_FILES - 1)

    def test_at_threshold_uses_turbo_upload(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = self._make_folder_with_n_files(tmp, mtp.TURBO_FOLDER_MIN_FILES)
            client = _FakeUploadClient(is_ov=True)
            st = self._make_state(client, device_kind="switch2")
            res = st._upload_item_recursive(0x00020001, 0xFFFFFFFF, folder)
            self.assertEqual(client.turbo_calls, 1)
            self.assertEqual(len(client.file_calls), 0)
            self.assertEqual(res["mode"], "turbo")
            self.assertIn("Turbo Folder: 8 files", st.transfer_file)

    def test_switch1_uses_turbo_upload(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = self._make_folder_with_n_files(tmp, 12)
            client = _FakeUploadClient(is_ov=True)
            st = self._make_state(client, device_kind="switch1")
            res = st._upload_item_recursive(0x00020001, 0xFFFFFFFF, folder)
            self.assertEqual(client.turbo_calls, 1)
            self.assertEqual(res["mode"], "turbo")

    def test_non_ouncevault_skips_turbo(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = self._make_folder_with_n_files(tmp, 12)
            client = _FakeUploadClient(is_ov=False)
            st = self._make_state(client, device_kind="")
            st._upload_item_recursive(0x00020001, 0xFFFFFFFF, folder)
            self.assertEqual(client.turbo_calls, 0)
            self.assertEqual(len(client.file_calls), 12)

    def test_fallback_to_normal_when_switch_rejects_turbo(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = self._make_folder_with_n_files(tmp, 10)
            client = _FakeUploadClient(is_ov=True, fail_turbo=mtp.MtpProtocolError("AccessDenied"))
            st = self._make_state(client, device_kind="switch2")
            st._upload_item_recursive(0x00020001, 0xFFFFFFFF, folder)
            self.assertEqual(client.turbo_calls, 1)
            self.assertEqual(len(client.file_calls), 10)
            self.assertIn("переключаюсь на обычную загрузку", st.last_notice)

    def test_cancel_during_turbo_does_not_fallback(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = self._make_folder_with_n_files(tmp, 10)
            client = _FakeUploadClient(is_ov=True, fail_turbo=mtp.MtpCancelled("cancelled"))
            st = self._make_state(client, device_kind="switch2")
            with self.assertRaises(mtp.MtpCancelled):
                st._upload_item_recursive(0x00020001, 0xFFFFFFFF, folder)
            self.assertEqual(client.turbo_calls, 1)
            self.assertEqual(len(client.file_calls), 0)


if __name__ == "__main__":
    unittest.main()
