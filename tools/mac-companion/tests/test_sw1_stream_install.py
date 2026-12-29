#!/usr/bin/env python3
"""Tests for Switch 1 (.nsp/.nsz/.xci/.xcz) streaming preload & Direct Install routing."""

import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from mtp_engine import (
    NUP_TRAILER_FILENAME,
    NUP_TRAILER_MAGIC,
    NUP_TRAILER_MAX_SLICES,
    StorageInfo,
    inspect_sw1_preload,
    is_direct_install_name,
    is_sw1_stream_name,
)
from app_server import (
    AppController,
    _find_direct_storage,
    is_stream_storage_desc,
)


def _build_pfs0(files):
    """files: list of (name: str, data: bytes) -> bytes"""
    str_table = bytearray()
    name_offs = []
    for name, _ in files:
        name_offs.append(len(str_table))
        str_table += name.encode("utf-8") + b"\x00"
    while len(str_table) % 16 != 0:
        str_table += b"\x00"

    entries = bytearray()
    cur_off = 0
    for (_, data), noff in zip(files, name_offs):
        entries += struct.pack("<QQII", cur_off, len(data), noff, 0)
        cur_off += len(data)

    hdr = b"PFS0" + struct.pack("<III", len(files), len(str_table), 0) + entries + str_table
    body = b"".join(data for _, data in files)
    return bytes(hdr + body), len(hdr)


def _build_hfs0(files):
    """files: list of (name: str, data: bytes) -> (bytes, hdr_len)"""
    str_table = bytearray()
    name_offs = []
    for name, _ in files:
        name_offs.append(len(str_table))
        str_table += name.encode("utf-8") + b"\x00"
    while len(str_table) % 16 != 0:
        str_table += b"\x00"

    entries = bytearray()
    cur_off = 0
    for (_, data), noff in zip(files, name_offs):
        entries += struct.pack("<QQIIQ", cur_off, len(data), noff, 0, 0) + b"\x00" * 32
        cur_off += len(data)

    hdr = b"HFS0" + struct.pack("<III", len(files), len(str_table), 0) + entries + str_table
    body = b"".join(data for _, data in files)
    return bytes(hdr + body), len(hdr)


def _unpack_ovnuptr1(payload):
    assert payload[:8] == NUP_TRAILER_MAGIC
    file_size, count, _ = struct.unpack_from("<QII", payload, 8)
    pos = 24
    slices = []
    for _ in range(count):
        off, length = struct.unpack_from("<QQ", payload, pos)
        pos += 16
        slices.append((off, payload[pos:pos + length]))
        pos += length
    assert pos == len(payload)
    return file_size, slices


def _covers(slices, off, expected):
    for s_off, s_data in slices:
        if s_off <= off and off + len(expected) <= s_off + len(s_data):
            rel = off - s_off
            return s_data[rel:rel + len(expected)] == expected
    return False


class TestSw1Preload(unittest.TestCase):
    def test_extension_helpers(self):
        for ext in (".nup", ".nsp", ".nsz", ".xci", ".xcz", ".NSP", ".XCI"):
            self.assertTrue(is_direct_install_name("game" + ext))
        self.assertFalse(is_direct_install_name("readme.txt"))
        self.assertFalse(is_sw1_stream_name("game.nup"))
        for ext in (".nsp", ".nsz", ".xci", ".xcz"):
            self.assertTrue(is_sw1_stream_name("game" + ext))

    def test_nsp_preload_covers_headers_tik_cnmt_control_and_skips_program_body(self):
        prog_data = b"\xAA" * 0xC00 + b"\xBB" * (128 * 1024)
        ctrl_data = b"\xCC" * 8192
        cnmt_data = b"\xDD" * 4096
        tik_data = b"\xEE" * 704
        raw, hdr_len = _build_pfs0([
            ("01000000000000000000000000000001.nca", prog_data),
            ("01000000000000000000000000000002.nca", ctrl_data),
            ("01000000000000000000000000000003.cnmt.nca", cnmt_data),
            ("01000000000000000000000000000000.tik", tik_data),
        ])
        with tempfile.NamedTemporaryFile(suffix=".nsp", delete=False) as tf:
            tf.write(raw)
            path = tf.name
        try:
            # Set small_nca_max=32 KiB so Program NCA (131 KiB) is treated as large
            info = inspect_sw1_preload(path, small_nca_max=32 * 1024)
            self.assertIsNotNone(info)
            fsize, slices = _unpack_ovnuptr1(info["payload"])
            self.assertEqual(fsize, len(raw))
            self.assertTrue(_covers(slices, 0, raw[:hdr_len]))
            self.assertTrue(_covers(slices, hdr_len, prog_data[:0xC00]))
            self.assertFalse(_covers(slices, hdr_len + 0x1000, b"\xBB" * 0x1000))
            ctrl_off = hdr_len + len(prog_data)
            cnmt_off = ctrl_off + len(ctrl_data)
            tik_off = cnmt_off + len(cnmt_data)
            self.assertTrue(_covers(slices, ctrl_off, ctrl_data))
            self.assertTrue(_covers(slices, cnmt_off, cnmt_data))
            self.assertTrue(_covers(slices, tik_off, tik_data))
        finally:
            os.unlink(path)

    def test_nsz_preload_covers_nczsectn_and_nczblock(self):
        # Build synthetic .ncz: 0x4000 plain header + NCZSECTN (1 section) + NCZBLOCK (4 blocks) + compressed body
        ncz_plain = b"\x11" * 0x4000
        ncz_sectn = b"NCZSECTN" + struct.pack("<Q", 1) + (b"\x22" * 0x40)
        ncz_block = b"NCZBLOCK" + bytes([2, 1, 0, 20]) + struct.pack("<IQ", 4, 4 * 1024 * 1024) + struct.pack("<IIII", 10, 20, 30, 40)
        ncz_body = b"\x99" * (64 * 1024)
        ncz_all = ncz_plain + ncz_sectn + ncz_block + ncz_body
        cnmt_data = b"\x77" * 2048
        raw, hdr_len = _build_pfs0([
            ("aabbccddeeff00112233445566778899.ncz", ncz_all),
            ("00112233445566778899aabbccddeeff.cnmt.nca", cnmt_data),
        ])
        with tempfile.NamedTemporaryFile(suffix=".nsz", delete=False) as tf:
            tf.write(raw)
            path = tf.name
        try:
            info = inspect_sw1_preload(path, small_nca_max=16 * 1024)
            self.assertIsNotNone(info)
            _, slices = _unpack_ovnuptr1(info["payload"])
            self.assertTrue(_covers(slices, hdr_len, ncz_plain + ncz_sectn + ncz_block))
            self.assertFalse(_covers(slices, hdr_len + len(ncz_plain + ncz_sectn + ncz_block) + 4096, b"\x99" * 4096))
            self.assertTrue(_covers(slices, hdr_len + len(ncz_all), cnmt_data))
        finally:
            os.unlink(path)

    def test_xci_and_keyarea_xcz_preload(self):
        prog_data = b"\x33" * 0xC00 + b"\x44" * (64 * 1024)
        cnmt_data = b"\x55" * 3072
        sec_hfs, sec_hdr_len = _build_hfs0([
            ("11111111111111111111111111111111.nca", prog_data),
            ("22222222222222222222222222222222.cnmt.nca", cnmt_data),
        ])
        root_hfs, root_hdr_len = _build_hfs0([
            ("update", b"\x00" * 512),
            ("secure", sec_hfs),
        ])

        for suffix, key_prefix in ((".xci", b""), (".xcz", b"\xFF" * 0x1000)):
            head = bytearray(0x200)
            head[0x100:0x104] = b"HEAD"
            root_off = 0x200
            struct.pack_into("<Q", head, 0x130, root_off)
            raw = key_prefix + bytes(head) + root_hfs
            with tempfile.NamedTemporaryFile(suffix=suffix, delete=False) as tf:
                tf.write(raw)
                path = tf.name
            try:
                info = inspect_sw1_preload(path, small_nca_max=16 * 1024)
                self.assertIsNotNone(info)
                _, slices = _unpack_ovnuptr1(info["payload"])
                base = len(key_prefix)
                sec_abs = base + root_off + root_hdr_len + 512
                cnmt_abs = sec_abs + sec_hdr_len + len(prog_data)
                self.assertTrue(_covers(slices, base, bytes(head)))
                self.assertTrue(_covers(slices, base + root_off, root_hfs[:root_hdr_len]))
                self.assertTrue(_covers(slices, sec_abs, sec_hfs[:sec_hdr_len]))
                self.assertTrue(_covers(slices, cnmt_abs, cnmt_data))
            finally:
                os.unlink(path)

    def test_64mb_cap_prioritizes_cnmt_and_tik(self):
        # 5 small NCAs of 10 KiB each + 1 CNMT of 2 KiB + 1 tik of 704 B, with max_bytes=20 KiB
        files = [(f"{i:032x}.nca", bytes([i + 1]) * (10 * 1024)) for i in range(5)]
        cnmt_data = b"\xFE" * 2048
        tik_data = b"\xED" * 704
        files.append(("ffffffffffffffffffffffffffffffff.cnmt.nca", cnmt_data))
        files.append(("01000000000000000000000000000000.tik", tik_data))
        raw, hdr_len = _build_pfs0(files)
        with tempfile.NamedTemporaryFile(suffix=".nsp", delete=False) as tf:
            tf.write(raw)
            path = tf.name
        try:
            info = inspect_sw1_preload(path, max_bytes=24 * 1024, small_nca_max=20 * 1024)
            self.assertIsNotNone(info)
            self.assertLessEqual(info["total_slice_bytes"], 24 * 1024)
            _, slices = _unpack_ovnuptr1(info["payload"])
            cnmt_off = hdr_len + 5 * 10 * 1024
            tik_off = cnmt_off + len(cnmt_data)
            self.assertTrue(_covers(slices, cnmt_off, cnmt_data))
            self.assertTrue(_covers(slices, tik_off, tik_data))
        finally:
            os.unlink(path)

    def test_storage_recognition_new_and_legacy_names(self):
        st_nand_new = StorageInfo(0xFFFFFFFC, "3: Direct Game Install (NAND)", "stream:", 64 << 30, 32 << 30)
        st_sd_new = StorageInfo(0xFFFFFFFB, "4: Direct Game Install (SD Card)", "streamsd:", 512 << 30, 200 << 30)
        st_nand_old = StorageInfo(0xFFFFFFFC, "3: Direct NUP Install (NAND)", "stream:", 64 << 30, 32 << 30)
        self.assertTrue(st_nand_new.is_direct_nup_stream)
        self.assertTrue(st_sd_new.is_direct_nup_stream)
        self.assertTrue(st_nand_old.is_direct_nup_stream)
        self.assertTrue(is_stream_storage_desc(st_nand_new.description))
        self.assertTrue(is_stream_storage_desc(st_sd_new.description))
        self.assertEqual(_find_direct_storage([st_nand_new, st_sd_new], "nand").storage_id, 0xFFFFFFFC)
        self.assertEqual(_find_direct_storage([st_nand_new, st_sd_new], "sd").storage_id, 0xFFFFFFFB)

    def test_enqueue_direct_install_accepts_sw1_formats(self):
        class _FakeClient:
            connected = True
            def get_storages(self):
                return [
                    StorageInfo(0xFFFFFFFC, "3: Direct Game Install (NAND)", "stream:", 64 << 30, 32 << 30),
                    StorageInfo(0xFFFFFFFB, "4: Direct Game Install (SD Card)", "streamsd:", 512 << 30, 200 << 30),
                ]
        st = AppController(client=_FakeClient())
        tmp_files = []
        try:
            for ext in (".nup", ".nsp", ".nsz", ".xci", ".xcz"):
                tf = tempfile.NamedTemporaryFile(suffix=ext, delete=False)
                tf.write(b"test")
                tf.close()
                tmp_files.append(tf.name)
            res = st.enqueue_direct_nup_install(tmp_files, target="sd")
            self.assertTrue(res["ok"])
            self.assertEqual(res["queued"], 5)
            self.assertEqual(res["storage_id"], 0xFFFFFFFB)
        finally:
            for p in tmp_files:
                os.unlink(p)


if __name__ == "__main__":
    unittest.main()
