#!/usr/bin/env python3
"""
Tests for universal trailer/footer-TOC .nup support in Direct NUP streaming:
  - Normal header-TOC .nup (toc_off == 0x80) is unaffected (no .ov_nup_trailer.bin sent)
  - Trailer-TOC .nup (toc_off > 64 MiB, like Indiana Jones) is detected in <1 ms,
    its TOC and any tail control records are packed into OVNUPTR1 and pre-seeded
    as .ov_nup_trailer.bin BEFORE streaming the .nup
  - Resuming a paused trailer-TOC .nup (offset > 0) does NOT re-upload .ov_nup_trailer.bin
  - Talking to an older OunceVault_v2b.nro (which rejects .ov_nup_trailer.bin) fails
    immediately with a clear Russian update message instead of uploading 61 GB
"""

import hashlib
import os
import shutil
import struct
import sys
import tempfile
import unittest

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
APP_DIR = os.path.dirname(TESTS_DIR)
for p in (APP_DIR, TESTS_DIR):
    if p not in sys.path:
        sys.path.insert(0, p)

import mtp_engine as mtp
from test_chunked_direct_nup_stream import FirmwareStreamMock


def build_synthetic_nup(path: str, total_size: int, trailer_toc: bool, with_tail_ctrl: bool = True) -> dict:
    """Create a synthetic .nup file (sparse middle if large) with valid NUP\x01 header & TOC\x01."""
    toc_size = 0x30 + 0x40 * 1 + 128
    ctrl_size = 256 if with_tail_ctrl else 0

    if trailer_toc:
        toc_off = total_size - toc_size
        ctrl_off = toc_off - ctrl_size if with_tail_ctrl else 0
    else:
        toc_off = 0x80
        ctrl_off = 0x80 + toc_size if with_tail_ctrl else 0

    toc = bytearray(toc_size)
    toc[0:4] = b"TOC\x01"
    struct.pack_into("<I", toc, 4, 1)  # ntitles = 1
    if with_tail_ctrl:
        struct.pack_into("<Q", toc, 0x30 + 32, ctrl_off)
        struct.pack_into("<I", toc, 0x30 + 40, ctrl_size)
    toc_sha = hashlib.sha256(bytes(toc)).digest()

    head = bytearray(0x80)
    head[0:4] = b"NUP\x01"
    struct.pack_into("<QQ", head, 0x08, toc_off, toc_size)
    head[0x18:0x38] = toc_sha
    struct.pack_into("<I", head, 0x48, 1)

    ctrl = bytes((i * 37 + 11) & 0xFF for i in range(ctrl_size))

    with open(path, "wb") as f:
        f.truncate(total_size)
        f.seek(0)
        f.write(head)
        if with_tail_ctrl:
            f.seek(ctrl_off)
            f.write(ctrl)
        f.seek(toc_off)
        f.write(toc)

    return {
        "total_size": total_size,
        "toc_off": toc_off,
        "toc_size": toc_size,
        "toc_bytes": bytes(toc),
        "ctrl_off": ctrl_off,
        "ctrl_size": ctrl_size,
        "ctrl_bytes": ctrl,
    }


class TrailerAwareFirmwareMock(FirmwareStreamMock):
    """Extends FirmwareStreamMock with .ov_nup_trailer.bin support (or old-NRO rejection)."""

    def __init__(self, support_trailer: bool = True):
        super().__init__(propagate_declared_size=True)
        self.support_trailer = support_trailer
        self.received_trailers = []
        self.upload_order = []
        self.fail_after_partial_ops = None
        self._partial_ops_done = 0

    def _finish_data_out(self):
        code = self._cur_cmd
        if code in (mtp.OP_MTP_SEND_OBJECT_PROP_LIST, mtp.OP_SEND_OBJECT_INFO):
            sid = self._cur_params[0] if self._cur_params else 0
            probe_marker = mtp.STREAM_PROBE_FILENAME.encode("utf-16le")
            if self._is_stream(sid) and probe_marker in bytes(self._data_out_buf):
                self._phase = "cmd"
                self._enqueue_response(0x200B, self._cur_trans_id)  # Older NRO without .ov_stream_probe.bin
                return
            marker = mtp.NUP_TRAILER_FILENAME.encode("utf-16le")
            if self._is_stream(sid) and marker in bytes(self._data_out_buf):
                self.upload_order.append(mtp.NUP_TRAILER_FILENAME)
                if not self.support_trailer:
                    self._phase = "cmd"
                    self._enqueue_response(0x200B, self._cur_trans_id)  # InvalidObjectFormatCode
                    return
                super()._finish_data_out()
                return
            elif self._is_stream(sid):
                self.upload_order.append("nup")
        elif code == mtp.OP_SEND_OBJECT:
            h = self._pending_send_handle
            obj = self.objects.get(h) if h is not None else None
            if obj is not None and obj["name"] == mtp.NUP_TRAILER_FILENAME:
                payload = bytes(self._data_out_buf)
                obj["data"] = bytearray(payload)
                obj["size"] = len(payload)
                self.received_trailers.append((obj["storage_id"], payload))
                self._phase = "cmd"
                self._enqueue_response(mtp.RESP_OK, self._cur_trans_id)
                return
        elif code == mtp.OP_SEND_PARTIAL_OBJECT:
            if self.fail_after_partial_ops is not None and self._partial_ops_done >= self.fail_after_partial_ops:
                self._phase = "cmd"
                raise mtp.MtpError("Simulated USB cable disconnect")
            self._partial_ops_done += 1
        return super()._finish_data_out()


class TestTrailerTocNup(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ov_trailer_test_")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _client(self, tr):
        cli = mtp.MtpClient(transport=tr, chunk_size=64 * 1024)
        cli.connect()
        return cli

    def test_inspect_header_toc_returns_none(self):
        p = os.path.join(self.tmp, "normal.nup")
        build_synthetic_nup(p, total_size=256 * 1024, trailer_toc=False)
        self.assertIsNone(mtp.inspect_nup_trailer(p))

    def test_inspect_trailer_toc_packs_toc_and_control(self):
        p = os.path.join(self.tmp, "indiana.nup")
        meta = build_synthetic_nup(p, total_size=65 * 1024 * 1024, trailer_toc=True, with_tail_ctrl=True)
        info = mtp.inspect_nup_trailer(p)
        self.assertIsNotNone(info)
        self.assertEqual(info["file_size"], meta["total_size"])
        self.assertEqual(info["toc_off"], meta["toc_off"])
        self.assertEqual(info["toc_size"], meta["toc_size"])
        self.assertEqual(info["slices"], 2)

        wire = info["payload"]
        self.assertEqual(wire[:8], b"OVNUPTR1")
        nup_size, count, flags = struct.unpack_from("<QII", wire, 8)
        self.assertEqual(nup_size, meta["total_size"])
        self.assertEqual(count, 2)
        self.assertEqual(flags, 0)

        pos = 24
        off0, len0 = struct.unpack_from("<QQ", wire, pos)
        pos += 16
        data0 = wire[pos : pos + len0]
        pos += len0
        off1, len1 = struct.unpack_from("<QQ", wire, pos)
        pos += 16
        data1 = wire[pos : pos + len1]
        pos += len1
        self.assertEqual(pos, len(wire))
        self.assertEqual((off0, data0), (meta["toc_off"], meta["toc_bytes"]))
        self.assertEqual((off1, data1), (meta["ctrl_off"], meta["ctrl_bytes"]))

    def test_direct_stream_65mib_trailer_preseeds_and_streams(self):
        p = os.path.join(self.tmp, "IndianaJones.nup")
        build_synthetic_nup(p, total_size=65 * 1024 * 1024, trailer_toc=True, with_tail_ctrl=True)
        tr = TrailerAwareFirmwareMock(support_trailer=True)
        cli = self._client(tr)

        res = cli.send_direct_nup_resumable(
            tr.STORAGE_DIRECT_SD,
            p,
            chunk_size=16 * 1024 * 1024,
        )
        self.assertTrue(res["trailer_preseeded"])
        self.assertTrue(res["verified"])
        self.assertEqual(len(tr.received_trailers), 1)
        self.assertEqual(tr.received_trailers[0][0], tr.STORAGE_DIRECT_SD)
        self.assertEqual(tr.upload_order, [mtp.NUP_TRAILER_FILENAME, "nup"])

    def test_resume_after_disconnect_does_not_reupload_trailer(self):
        p = os.path.join(self.tmp, "IndianaJonesResume.nup")
        build_synthetic_nup(p, total_size=65 * 1024 * 1024, trailer_toc=True, with_tail_ctrl=False)
        tr = TrailerAwareFirmwareMock(support_trailer=True)
        cli = self._client(tr)

        # Drop cable after 1 chunk (16 MiB)
        tr.fail_after_partial_ops = 1
        with self.assertRaises(mtp.MtpError):
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, p, chunk_size=16 * 1024 * 1024)
        self.assertEqual(len(tr.received_trailers), 1)

        # Reconnect and resume: trailer should NOT be uploaded a second time
        tr.fail_after_partial_ops = None
        res = cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, p, chunk_size=16 * 1024 * 1024)
        self.assertEqual(res["resumed_from"], 16 * 1024 * 1024)
        self.assertFalse(res["trailer_preseeded"])
        self.assertTrue(res["verified"])
        self.assertEqual(len(tr.received_trailers), 1)

    def test_old_nro_fails_immediately_with_update_message(self):
        p = os.path.join(self.tmp, "IndianaJonesOldNro.nup")
        build_synthetic_nup(p, total_size=65 * 1024 * 1024, trailer_toc=True, with_tail_ctrl=False)
        tr = TrailerAwareFirmwareMock(support_trailer=False)
        cli = self._client(tr)

        with self.assertRaises(mtp.MtpError) as ctx:
            cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, p, chunk_size=16 * 1024 * 1024)

        msg = str(ctx.exception)
        self.assertIn("OunceVault_v2b.nro", msg)
        self.assertIn("оглавление в конце", msg)
        self.assertEqual(tr.upload_order, [mtp.NUP_TRAILER_FILENAME])
        self.assertEqual(tr.partial_offsets, [])

    def test_normal_header_toc_nup_does_not_upload_trailer(self):
        p = os.path.join(self.tmp, "Cronos.nup")
        build_synthetic_nup(p, total_size=512 * 1024, trailer_toc=False, with_tail_ctrl=False)
        tr = TrailerAwareFirmwareMock(support_trailer=False)
        cli = self._client(tr)

        res = cli.send_direct_nup_resumable(tr.STORAGE_DIRECT_SD, p, chunk_size=128 * 1024)
        self.assertFalse(res["trailer_preseeded"])
        self.assertTrue(res["verified"])
        self.assertEqual(tr.received_trailers, [])
        self.assertEqual(tr.upload_order, ["nup"])


if __name__ == "__main__":
    unittest.main()
