import io
import os
import struct
import tempfile
import unittest

import mtp_engine as me


def _pack_rsp(status: int, ranges, msg: str = "") -> bytes:
    msg_b = msg.encode("utf-8")
    buf = bytearray()
    buf += me.STREAM_PROBE_RSP_MAGIC
    buf += struct.pack("<IIII", me.STREAM_PROBE_VERSION, status, len(ranges), len(msg_b))
    buf += msg_b
    for off, length in ranges:
        buf += struct.pack("<QQ", off, length)
    return bytes(buf)


def _make_tiny_nsp(path: str) -> bytes:
    names = [b"a.tik\x00", b"prog.nca\x00"]
    str_tbl = b"".join(names)
    entries = [(0, 0x20, 0), (0x20, 0x1000, len(names[0]))]
    hdr = bytearray(b"PFS0" + struct.pack("<III", len(entries), len(str_tbl), 0))
    for off, sz, nat in entries:
        hdr += struct.pack("<QQII", off, sz, nat, 0)
    hdr += str_tbl
    data = bytes(hdr) + (b"\xAA" * 0x20) + (b"\xBB" * 0x1000)
    with open(path, "wb") as f:
        f.write(data)
    return data


class SwitchProbeAndTimeoutTests(unittest.TestCase):
    def test_multi_round_switch_probe_negotiation(self):
        with tempfile.TemporaryDirectory() as td:
            p = os.path.join(td, "demo.nsp")
            raw = _make_tiny_nsp(p)

            client = me.MtpClient(transport=None)
            sent_files = []
            deleted = []
            round_responses = [
                _pack_rsp(me.STREAM_PROBE_NEED_MORE, [(0x40, 0x20)]),
                _pack_rsp(me.STREAM_PROBE_DONE_PRELOAD, [(0, 0x40), (0x40, 0x20)]),
            ]
            rsp_idx = {"i": 0}
            next_handle = {"h": 100}

            def fake_send_stream(storage_id, parent_handle, filename, stream, total_size, cancel_event=None):
                data = stream.read()
                sent_files.append((filename, data))
                next_handle["h"] += 1
                return next_handle["h"]

            def fake_get_object_bytes(handle):
                out = round_responses[rsp_idx["i"]]
                rsp_idx["i"] += 1
                return out

            def fake_delete_object(handle):
                deleted.append(handle)

            client.send_stream = fake_send_stream
            client.get_object_bytes = fake_get_object_bytes
            client.delete_object = fake_delete_object

            info = client.preseed_nup_trailer(0x00030001, p)
            self.assertIsNotNone(info)
            self.assertEqual(info["negotiated_by"], "switch")
            self.assertEqual(info["slice_count"], 1)  # (0,0x40) + (0x40,0x20) merged!
            self.assertEqual(info["total_slice_bytes"], 0x60)
            self.assertEqual([fn for fn, _ in sent_files], [
                me.STREAM_PROBE_FILENAME,
                me.STREAM_PROBE_FILENAME,
                me.NUP_TRAILER_FILENAME,
            ])
            self.assertEqual(len(deleted), 2)
            # Verify OVNUPTR1 payload uploaded
            trailer_blob = sent_files[-1][1]
            self.assertTrue(trailer_blob.startswith(me.NUP_TRAILER_MAGIC))
            self.assertIn(raw[:0x60], trailer_blob)

    def test_switch_probe_error_blocks_without_fallback(self):
        with tempfile.TemporaryDirectory() as td:
            p = os.path.join(td, "broken.nsp")
            with open(p, "wb") as f:
                f.write(b"NOT_A_PFS0_FILE_AT_ALL")

            client = me.MtpClient(transport=None)
            client.send_stream = lambda *a, **kw: 42
            client.get_object_bytes = lambda h: _pack_rsp(
                me.STREAM_PROBE_ERROR, [], "Corrupted NSP: invalid magic (expected PFS0)"
            )
            client.delete_object = lambda h: None

            with self.assertRaises(me.MtpError) as ctx:
                client.preseed_nup_trailer(0x00030001, p)
            self.assertIn("Corrupted NSP", str(ctx.exception))

    def test_switch_probe_fallback_to_local_on_old_switch(self):
        with tempfile.TemporaryDirectory() as td:
            p = os.path.join(td, "legacy.nsp")
            _make_tiny_nsp(p)

            client = me.MtpClient(transport=None)
            uploaded = []

            def fake_send_stream(storage_id, parent_handle, filename, stream, total_size, cancel_event=None):
                if filename == me.STREAM_PROBE_FILENAME:
                    raise me.MtpError("Older OunceVault rejects .ov_stream_probe.bin")
                uploaded.append((filename, stream.read()))
                return 77

            client.send_stream = fake_send_stream
            info = client.preseed_nup_trailer(0x00030001, p)
            self.assertIsNotNone(info)
            self.assertNotIn("negotiated_by", info)
            self.assertEqual(len(uploaded), 1)
            self.assertEqual(uploaded[0][0], me.NUP_TRAILER_FILENAME)

    def test_final_chunk_uses_extended_response_timeout(self):
        with tempfile.TemporaryDirectory() as td:
            p = os.path.join(td, "big.nup")
            with open(p, "wb") as f:
                f.write(b"0" * 2500)

            client = me.MtpClient(transport=None)
            client.supports_op = lambda op: op == me.OP_SEND_PARTIAL_OBJECT
            client.supports_sha256 = lambda: False
            client.probe_paused_direct_stream = lambda sid: None
            client.preseed_nup_trailer = lambda *a, **kw: None
            client._send_object_prop_list = lambda *a, **kw: 99

            recorded = []

            def fake_send_partial(handle, offset, stream, length, **kw):
                stream.read(length)
                recorded.append((offset, length, kw.get("response_timeout_ms")))
                return length

            client.send_partial_object = fake_send_partial

            client.send_direct_nup_resumable(
                0x00030001, p, verify_sha256=False, chunk_size=1000
            )
            self.assertEqual(len(recorded), 3)
            self.assertEqual(recorded[0], (0, 1000, me.TRANSFER_TIMEOUT_MS))
            self.assertEqual(recorded[1], (1000, 1000, me.TRANSFER_TIMEOUT_MS))
            self.assertEqual(recorded[2], (2000, 500, me.SEND_OBJECT_RESPONSE_TIMEOUT_MS))


if __name__ == "__main__":
    unittest.main()
