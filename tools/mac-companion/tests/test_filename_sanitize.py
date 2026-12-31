#!/usr/bin/env python3
"""MTP remote filename sanitization; local source files must remain unchanged."""

import builtins
import contextlib
import hashlib
import io
import os
import sys
import tempfile
import unittest
from unittest import mock

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(TESTS_DIR))
sys.path.insert(0, TESTS_DIR)

import app_server
import mtp_engine as mtp
import ov_mtp_cli
from mtp_engine import sanitize_mtp_filename
from test_resumable_transfer import ResumableMockTransport


class TestSanitizeMtpFilename(unittest.TestCase):
    def assertSafe(self, value):
        self.assertTrue(value)
        self.assertLessEqual(len(value.encode("ascii")), 200)
        self.assertTrue(all(0x20 <= ord(c) <= 0x7E for c in value))
        self.assertFalse(set(value) & set(':*?"<>|/\\'))
        self.assertFalse(value.startswith(" "))
        self.assertFalse(value.endswith((" ", ".")))

    def test_nfc_and_macos_nfd(self):
        self.assertEqual(
            sanitize_mtp_filename("Pokémon Pokopia [0400F0E024D46000].nup"),
            "Pokemon Pokopia [0400F0E024D46000].nup",
        )
        nfc = "Pokémon™: Pokopia [0400F0E024D46000].nsz"
        nfd = "Poke\u0301mon™: Pokopia [0400F0E024D46000].nsz"
        expected = "Pokemon_ Pokopia [0400F0E024D46000].nsz"
        self.assertEqual(sanitize_mtp_filename(nfc), expected)
        self.assertEqual(sanitize_mtp_filename(nfd), expected)

    def test_symbols_invisible_characters_quotes_and_dashes(self):
        self.assertEqual(
            sanitize_mtp_filename("Poké\u200bmon®©\ufeff【】—Kirby’s™ – Deluxe.nsp"),
            "Pokemon-Kirby's - Deluxe.nsp",
        )
        self.assertEqual(sanitize_mtp_filename("‘Game’ — “Two”.xci"), "'Game' - Two.xci")
        self.assertEqual(sanitize_mtp_filename("Straße Ør Æon😀.nup"), "Strasse Or AEon.nup")

    def test_transliterates_other_remaining_letters(self):
        self.assertEqual(sanitize_mtp_filename("Pragmata тест.nsp"), "Pragmata test.nsp")
        self.assertEqual(sanitize_mtp_filename("日本語.nup"), "file.nup")
        self.assertEqual(sanitize_mtp_filename("Game：Sequel？.nsp"), "Game_Sequel_.nsp")

    def test_every_forbidden_character(self):
        for ch in ':*?"<>|/\\':
            with self.subTest(ch=ch):
                self.assertEqual(sanitize_mtp_filename(f"a{ch}b.nsp"), "a_b.nsp")
                self.assertEqual(sanitize_mtp_filename(f"a{ch}b", is_dir=True), "a_b")
        for code in list(range(0x20)) + [0x7F]:
            with self.subTest(code=code):
                self.assertEqual(sanitize_mtp_filename(f"a{chr(code)}b.nup"), "a_b.nup")
        self.assertEqual(sanitize_mtp_filename("Game::::    ??  v2.nsp"), "Game_ _ v2.nsp")

    def test_trailing_dots_spaces_and_fallbacks(self):
        self.assertEqual(sanitize_mtp_filename("   game.nsp. .  "), "game.nsp")
        self.assertEqual(sanitize_mtp_filename("  Saves. . ", is_dir=True), "Saves")
        for value in ("", "   ", ".", "..", "™®©😀", "\u200b", "???"):
            with self.subTest(value=value):
                self.assertEqual(sanitize_mtp_filename(value), "file")
                self.assertEqual(sanitize_mtp_filename(value, is_dir=True), "folder")
        self.assertEqual(sanitize_mtp_filename("™.nsp"), "file.nsp")
        self.assertEqual(sanitize_mtp_filename("😀.nup"), "file.nup")

    def test_hidden_protocol_files_and_clean_names_are_unchanged(self):
        for value in (mtp.NUP_TRAILER_FILENAME, mtp.STREAM_PROBE_FILENAME,
                      "Game [0100AAAA00000000][v65536].NSP", "archive.tar.gz", "boot2.flag"):
            with self.subTest(value=value):
                self.assertEqual(sanitize_mtp_filename(value), value)

    def test_long_names_preserve_extensions(self):
        for ext in (".nup", ".nsp", ".nsz", ".xci", ".xcz", ".NUP"):
            with self.subTest(ext=ext):
                value = sanitize_mtp_filename("Pokémon" * 40 + ext)
                self.assertEqual(len(value), 200)
                self.assertTrue(value.endswith(ext))
                self.assertSafe(value)
                self.assertEqual(sanitize_mtp_filename(value), value)
        boundary = sanitize_mtp_filename("a" * 194 + " . " + "b" * 40 + ".nsp")
        self.assertSafe(boundary)
        self.assertTrue(boundary.endswith(".nsp"))
        folder = sanitize_mtp_filename("é" * 250 + ".backup", is_dir=True)
        self.assertEqual(folder, "e" * 200)

    def test_logging_is_one_line_and_only_when_changed(self):
        out = io.StringIO()
        with contextlib.redirect_stderr(out):
            mtp.sanitized_mtp_name("clean.nsp")
            self.assertEqual(out.getvalue(), "")
            mtp.sanitized_mtp_name("Pokémon™: Pokopia\n.nup")
        lines = out.getvalue().splitlines()
        self.assertEqual(len(lines), 1)
        self.assertTrue(lines[0].startswith("MTP filename sanitized: 'Pokémon™: Pokopia"))
        self.assertIn("'Pokemon_ Pokopia_.nup'", lines[0])


class TestMtpFilenameIntegration(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="ov-sanitize-")
        self.root = self.tmp.name
        self.env = mock.patch.dict(os.environ, {"OUNCEVAULT_STATE_DIR": os.path.join(self.root, "state")})
        self.env.start()
        self.tr = ResumableMockTransport()
        self.client = mtp.MtpClient(transport=self.tr, chunk_size=64 * 1024)
        self.client.connect()
        self.ctrl = app_server.AppController(client=self.client)
        self.ctrl.direct_bundle_pace_sec = 0
        self.log = io.StringIO()
        self.redirect = contextlib.redirect_stderr(self.log)
        self.redirect.__enter__()
        self.wire = []
        original = self.client._transact_data_out

        def capture(opcode, params, payload, *args, **kwargs):
            if opcode == mtp.OP_SEND_OBJECT_INFO:
                name, _ = mtp.decode_ptp_string(payload, 52)
                self.wire.append((opcode, name))
            elif opcode == mtp.OP_MTP_SEND_OBJECT_PROP_LIST:
                name, _ = mtp.decode_ptp_string(payload, 12)
                self.wire.append((opcode, name))
            elif opcode == mtp.OP_MTP_SET_OBJECT_PROP_VALUE:
                name, _ = mtp.decode_ptp_string(payload, 0)
                self.wire.append((opcode, name))
            return original(opcode, params, payload, *args, **kwargs)

        self.client._transact_data_out = capture
        self.sources = {}

    def tearDown(self):
        try:
            self.ctrl.stop()
            self.client.close()
        finally:
            self.redirect.__exit__(None, None, None)
            self.env.stop()
            self.tmp.cleanup()

    def make(self, rel, data=b"original game data" * 20):
        path = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        self.sources[path] = data
        return path

    def assertSourcesUnchanged(self):
        for path, data in self.sources.items():
            self.assertTrue(os.path.isfile(path), path)
            with open(path, "rb") as f:
                self.assertEqual(f.read(), data)

    def assertWireSafe(self):
        self.assertTrue(self.wire)
        for _, name in self.wire:
            self.assertEqual(name, name.encode("ascii").decode("ascii"))
            self.assertFalse(set(name) & set(':*?"<>|/\\'), name)

    def test_low_level_object_info_and_file_uploads(self):
        name = "Poke\u0301mon™: Pokopia [0400F0E024D46000].nsz"
        expected = "Pokemon_ Pokopia [0400F0E024D46000].nsz"
        path = self.make(name)
        opened = []
        original_open = builtins.open

        def track_open(file, *args, **kwargs):
            opened.append(os.fspath(file))
            return original_open(file, *args, **kwargs)

        for storage in (self.tr.STORAGE_SD, self.tr.STORAGE_NAND):
            for use_prop_list in (False, True):
                with mock.patch("builtins.open", side_effect=track_open):
                    h = self.client.send_file(storage, mtp.ROOT_PARENT, path, use_prop_list=use_prop_list)
                self.assertEqual(self.tr.objects[h]["name"], expected)
                self.assertEqual(self.tr.objects[h]["data"], self.sources[path])

        self.assertIn(path, opened)
        self.assertIn((mtp.OP_SEND_OBJECT_INFO, expected), self.wire)
        self.assertIn((mtp.OP_MTP_SEND_OBJECT_PROP_LIST, expected), self.wire)

        h = self.client._send_object_info_file(self.tr.STORAGE_SD, mtp.ROOT_PARENT, "Été?.txt", 0)
        self.assertEqual(self.tr.objects[h]["name"], "Ete_.txt")
        h2 = self.client._send_object_prop_list(self.tr.STORAGE_SD, mtp.ROOT_PARENT, "Été?.bin", 0)
        self.assertEqual(self.tr.objects[h2]["name"], "Ete_.bin")
        self.client.rename_object(h2, "Renommé: oui.bin")
        self.assertEqual(self.tr.objects[h2]["name"], "Renomme_ oui.bin")
        self.assertSourcesUnchanged()
        self.assertWireSafe()

    def test_folder_creation(self):
        h = self.client.create_folder(self.tr.STORAGE_SD, mtp.ROOT_PARENT, "Pokémon: Mods. . ")
        self.assertEqual(self.tr.objects[h]["name"], "Pokemon_ Mods")
        result = self.ctrl.mkdir_switch(self.tr.STORAGE_NAND, mtp.ROOT_PARENT, "😀")
        self.assertEqual(self.tr.objects[result["handle"]]["name"], "folder")
        self.assertWireSafe()

    def test_recursive_folder_uploads_reuse_sanitized_folder(self):
        nested = self.make("Pokémon™: Games/Édition Défi/Sauvegarde été.dat")
        folder = os.path.join(self.root, "Pokémon™: Games")
        for storage in (self.tr.STORAGE_SD, self.tr.STORAGE_NAND):
            res = self.ctrl._upload_item_recursive(storage, mtp.ROOT_PARENT, folder)
            self.assertEqual(res["name"], "Sauvegarde ete.dat")
            obj = self.tr.objects[res["handle"]]
            self.assertEqual(obj["data"], self.sources[nested])
            self.assertEqual(self.ctrl.transfer_file, "Sauvegarde été.dat")
            self.assertEqual(self.ctrl._active_resume_meta["local_path"], nested)
            self.assertEqual(self.ctrl._active_resume_meta["remote_name"], "Sauvegarde ete.dat")

            with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(ov_mtp_cli, "make_progress", return_value=None):
                ov_mtp_cli.push_recursive(self.client, storage, mtp.ROOT_PARENT, folder)
            found = [h for h, o in self.tr.objects.items()
                     if o["storage_id"] == storage and o["name"] == "Pokemon_ Games"]
            self.assertEqual(len(found), 1)
            children = self.client.list_dir(storage, found[0])
            self.assertEqual([e.name for e in children], ["Edition Defi"])
        self.assertSourcesUnchanged()
        self.assertWireSafe()

    def test_single_direct_install_on_both_targets_and_fallbacks(self):
        name = "Poke\u0301mon™: Pokopia [0400F0E024D46000].nup"
        expected = "Pokemon_ Pokopia [0400F0E024D46000].nup"
        path = self.make(name)
        for storage, target in ((self.tr.STORAGE_DIRECT_NAND, "nand"), (self.tr.STORAGE_DIRECT_SD, "sd")):
            before = set(self.tr.objects)
            with mock.patch.object(mtp, "_pack_probe_request", wraps=mtp._pack_probe_request) as probe:
                result = self.ctrl._upload_item_recursive(storage, mtp.ROOT_PARENT, path, direct_target=target)
            self.assertEqual(result["name"], expected)
            self.assertTrue(result["verified"])
            self.assertTrue(probe.called)
            self.assertEqual(self.ctrl._active_resume_meta["local_path"], path)
            self.assertEqual(self.ctrl.transfer_file, name)
            self.assertIn((mtp.OP_MTP_SEND_OBJECT_PROP_LIST, expected), self.wire)

            with mock.patch.object(self.client, "supports_op", return_value=False):
                fallback = self.client.send_direct_nup_resumable(storage, path)
            self.assertEqual(fallback["name"], expected)

        self.assertIn((mtp.OP_MTP_SEND_OBJECT_PROP_LIST, mtp.STREAM_PROBE_FILENAME), self.wire)
        packed = mtp._pack_probe_request(path, len(self.sources[path]), [])
        self.assertIn(expected.encode("ascii"), packed)
        self.assertNotIn(name.encode("utf-8"), packed)
        self.assertSourcesUnchanged()
        self.assertWireSafe()

    def test_direct_folder_bundle(self):
        base = self.make("Pokémon/Pokémon™ [0400F0E024D46000].nsp", b"base" * 100)
        update = self.make("Pokémon/Pokémon™ [0400F0E024D46800][v65536].nsz", b"update" * 100)
        dlc = self.make("Pokémon/DLC/Pokémon: Bonus [0400F0E024D47001].nsz", b"dlc" * 100)
        folder = os.path.join(self.root, "Pokémon")
        plan = app_server.plan_direct_install_bundle([folder])
        self.assertEqual([it.path for it in plan], [base, update, dlc])
        job = app_server.TransferJob(
            direction="upload", label="Pokémon", storage_id=self.tr.STORAGE_DIRECT_SD,
            parent_handle=mtp.ROOT_PARENT, local_path=folder, direct_target="sd", bundle_items=plan,
        )
        self.ctrl._run_direct_bundle(job)
        self.assertEqual(self.ctrl.direct_bundle["succeeded"], 3)
        sent = [name for _, name in self.wire if name not in (mtp.STREAM_PROBE_FILENAME, mtp.NUP_TRAILER_FILENAME)]
        self.assertEqual(sent, [
            "Pokemon [0400F0E024D46000].nsp",
            "Pokemon [0400F0E024D46800][v65536].nsz",
            "Pokemon_ Bonus [0400F0E024D47001].nsz",
        ])
        self.assertSourcesUnchanged()
        self.assertWireSafe()

    def test_resumable_upload_and_overwrite_use_sanitized_name(self):
        data = b"x" * (64 * 1024 * 4 + 17)
        path = self.make("Pokémon™: Pokopia.nsp", data)
        expected = "Pokemon_ Pokopia.nsp"
        storage = self.tr.STORAGE_SD
        self.tr.fail_after_send_partials = 2
        with self.assertRaises(mtp.MtpError):
            self.client.send_file_resumable(storage, mtp.ROOT_PARENT, path, chunk_size=64 * 1024)
        self.assertIn(expected + ".ovpart", [e.name for e in self.client.list_dir(storage, mtp.ROOT_PARENT)])
        self.tr.fail_after_send_partials = None
        res = self.client.send_file_resumable(storage, mtp.ROOT_PARENT, path, chunk_size=64 * 1024)
        self.assertEqual(res["resumed_from"], 64 * 1024 * 2)
        self.assertEqual(res["name"], expected)
        self.assertEqual(res["sha256"], hashlib.sha256(data).hexdigest())

        self.client.send_file_resumable(storage, mtp.ROOT_PARENT, path)
        matches = [o for o in self.tr.objects.values() if o["storage_id"] == storage and o["name"] == expected]
        self.assertEqual(len(matches), 1)
        self.assertEqual(matches[0]["data"], data)

        long_path = self.make("é" * 110 + ".nsp", b"long")
        long_name = "e" * 196 + ".nsp"
        # Use an explicit remote name for a longer remote filename.
        self.tr.add_object(storage, mtp.ROOT_PARENT, long_name + ".ovpart", data=b"lo")
        res = self.client.send_file_resumable(storage, mtp.ROOT_PARENT, long_path, remote_name="é" * 230 + ".nsp")
        self.assertEqual(res["name"], long_name)
        self.assertSourcesUnchanged()
        self.assertWireSafe()

    def test_paused_direct_install_keeps_local_path(self):
        path = self.make("Pokémon™: Pokopia.nup", b"n" * (64 * 1024 * 4))
        storage = self.tr.STORAGE_DIRECT_NAND
        self.tr.fail_after_send_partials = 2
        original = self.client.send_direct_nup_resumable

        def small_chunks(**kwargs):
            return original(**kwargs, chunk_size=64 * 1024)

        patcher = mock.patch.object(self.client, "send_direct_nup_resumable", side_effect=small_chunks)
        patcher.start()
        self.addCleanup(patcher.stop)
        with self.assertRaises(mtp.MtpError):
            self.ctrl._upload_item_recursive(storage, mtp.ROOT_PARENT, path, direct_target="nand")
        meta = dict(self.ctrl._active_resume_meta)
        self.assertEqual(meta["remote_name"], "Pokemon_ Pokopia.nup")

        # Also accept resume metadata saved by an older version with the original name.
        meta["remote_name"] = os.path.basename(path)
        self.ctrl.paused_transfer = meta
        paused = self.ctrl._probe_switch_paused_streams(self.client.get_storages())
        self.assertEqual(paused["local_path"], path)
        self.assertEqual(paused["remote_name"], "Pokemon_ Pokopia.nup")

        self.tr.fail_after_send_partials = None
        res = self.ctrl._upload_item_recursive(storage, mtp.ROOT_PARENT, path, direct_target="nand")
        self.assertEqual(res["resumed_from"], 64 * 1024 * 2)
        self.assertEqual(res["name"], "Pokemon_ Pokopia.nup")
        self.assertSourcesUnchanged()

    def test_browser_drop_stream_regular_and_direct(self):
        name = "Poke\u0301mon™: Pokopia.nsp"
        for direct in (False, True):
            sid, parent, prepared = self.ctrl.prepare_stream_upload(
                self.tr.STORAGE_SD, mtp.ROOT_PARENT, name, direct=direct, target="sd")
            self.assertEqual(prepared, "Pokemon_ Pokopia.nsp")
            payload = b"browser upload"
            reader = app_server.HttpBodyReader(io.BytesIO(payload), len(payload))
            # Directly calling stream_upload must sanitize as well.
            result = self.ctrl.stream_upload(sid, parent, name, reader, direct=direct)
            self.assertEqual(result["name"], "Pokemon_ Pokopia.nsp")
            self.assertEqual(self.tr.objects[result["handle"]]["name"], "Pokemon_ Pokopia.nsp")
            self.assertEqual(self.tr.objects[result["handle"]]["data"], payload)
        self.assertWireSafe()


if __name__ == "__main__":
    unittest.main()
