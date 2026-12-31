#!/usr/bin/env python3
"""
OunceVault MTP — Direct USB Bulk MTP Engine for macOS -> Nintendo Switch 2.

Matches OunceVault's libhaze MTP responder protocol byte-for-byte:
  - VID: 0x057E (Nintendo), PID: 0x201D (OunceVault / Haze)
  - Interface: Class 0x06 (Still Imaging), SubClass 0x01, Protocol 0x01, String "MTP"
  - Storages: 0xFFFFFFFE ("1: Project Spider (NAND)"), 0xFFFFFFFD ("2: SD Card")
  - USB Bulk buffer: 4 MiB (haze::UsbBulkPacketBufferSize)
  - >4 GiB uploads: SendObjectPropList (0x9808) with 64-bit size + SendObject (0x100D)
    Data container length = 0xFFFFFFFF sentinel, continuous 4 MiB Bulk OUT stream with
    12-byte header prepended to the first chunk (never a separate short packet), and
    ZLP termination whenever (12 + file_size) % wMaxPacketSize == 0.
"""

from __future__ import annotations

import ctypes.util
import dataclasses
import hashlib
import io
import json
import os
import platform
import re
import struct
import subprocess
import sys
import threading
import time
import unicodedata
from typing import BinaryIO, Callable, List, Optional, Tuple

# ---------------------------------------------------------------------------
# Protocol Constants (exact match to third_party/libhaze/include/haze/ptp.hpp)
# ---------------------------------------------------------------------------
OUNCEVAULT_VID = 0x057E
OUNCEVAULT_PID = 0x201D
# Nintendo Switch 1 / Switch 2 MTP responders.
# 0x201D is libhaze / Atmosphere haze / OunceVault (Switch 2) and OunceVault NX (Switch 1).
# 0x2000 is the default Nintendo Switch device PID, used if usbDs never applies the haze PID
# (hosversion unset, or the legacy 1.x usbDs path).
KNOWN_MTP_PIDS = frozenset({0x201D, 0x2000})

USB_CLASS_IMAGE = 0x06
USB_SUBCLASS_PTP = 0x01
USB_PROTOCOL_PTP = 0x01

CONTAINER_COMMAND = 0x0001
CONTAINER_DATA = 0x0002
CONTAINER_RESPONSE = 0x0003
CONTAINER_EVENT = 0x0004
BULK_HEADER_LEN = 12

# PTP / MTP Operation Codes supported by OunceVault (libhaze)
OP_GET_DEVICE_INFO = 0x1001
OP_OPEN_SESSION = 0x1002
OP_CLOSE_SESSION = 0x1003
OP_GET_STORAGE_IDS = 0x1004
OP_GET_STORAGE_INFO = 0x1005
OP_GET_OBJECT_HANDLES = 0x1007
OP_GET_OBJECT_INFO = 0x1008
OP_GET_OBJECT = 0x1009
OP_DELETE_OBJECT = 0x100B
OP_MOVE_OBJECT = 0x1019
OP_SEND_OBJECT_INFO = 0x100C
OP_SEND_OBJECT = 0x100D
OP_MTP_GET_OBJECT_PROPS_SUPPORTED = 0x9801
OP_MTP_GET_OBJECT_PROP_DESC = 0x9802
OP_MTP_GET_OBJECT_PROP_VALUE = 0x9803
OP_MTP_SET_OBJECT_PROP_VALUE = 0x9804
OP_MTP_GET_OBJ_PROP_LIST = 0x9805
OP_MTP_SEND_OBJECT_PROP_LIST = 0x9808
OP_GET_PARTIAL_OBJECT_64 = 0x95C1
OP_SEND_PARTIAL_OBJECT = 0x95C2
OP_TRUNCATE_OBJECT = 0x95C3
OP_OV_GET_OBJECT_SHA256 = 0x95F0
RESUME_CHUNK_SIZE = 16 * 1024 * 1024

NUP_TRAILER_FILENAME = ".ov_nup_trailer.bin"
NUP_TRAILER_MAGIC = b"OVNUPTR1"
STREAM_PROBE_FILENAME = ".ov_stream_probe.bin"
STREAM_PROBE_REQ_MAGIC = b"OVPRBREQ"
STREAM_PROBE_RSP_MAGIC = b"OVPRBRSP"
STREAM_PROBE_VERSION = 1
STREAM_PROBE_DONE_NO_PRELOAD = 0
STREAM_PROBE_NEED_MORE = 1
STREAM_PROBE_DONE_PRELOAD = 2
STREAM_PROBE_ERROR = 3
NUP_TRAILER_THRESHOLD = 64 * 1024 * 1024  # 64 MiB (matches NUP_STREAM_TRAILER_FAILFAST_OFF)
NUP_TRAILER_MAX_BYTES = 64 * 1024 * 1024  # 64 MiB (matches NUP_STREAM_PRELOAD_MAX_BYTES)
NUP_TRAILER_MAX_SLICES = 256
SW1_SMALL_NCA_MAX = 24 * 1024 * 1024  # 24 MiB: covers CNMT, Control, Legal, Manual, small DLC
DIRECT_INSTALL_EXTS = (".nup", ".nsp", ".nsz", ".xci", ".xcz")
SW1_STREAM_EXTS = (".nsp", ".nsz", ".xci", ".xcz")

TURBO_FOLDER_FILENAME = ".ov_turbo_upload.ovpack"
TURBO_FOLDER_MAGIC = b"OVPK1\x00\x00\x00"
TURBO_FOLDER_HEADER_LEN = 24
TURBO_FOLDER_REC_HDR_LEN = 11
TURBO_TYPE_EOF = 0
TURBO_TYPE_DIR = 1
TURBO_TYPE_FILE = 2
TURBO_FOLDER_MIN_FILES = 8
TURBO_MAX_RELPATH_BYTES = 512
MTP_RESERVED_PROTOCOL_FILENAMES = frozenset({
    NUP_TRAILER_FILENAME,
    STREAM_PROBE_FILENAME,
    TURBO_FOLDER_FILENAME,
    ".ov_resume.json",
})


# ---------------------------------------------------------------------------
# MTP filename sanitization (remote object names only; local files are untouched)
# ---------------------------------------------------------------------------
MTP_MAX_FILENAME_BYTES = 200
MTP_PARTIAL_SUFFIX = ".ovpart"

_MTP_PUNCTUATION = {
    "‘": "'", "’": "'", "‚": "'", "‛": "'", "′": "'", "ʼ": "'",
    "‐": "-", "‑": "-", "‒": "-", "–": "-", "—": "-", "―": "-",
    "−": "-", "－": "-",
}
_MTP_TRANSLITERATE = {
    "ß": "ss", "ẞ": "SS", "æ": "ae", "Æ": "AE", "œ": "oe", "Œ": "OE",
    "ø": "o", "Ø": "O", "đ": "d", "Đ": "D", "ð": "d", "Ð": "D",
    "ł": "l", "Ł": "L", "þ": "th", "Þ": "TH", "ı": "i", "ħ": "h", "Ħ": "H",
}
_cyr_letters = "абвгдежзийклмнопрстуфхцчшщъыьэюяіїєґ"
_cyr_latin = ["a", "b", "v", "g", "d", "e", "zh", "z", "i", "y", "k", "l", "m", "n", "o", "p",
              "r", "s", "t", "u", "f", "kh", "ts", "ch", "sh", "shch", "", "y", "", "e", "yu", "ya",
              "i", "yi", "ye", "g"]
for _cyr, _lat in zip(_cyr_letters, _cyr_latin):
    _MTP_TRANSLITERATE[_cyr] = _lat
    _MTP_TRANSLITERATE[_cyr.upper()] = _lat.capitalize()
del _cyr_letters, _cyr_latin, _cyr, _lat
_MTP_FORBIDDEN = set(':*?"<>|/\\')


def _sanitize_mtp_filename(name: str, *, is_dir: bool = False, max_len: int = MTP_MAX_FILENAME_BYTES) -> str:
    if not is_dir and name in MTP_RESERVED_PROTOCOL_FILENAMES:
        return name
    out = []
    for original in (name or ""):
        # Remove symbols before compatibility decomposition (e.g. trademark -> "TM").
        if original in "™®©℠℗":
            continue
        cat = unicodedata.category(original)
        if cat in ("Cf", "Cs") or original == "\u034f":
            continue
        original = _MTP_PUNCTUATION.get(original, original)
        for ch in unicodedata.normalize("NFKD", original):
            cat = unicodedata.category(ch)
            if cat.startswith("M") or cat in ("Cf", "Cs"):
                continue
            code = ord(ch)
            if ch in _MTP_FORBIDDEN or code < 0x20 or code == 0x7F:
                out.append("_")
            elif 0x20 <= code <= 0x7E:
                out.append(ch)
            elif cat.startswith("Z"):
                out.append(" ")
            elif cat == "Cc":
                out.append("_")
            elif ch in _MTP_PUNCTUATION:
                mapped = _MTP_PUNCTUATION[ch]
                out.append("_" if mapped in _MTP_FORBIDDEN else mapped)
            elif ch in _MTP_TRANSLITERATE:
                out.append(_MTP_TRANSLITERATE[ch])
            elif cat.startswith(("L", "N")):
                out.append("_")
            # Drop remaining non-ASCII punctuation and symbols (including emoji).
    text = "".join(out)
    text = re.sub(r" {2,}", " ", text)
    text = re.sub(r"_{2,}", "_", text)
    text = text.lstrip(" ").rstrip(" .")

    fallback = "folder" if is_dir else "file"

    def meaningful(s: str) -> bool:
        return any(c not in " ._-" for c in s)

    if is_dir:
        stem, ext = text, ""
    else:
        dot = text.rfind(".")
        ext = text[dot:] if dot > 0 else ""
        # A single leading dot denotes a hidden file (including MTP protocol files).
        # If removing leading symbols exposed the extension, restore a fallback stem.
        if dot == 0:
            prefix = []
            for c in (name or ""):
                if "." in unicodedata.normalize("NFKD", c):
                    break
                prefix.append(c)
            if any(not c.isspace() and unicodedata.category(c) not in ("Cf", "Cs")
                   and not unicodedata.category(c).startswith("M") for c in prefix):
                ext = text
        if ext and (len(ext) > 20 or not re.fullmatch(r"\.[A-Za-z0-9_+-]+", ext)):
            ext = ""
        stem = text[:-len(ext)] if ext else text
        if ext:
            if stem.strip(". ") != "":
                stem = stem.rstrip(" ")
            else:
                stem = ""

    if not meaningful(stem):
        stem = fallback

    if len(stem) + len(ext) > max_len:
        stem = stem[:max_len - len(ext)].rstrip(" .")
        if not meaningful(stem):
            stem = fallback
    return stem + ext


def sanitize_mtp_filename(name: str, *, is_dir: bool = False) -> str:
    """Return a safe ASCII object name for FAT/exFAT/HOS over MTP.

    This only transforms the remote name; it never changes the local source file.
    """
    return _sanitize_mtp_filename(name, is_dir=is_dir)


def sanitized_mtp_name(name: str, *, is_dir: bool = False, max_len: int = MTP_MAX_FILENAME_BYTES) -> str:
    """Sanitize a name being sent and log a single-line notice if it changed."""
    clean = _sanitize_mtp_filename(name, is_dir=is_dir, max_len=max_len)
    if clean != name:
        print(f"MTP filename sanitized: {name!r} -> {clean!r}", file=sys.stderr, flush=True)
    return clean



# ---------------------------------------------------------------------------
# Turbo Folder Upload (OVPK1 single-stream uncompressed folder transfer)
# ---------------------------------------------------------------------------
@dataclasses.dataclass
class TurboFolderEntry:
    is_dir: bool
    rel_path: str
    local_path: str
    size: int = 0


@dataclasses.dataclass
class TurboFolderPlan:
    local_dir: str
    root_name: str
    entries: List[TurboFolderEntry]
    total_files: int
    total_dirs: int
    total_payload_bytes: int
    total_stream_bytes: int


def _turbo_skip_name(name: str) -> bool:
    return name == ".DS_Store" or name.startswith("._") or name == "__MACOSX"


def plan_turbo_folder(local_dir: str, root_folder_name: Optional[str] = None) -> TurboFolderPlan:
    """Walk local_dir and build an exact OVPK1 streaming plan without creating temp files."""
    if not os.path.isdir(local_dir):
        raise ValueError(f"Not a directory: {local_dir}")

    root_real = os.path.realpath(local_dir)
    raw_root = root_folder_name if root_folder_name is not None else os.path.basename(local_dir.rstrip(os.sep))
    root_name = sanitize_mtp_filename(raw_root or "folder", is_dir=True)

    entries: List[TurboFolderEntry] = [
        TurboFolderEntry(is_dir=True, rel_path=root_name, local_path=local_dir, size=0)
    ]
    total_files = 0
    total_dirs = 1
    total_payload = 0

    def walk(cur_local: str, cur_rel: str) -> None:
        nonlocal total_files, total_dirs, total_payload
        try:
            items = sorted(os.listdir(cur_local))
        except OSError:
            return
        for item in items:
            if _turbo_skip_name(item):
                continue
            full = os.path.join(cur_local, item)
            if os.path.islink(full):
                try:
                    target_real = os.path.realpath(full)
                    if not os.path.exists(target_real):
                        continue
                    if os.path.commonpath([root_real, target_real]) != root_real:
                        continue
                except (OSError, ValueError):
                    continue
            if os.path.isdir(full):
                clean = sanitize_mtp_filename(item, is_dir=True)
                rel = f"{cur_rel}/{clean}"
                if len(rel.encode("utf-8")) > TURBO_MAX_RELPATH_BYTES:
                    raise MtpError(f"Путь внутри папки превышает {TURBO_MAX_RELPATH_BYTES} байт: {rel}")
                entries.append(TurboFolderEntry(is_dir=True, rel_path=rel, local_path=full, size=0))
                total_dirs += 1
                walk(full, rel)
            elif os.path.isfile(full):
                clean = sanitize_mtp_filename(item, is_dir=False)
                rel = f"{cur_rel}/{clean}"
                if len(rel.encode("utf-8")) > TURBO_MAX_RELPATH_BYTES:
                    raise MtpError(f"Путь внутри папки превышает {TURBO_MAX_RELPATH_BYTES} байт: {rel}")
                sz = os.path.getsize(full)
                entries.append(TurboFolderEntry(is_dir=False, rel_path=rel, local_path=full, size=sz))
                total_files += 1
                total_payload += sz

    walk(local_dir, root_name)

    stream_bytes = TURBO_FOLDER_HEADER_LEN + TURBO_FOLDER_REC_HDR_LEN  # header + EOF record
    for e in entries:
        rel_len = len(e.rel_path.encode("utf-8"))
        stream_bytes += TURBO_FOLDER_REC_HDR_LEN + rel_len + (0 if e.is_dir else e.size)

    return TurboFolderPlan(
        local_dir=local_dir,
        root_name=root_name,
        entries=entries,
        total_files=total_files,
        total_dirs=total_dirs,
        total_payload_bytes=total_payload,
        total_stream_bytes=stream_bytes,
    )


def iter_turbo_folder_stream(plan: TurboFolderPlan, chunk_size: int = 1024 * 1024):
    """Yield OVPK1 stream chunks directly from disk in memory (zero temp archive files)."""
    chunk_size = max(4096, int(chunk_size))
    buf = bytearray()

    def emit_ready():
        while len(buf) >= chunk_size:
            out = bytes(buf[:chunk_size])
            del buf[:chunk_size]
            yield out

    buf.extend(
        struct.pack(
            "<8sIIQ",
            TURBO_FOLDER_MAGIC,
            plan.total_files,
            plan.total_dirs,
            plan.total_payload_bytes,
        )
    )
    yield from emit_ready()

    for entry in plan.entries:
        rel_b = entry.rel_path.encode("utf-8")
        if entry.is_dir:
            buf.extend(struct.pack("<BHQ", TURBO_TYPE_DIR, len(rel_b), 0))
            buf.extend(rel_b)
            yield from emit_ready()
        else:
            buf.extend(struct.pack("<BHQ", TURBO_TYPE_FILE, len(rel_b), entry.size))
            buf.extend(rel_b)
            yield from emit_ready()
            remaining = entry.size
            if remaining > 0:
                with open(entry.local_path, "rb") as f:
                    while remaining > 0:
                        data = f.read(min(chunk_size, remaining))
                        if not data:
                            raise MtpError(
                                f"Файл изменился во время Turbo-загрузки: {entry.local_path}"
                            )
                        buf.extend(data)
                        remaining -= len(data)
                        yield from emit_ready()

    buf.extend(struct.pack("<BHQ", TURBO_TYPE_EOF, 0, 0))
    yield from emit_ready()
    if buf:
        yield bytes(buf)


class _ChunkIteratorStream:
    """Minimal BinaryIO-like .read(n) adapter over a bytes-chunk generator."""

    def __init__(self, chunk_iter):
        self._iter = iter(chunk_iter)
        self._buf = bytearray()
        self._eof = False

    def read(self, n: int = -1) -> bytes:
        if n == 0:
            return b""
        if n < 0:
            while not self._eof:
                try:
                    self._buf.extend(next(self._iter))
                except StopIteration:
                    self._eof = True
            out = bytes(self._buf)
            self._buf.clear()
            return out
        while len(self._buf) < n and not self._eof:
            try:
                self._buf.extend(next(self._iter))
            except StopIteration:
                self._eof = True
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

def is_direct_install_name(path_or_name: str) -> bool:
    low = (path_or_name or "").lower()
    return low.endswith(DIRECT_INSTALL_EXTS)


def is_sw1_stream_name(path_or_name: str) -> bool:
    low = (path_or_name or "").lower()
    return low.endswith(SW1_STREAM_EXTS)


def inspect_nup_trailer(
    local_path: str,
    threshold: int = NUP_TRAILER_THRESHOLD,
) -> Optional[Dict[str, Any]]:
    """
    Inspect a local .nup file in <1 ms to see if its TOC/index sits past the initial
    stream window (a trailer/footer-TOC .nup, e.g. Indiana Jones).

    Returns None for normal header-TOC .nup files (toc_off <= threshold) or non-.nup files.
    Otherwise returns a dict containing the packed OVNUPTR1 payload ready to pre-seed
    on Switch 2 via .ov_nup_trailer.bin before streaming the .nup.
    """
    try:
        file_size = os.path.getsize(local_path)
    except OSError:
        return None
    if file_size < 0x80:
        return None

    with open(local_path, "rb") as f:
        head = f.read(0x80)
        if len(head) < 0x80 or head[:4] != b"NUP\x01":
            return None
        toc_off, toc_size = struct.unpack_from("<QQ", head, 0x08)
        ntitles = struct.unpack_from("<I", head, 0x48)[0]

        if toc_off < 0x80 or toc_size < 0x30 or toc_off > file_size or toc_size > file_size - toc_off:
            return None
        if toc_off <= threshold:
            return None
        if toc_size > NUP_TRAILER_MAX_BYTES:
            raise MtpError(
                f"Оглавление .nup слишком велико для предзагрузки ({toc_size / (1024 * 1024):.1f} МБ). "
                "Скопируйте этот .nup на SD-карту и установите оттуда."
            )

        f.seek(toc_off)
        toc_bytes = f.read(toc_size)
        if len(toc_bytes) != toc_size:
            return None

        slices: List[Tuple[int, bytes]] = [(toc_off, toc_bytes)]
        total_slice_bytes = toc_size

        def _is_covered(off: int, length: int) -> bool:
            end = off + length
            for s_off, s_data in slices:
                if off >= s_off and end <= s_off + len(s_data):
                    return True
            return False

        # Also pre-seed any title control records (NACP/icon/name) that sit past threshold.
        if (
            toc_bytes[:4] == b"TOC\x01"
            and ntitles > 0
            and 0x30 + 0x40 * ntitles <= len(toc_bytes)
        ):
            for i in range(ntitles):
                if len(slices) >= NUP_TRAILER_MAX_SLICES:
                    break
                rec_pos = 0x30 + 0x40 * i
                blob_off = struct.unpack_from("<Q", toc_bytes, rec_pos + 32)[0]
                blob_size = struct.unpack_from("<I", toc_bytes, rec_pos + 40)[0]
                if (
                    blob_size >= 8
                    and blob_off > threshold
                    and blob_off <= file_size
                    and blob_size <= file_size - blob_off
                    and not _is_covered(blob_off, blob_size)
                    and total_slice_bytes + blob_size <= NUP_TRAILER_MAX_BYTES
                ):
                    f.seek(blob_off)
                    blob_bytes = f.read(blob_size)
                    if len(blob_bytes) == blob_size:
                        slices.append((blob_off, blob_bytes))
                        total_slice_bytes += blob_size

    buf = bytearray()
    buf += NUP_TRAILER_MAGIC
    buf += struct.pack("<QII", file_size, len(slices), 0)
    for s_off, s_data in slices:
        buf += struct.pack("<QQ", s_off, len(s_data))
        buf += s_data

    return {
        "file_size": file_size,
        "toc_off": toc_off,
        "toc_size": toc_size,
        "slices": len(slices),
        "payload": bytes(buf),
    }


def _pack_ovnuptr1(file_size: int, slices: List[Tuple[int, bytes]]) -> bytes:
    buf = bytearray()
    buf += NUP_TRAILER_MAGIC
    buf += struct.pack("<QII", file_size, len(slices), 0)
    for s_off, s_data in slices:
        buf += struct.pack("<QQ", s_off, len(s_data))
        buf += s_data
    return bytes(buf)


def _pack_probe_request(filename: str, file_size: int, slices: List[Tuple[int, bytes]]) -> bytes:
    name_bytes = sanitize_mtp_filename(os.path.basename(filename)).encode("ascii")
    buf = bytearray()
    buf += STREAM_PROBE_REQ_MAGIC
    buf += struct.pack("<IIQII", STREAM_PROBE_VERSION, 0, file_size, len(name_bytes), len(slices))
    buf += name_bytes
    for s_off, s_data in slices:
        buf += struct.pack("<QII", s_off, len(s_data), 0)
        buf += s_data
    return bytes(buf)


def _unpack_probe_response(data: bytes) -> Tuple[int, str, List[Tuple[int, int]]]:
    if len(data) < 24 or data[:8] != STREAM_PROBE_RSP_MAGIC:
        raise MtpError("Некорректный ответ .ov_stream_probe.bin от Switch 2")
    ver, status, range_count, msg_len = struct.unpack_from("<IIII", data, 8)
    if ver != STREAM_PROBE_VERSION:
        raise MtpError(f"Неподдерживаемая версия протокола probe: {ver}")
    pos = 24
    if pos + msg_len > len(data):
        raise MtpError("Обрезанное сообщение в ответе .ov_stream_probe.bin")
    msg = data[pos:pos + msg_len].decode("utf-8", errors="replace")
    pos += msg_len
    if pos + 16 * range_count > len(data):
        raise MtpError("Обрезанный список диапазонов в ответе .ov_stream_probe.bin")
    ranges: List[Tuple[int, int]] = []
    for _ in range(range_count):
        off, length = struct.unpack_from("<QQ", data, pos)
        ranges.append((off, length))
        pos += 16
    return status, msg, ranges


def _merge_slices(raw_slices: List[Tuple[int, bytes]]) -> List[Tuple[int, bytes]]:
    """Sort and coalesce overlapping or adjacent byte slices."""
    if not raw_slices:
        return []
    ordered = sorted(raw_slices, key=lambda x: (x[0], -len(x[1])))
    merged: List[Tuple[int, bytes]] = []
    for off, data in ordered:
        if not data:
            continue
        if not merged:
            merged.append((off, data))
            continue
        p_off, p_data = merged[-1]
        p_end = p_off + len(p_data)
        end = off + len(data)
        if end <= p_end:
            continue  # fully covered
        if off <= p_end:
            # overlap or adjacent: extend previous slice
            merged[-1] = (p_off, p_data + data[p_end - off:])
        else:
            merged.append((off, data))
    return merged


def _parse_pfs0_entries(f, file_size: int) -> Tuple[List[Tuple[int, bytes]], List[Tuple[str, int, int]]]:
    f.seek(0)
    hdr = f.read(16)
    if len(hdr) < 16 or hdr[:4] != b"PFS0":
        return [], []
    count, strsize = struct.unpack_from("<II", hdr, 4)
    if count == 0 or count > 4096 or strsize > 4 * 1024 * 1024:
        return [], []
    hdr_total = 16 + 24 * count + strsize
    if hdr_total > file_size:
        return [], []
    f.seek(0)
    full_hdr = f.read(hdr_total)
    if len(full_hdr) < hdr_total:
        return [], []
    str_base = 16 + 24 * count
    entries: List[Tuple[str, int, int]] = []
    for i in range(count):
        rec = 16 + 24 * i
        e_off, e_sz, name_at = struct.unpack_from("<QQI", full_hdr, rec)
        if name_at >= strsize:
            continue
        nul = full_hdr.find(b"\x00", str_base + name_at, hdr_total)
        if nul < 0:
            nul = hdr_total
        name = full_hdr[str_base + name_at:nul].decode("utf-8", errors="replace")
        abs_off = hdr_total + e_off
        if abs_off <= file_size and e_sz <= file_size - abs_off:
            entries.append((name, abs_off, e_sz))
    return [(0, full_hdr)], entries


def _read_hfs0(f, off: int, file_size: int) -> Tuple[Optional[bytes], List[Tuple[str, int, int]]]:
    if off < 0 or off + 16 > file_size:
        return None, []
    f.seek(off)
    hdr = f.read(16)
    if len(hdr) < 16 or hdr[:4] != b"HFS0":
        return None, []
    count, strsize = struct.unpack_from("<II", hdr, 4)
    if count == 0 or count > 4096 or strsize > 4 * 1024 * 1024:
        return None, []
    hdr_total = 16 + 0x40 * count + strsize
    if off + hdr_total > file_size:
        return None, []
    f.seek(off)
    full_hdr = f.read(hdr_total)
    if len(full_hdr) < hdr_total:
        return None, []
    str_base = 16 + 0x40 * count
    entries: List[Tuple[str, int, int]] = []
    for i in range(count):
        rec = 16 + 0x40 * i
        e_off, e_sz, name_at = struct.unpack_from("<QQI", full_hdr, rec)
        if name_at >= strsize:
            continue
        nul = full_hdr.find(b"\x00", str_base + name_at, hdr_total)
        if nul < 0:
            nul = hdr_total
        name = full_hdr[str_base + name_at:nul].decode("utf-8", errors="replace")
        abs_off = off + hdr_total + e_off
        if abs_off <= file_size and e_sz <= file_size - abs_off:
            entries.append((name, abs_off, e_sz))
    return full_hdr, entries


def _parse_xci_entries(f, file_size: int) -> Tuple[List[Tuple[int, bytes]], List[Tuple[str, int, int]]]:
    f.seek(0)
    probe = f.read(min(file_size, 0x1200))
    if len(probe) < 0x200:
        return [], []
    base = 0
    if probe[0x100:0x104] == b"HEAD":
        base = 0
    elif len(probe) >= 0x1200 and probe[0x1100:0x1104] == b"HEAD":
        base = 0x1000
    else:
        return [], []
    head = probe[base:base + 0x200]
    root_off = base + struct.unpack_from("<Q", head, 0x130)[0]
    pre: List[Tuple[int, bytes]] = [(0, probe[:0x200])]
    if base:
        pre.append((base, head))
    root_hdr, root_entries = _read_hfs0(f, root_off, file_size)
    if root_hdr is None:
        return [], []
    pre.append((root_off, root_hdr))
    sec_off = None
    for name, e_off, _ in root_entries:
        if name == "secure":
            sec_off = e_off
            break
    if sec_off is None:
        return [], []
    sec_hdr, sec_entries = _read_hfs0(f, sec_off, file_size)
    if sec_hdr is None:
        return [], []
    pre.append((sec_off, sec_hdr))
    return pre, sec_entries


def _ncz_header_size(f, off: int, sz: int) -> int:
    """Return byte length at the start of an .ncz covering 0x4000 + NCZSECTN + optional NCZBLOCK."""
    nca_plain = 0x4000
    if sz <= nca_plain:
        return sz
    f.seek(off + nca_plain)
    sh = f.read(16)
    if len(sh) < 16 or sh[:8] != b"NCZSECTN":
        return min(sz, nca_plain)
    nsec = struct.unpack_from("<Q", sh, 8)[0]
    if nsec == 0 or nsec > 100000:
        return min(sz, nca_plain)
    body = nca_plain + 16 + 0x40 * nsec
    if body >= sz:
        return sz
    f.seek(off + body)
    bh = f.read(24)
    if len(bh) == 24 and bh[:8] == b"NCZBLOCK":
        nblocks = struct.unpack_from("<I", bh, 12)[0]
        end = body + 24 + 4 * nblocks
        return min(sz, end)
    return min(sz, body + 24)


def inspect_sw1_preload(
    local_path: str,
    max_bytes: int = NUP_TRAILER_MAX_BYTES,
    max_slices: int = NUP_TRAILER_MAX_SLICES,
    small_nca_max: int = SW1_SMALL_NCA_MAX,
) -> Optional[Dict[str, Any]]:
    """
    Inspect a local Switch 1 container (.nsp/.nsz/.xci/.xcz) without prod.keys and pack
    its container headers, .tik files, NCA/NCZ headers, and small NCAs (Meta/Control/Legal/Manual/small DLC)
    into an OVNUPTR1 payload for pre-seeding via .ov_nup_trailer.bin before single-pass USB-C streaming.
    """
    if not local_path or not is_sw1_stream_name(local_path) or not os.path.isfile(local_path):
        return None
    file_size = os.path.getsize(local_path)
    if file_size < 0x20:
        return None
    low = local_path.lower()
    is_xci = low.endswith((".xci", ".xcz"))

    with open(local_path, "rb") as f:
        if is_xci:
            hdr_slices, entries = _parse_xci_entries(f, file_size)
        else:
            hdr_slices, entries = _parse_pfs0_entries(f, file_size)
        if not entries:
            return None

        # Priority 1: container headers + all .tik + header of every .nca/.ncz
        # Map by entry index so Priority 2 can upgrade a header slice to a full NCA slice.
        slices_base: List[Tuple[int, bytes]] = list(hdr_slices)
        used_bytes = sum(len(d) for _, d in slices_base)
        entry_slices: Dict[int, Tuple[int, bytes]] = {}
        small_candidates: List[Tuple[int, int, str, int, int]] = []  # (prio, sz, name, idx, off)

        for idx, (name, off, sz) in enumerate(entries):
            nl = name.lower()
            if nl.endswith(".tik"):
                want = min(sz, 64 * 1024)
                if want > 0 and used_bytes + want <= max_bytes:
                    f.seek(off)
                    data = f.read(want)
                    if len(data) == want:
                        entry_slices[idx] = (off, data)
                        used_bytes += want
            elif nl.endswith(".nca") or nl.endswith(".ncz"):
                hdr_len = _ncz_header_size(f, off, sz) if nl.endswith(".ncz") else min(sz, 0xC00)
                hdr_len = min(hdr_len, max_bytes - used_bytes) if used_bytes < max_bytes else 0
                if hdr_len > 0:
                    f.seek(off)
                    data = f.read(hdr_len)
                    if len(data) == hdr_len:
                        entry_slices[idx] = (off, data)
                        used_bytes += hdr_len
                if sz <= small_nca_max and sz > hdr_len:
                    prio = 0 if ".cnmt." in nl else 1
                    small_candidates.append((prio, sz, name, idx, off))

        # Priority 2: upgrade small NCAs (.cnmt.nca first, then smallest NCAs: Control, Legal, Manual, DLC)
        small_candidates.sort(key=lambda x: (x[0], x[1]))
        for _, sz, _, idx, off in small_candidates:
            prev_len = len(entry_slices[idx][1]) if idx in entry_slices else 0
            extra = sz - prev_len
            if extra <= 0 or used_bytes + extra > max_bytes:
                continue
            f.seek(off)
            full_data = f.read(sz)
            if len(full_data) == sz:
                entry_slices[idx] = (off, full_data)
                used_bytes += extra

    merged = _merge_slices(slices_base + list(entry_slices.values()))
    if len(merged) > max_slices:
        # Keep container headers + first max_slices entries (always within cap)
        merged = merged[:max_slices]
    if not merged:
        return None
    total_slice_bytes = sum(len(d) for _, d in merged)
    payload = _pack_ovnuptr1(file_size, merged)
    return {
        "file_size": file_size,
        "slice_count": len(merged),
        "total_slice_bytes": total_slice_bytes,
        "entry_count": len(entries),
        "payload": payload,
    }

# Response Codes
RESP_OK = 0x2001
RESP_GENERAL_ERROR = 0x2002
RESP_SESSION_NOT_OPEN = 0x2003
RESP_INVALID_TRANSACTION_ID = 0x2004
RESP_OPERATION_NOT_SUPPORTED = 0x2005
RESP_PARAMETER_NOT_SUPPORTED = 0x2006
RESP_INVALID_STORAGE_ID = 0x2008
RESP_INVALID_OBJECT_HANDLE = 0x2009
RESP_STORE_FULL = 0x200C
RESP_ACCESS_DENIED = 0x200F
RESP_INVALID_PARENT_OBJECT = 0x201A
RESP_INVALID_PARAMETER = 0x201D
RESP_SESSION_ALREADY_OPEN = 0x201E
RESP_MTP_OBJECT_PROP_NOT_SUPPORTED = 0xA80A
RESP_MTP_INVALID_OBJECT_PROP_VALUE = 0xA802

# Formats / Associations / Properties / Data Types
FMT_UNDEFINED = 0x3000
FMT_ASSOCIATION = 0x3001
ASSOC_UNDEFINED = 0x0000
ASSOC_GENERIC_FOLDER = 0x0001

PROP_STORAGE_ID = 0xDC01
PROP_OBJECT_FORMAT = 0xDC02
PROP_OBJECT_SIZE = 0xDC04
PROP_OBJECT_FILE_NAME = 0xDC07
PROP_PARENT_OBJECT = 0xDC0B
PROP_PERSISTENT_UID = 0xDC41

DTYPE_U32 = 0x0006
DTYPE_U64 = 0x0008
DTYPE_U128 = 0x000A
DTYPE_STRING = 0xFFFF

ROOT_PARENT = 0xFFFFFFFF
SIZE_32BIT_SENTINEL = 0xFFFFFFFF

# Matches haze::UsbBulkPacketBufferSize (4 MiB) — multiple of both 512 and 1024
DEFAULT_CHUNK_SIZE = 4 * 1024 * 1024
DEFAULT_TIMEOUT_MS = 15000
TRANSFER_TIMEOUT_MS = 60000
# Final SendObject response: the Direct NUP stream install finishes inside CloseFile.
SEND_OBJECT_RESPONSE_TIMEOUT_MS = 30 * 60 * 1000


MOVE_UNSUPPORTED_MSG = (
    "Эта версия OunceVault_v2b.nro на Switch 2 не поддерживает перемещение файлов внутри SD-карты. "
    "Обновите OunceVault_v2b.nro на Switch 2 до новой версии и подключитесь снова."
)


class MtpError(Exception):
    """Base MTP error."""


class MtpDeviceNotFound(MtpError):
    """OunceVault USB device is not connected."""


class MtpUsbBusyError(MtpError):
    """USB interface is claimed by another process (e.g. macOS PTPCamera)."""


class MtpProtocolError(MtpError):
    """MTP protocol / response code error."""

    def __init__(self, message: str, response_code: Optional[int] = None):
        super().__init__(message)
        self.response_code = response_code


class MtpCancelled(MtpError):
    """Transfer cancelled by user."""


class MtpIntegrityError(MtpError):
    """SHA-256 integrity verification mismatch."""


@dataclasses.dataclass
class DeviceInfo:
    manufacturer: str = ""
    model: str = ""
    version: str = ""
    serial: str = ""
    operations: List[int] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class StorageInfo:
    storage_id: int
    description: str
    volume_label: str
    max_capacity: int
    free_space: int
    storage_type: int = 0
    filesystem_type: int = 0
    access_capability: int = 0

    @property
    def is_direct_nup_stream(self) -> bool:
        desc = (self.description or "").lower()
        vol = (self.volume_label or "").lower()
        return (
            ("direct nup" in desc)
            or ("direct game" in desc)
            or ("direct install" in desc)
            or ("microsd install" in desc)
            or ("nand install" in desc)
            or ("sd install" in desc)
            or ("stream" in desc and ("nup" in desc or "game" in desc or "install" in desc))
            or ("stream" in vol)
        )


def is_stream_storage(storage: StorageInfo) -> bool:
    return bool(storage and storage.is_direct_nup_stream)


def find_stream_storage(storages: List[StorageInfo]) -> Optional[StorageInfo]:
    for st in storages:
        if is_stream_storage(st):
            return st
    return None


@dataclasses.dataclass
class ObjectEntry:
    handle: int
    storage_id: int
    parent_handle: int
    name: str
    size: int
    is_folder: bool
    object_format: int = FMT_UNDEFINED


ProgressCallback = Callable[[int, int, float, float], None]


# ---------------------------------------------------------------------------
# PTP Binary Encoding / Decoding Helpers
# ---------------------------------------------------------------------------
def encode_ptp_string(s: str) -> bytes:
    if not s:
        return b"\x00"
    encoded = s.encode("utf-16le")
    char_count = (len(encoded) // 2) + 1  # includes null terminator
    if char_count > 255:
        s = s[:254]
        encoded = s.encode("utf-16le")
        char_count = (len(encoded) // 2) + 1
    return struct.pack("<B", char_count) + encoded + b"\x00\x00"


def decode_ptp_string(buf: bytes, offset: int) -> Tuple[str, int]:
    if offset >= len(buf):
        return "", offset
    char_count = buf[offset]
    offset += 1
    if char_count == 0:
        return "", offset
    byte_len = char_count * 2
    raw = buf[offset : offset + byte_len]
    offset += byte_len
    text = raw.decode("utf-16le", errors="replace")
    if text.endswith("\x00"):
        text = text[:-1]
    return text, offset


def decode_u16_array(buf: bytes, offset: int) -> Tuple[List[int], int]:
    (count,) = struct.unpack_from("<I", buf, offset)
    offset += 4
    vals = list(struct.unpack_from(f"<{count}H", buf, offset))
    offset += count * 2
    return vals, offset


def decode_u32_array(buf: bytes, offset: int) -> Tuple[List[int], int]:
    (count,) = struct.unpack_from("<I", buf, offset)
    offset += 4
    vals = list(struct.unpack_from(f"<{count}I", buf, offset))
    offset += count * 4
    return vals, offset


def pack_container_header(length: int, ctype: int, code: int, trans_id: int) -> bytes:
    return struct.pack("<IHHI", length & 0xFFFFFFFF, ctype, code, trans_id)


def unpack_container_header(data: bytes) -> Tuple[int, int, int, int]:
    if len(data) < BULK_HEADER_LEN:
        raise MtpProtocolError(f"Short MTP container header: {len(data)} bytes")
    return struct.unpack_from("<IHHI", data, 0)


# ---------------------------------------------------------------------------
# macOS Helpers: libusb discovery & PTPCamera release
# ---------------------------------------------------------------------------
def find_libusb_path() -> Optional[str]:
    candidates = [
        "/opt/homebrew/lib/libusb-1.0.dylib",
        "/usr/local/lib/libusb-1.0.dylib",
        "/opt/local/lib/libusb-1.0.dylib",
        "/opt/homebrew/opt/libusb/lib/libusb-1.0.dylib",
        "/usr/local/opt/libusb/lib/libusb-1.0.dylib",
    ]
    for path in candidates:
        if os.path.exists(path):
            return path
    found = ctypes.util.find_library("usb-1.0")
    if found:
        return found
    return None


def get_pyusb_backend():
    import usb.backend.libusb1 as libusb1

    lib_path = find_libusb_path()
    if lib_path:
        backend = libusb1.get_backend(find_library=lambda _name: lib_path)
        if backend is not None:
            return backend
    return libusb1.get_backend()


def release_macos_ptpcamera() -> Tuple[bool, str]:
    """Terminate macOS PTPCamera / icdd helper that hogs MTP/PTP devices."""
    if platform.system() != "Darwin":
        return False, "Не macOS (PTPCamera не требуется)"
    killed = []
    for proc in ("PTPCamera", "mscamerad-xpc"):
        try:
            res = subprocess.run(
                ["killall", "-9", proc],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=3,
            )
            if res.returncode == 0:
                killed.append(proc)
        except Exception:
            pass
    if killed:
        time.sleep(0.35)
        return True, f"Освобождён USB (завершены: {', '.join(killed)})"
    return True, "PTPCamera не запущен (USB свободен)"


# ---------------------------------------------------------------------------
# USB Bulk Transport Layer
# ---------------------------------------------------------------------------
class BulkTransport:
    """Abstract Bulk USB transport (implemented by PyUsbBulkTransport & test mocks)."""

    wMaxPacketSize: int = 512

    def write(self, data: bytes, timeout_ms: int = DEFAULT_TIMEOUT_MS) -> int:
        raise NotImplementedError

    def read(self, size: int, timeout_ms: int = DEFAULT_TIMEOUT_MS) -> bytes:
        raise NotImplementedError

    def clear_halt(self) -> None:
        pass

    def close(self) -> None:
        pass


class PyUsbBulkTransport(BulkTransport):
    """Direct pyusb + libusb1 Bulk transport for OunceVault."""

    def __init__(self, dev, intf, ep_in, ep_out):
        self.dev = dev
        self.intf = intf
        self.ep_in = ep_in
        self.ep_out = ep_out
        self.wMaxPacketSize = int(getattr(ep_out, "wMaxPacketSize", 512) or 512)
        self.usb_product = _usb_string(dev, "product")
        self.id_vendor = int(getattr(dev, "idVendor", 0) or 0)
        self.id_product = int(getattr(dev, "idProduct", 0) or 0)
        self.in_max_packet = int(getattr(ep_in, "wMaxPacketSize", 512) or 512)
        self.closed = False

    def write(self, data: bytes, timeout_ms: int = DEFAULT_TIMEOUT_MS) -> int:
        if self.closed:
            raise MtpError("USB transport is closed")
        # Zero-length packet (ZLP)
        if len(data) == 0:
            return int(self.ep_out.write(b"", timeout=timeout_ms))
        mv = memoryview(data)
        total = len(mv)
        sent = 0
        while sent < total:
            n = int(self.ep_out.write(mv[sent:], timeout=timeout_ms))
            if n <= 0:
                raise MtpError(f"USB Bulk OUT short write ({sent}/{total} bytes)")
            sent += n
        return sent

    def read(self, size: int, timeout_ms: int = DEFAULT_TIMEOUT_MS) -> bytes:
        if self.closed:
            raise MtpError("USB transport is closed")
        arr = self.ep_in.read(size, timeout=timeout_ms)
        return bytes(arr)

    def clear_halt(self) -> None:
        import usb.util

        try:
            usb.util.clear_halt(self.dev, self.ep_in.bEndpointAddress)
        except Exception:
            pass
        try:
            usb.util.clear_halt(self.dev, self.ep_out.bEndpointAddress)
        except Exception:
            pass

    def close(self) -> None:
        if self.closed:
            return
        self.closed = True
        import usb.util

        try:
            usb.util.release_interface(self.dev, self.intf.bInterfaceNumber)
        except Exception:
            pass
        try:
            usb.util.dispose_resources(self.dev)
        except Exception:
            pass


def _find_mtp_interface(dev):
    import usb.util

    try:
        cfg = dev.get_active_configuration()
    except Exception:
        dev.set_configuration()
        cfg = dev.get_active_configuration()

    for intf in cfg:
        is_image_class = (
            intf.bInterfaceClass == USB_CLASS_IMAGE
            and intf.bInterfaceSubClass == USB_SUBCLASS_PTP
            and intf.bInterfaceProtocol == USB_PROTOCOL_PTP
        )
        is_mtp_str = False
        if not is_image_class and getattr(intf, "iInterface", 0):
            try:
                s = usb.util.get_string(dev, intf.iInterface)
                if s and "MTP" in s.upper():
                    is_mtp_str = True
            except Exception:
                pass
        if is_image_class or is_mtp_str:
            ep_in = usb.util.find_descriptor(
                intf,
                custom_match=lambda e: (
                    usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_IN
                    and usb.util.endpoint_type(e.bmAttributes) == usb.util.ENDPOINT_TYPE_BULK
                ),
            )
            ep_out = usb.util.find_descriptor(
                intf,
                custom_match=lambda e: (
                    usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_OUT
                    and usb.util.endpoint_type(e.bmAttributes) == usb.util.ENDPOINT_TYPE_BULK
                ),
            )
            if ep_in is not None and ep_out is not None:
                return intf, ep_in, ep_out
    return None, None, None


def _usb_string(dev, attr: str) -> str:
    try:
        val = getattr(dev, attr, None)
        if callable(val):
            val = val()
        return str(val or "")
    except Exception:
        return ""


def select_ouncevault_usb_device(devices, find_mtp_interface):
    """Pick the OunceVault MTP device among USB devices.

    Prefers Nintendo 0x057E:0x201D (Switch 2 OunceVault and Switch 1 OunceVault NX),
    then other Nintendo MTP product IDs (including 0x2000), then any device that
    exposes a Still-Image/MTP interface. A Nintendo 0x201D device is kept even if
    its interface cannot be inspected yet, matching the previous primary lookup.
    """
    ranked = []
    fallback_201d = None
    for cand in devices or []:
        try:
            vid = int(getattr(cand, "idVendor", 0) or 0)
            pid = int(getattr(cand, "idProduct", 0) or 0)
        except Exception:
            continue
        intf = None
        try:
            intf, _ep_in, _ep_out = find_mtp_interface(cand)
        except Exception:
            intf = None
        if vid == OUNCEVAULT_VID and pid == OUNCEVAULT_PID and fallback_201d is None:
            fallback_201d = cand
        if intf is None:
            continue
        if vid == OUNCEVAULT_VID and pid == OUNCEVAULT_PID:
            score = 300
        elif vid == OUNCEVAULT_VID and pid in KNOWN_MTP_PIDS:
            score = 200
        elif vid == OUNCEVAULT_VID:
            score = 150
        else:
            score = 50
        product = _usb_string(cand, "product").lower()
        if "ouncevault" in product or "switch" in product:
            score += 20
        ranked.append((score, cand))
    if ranked:
        ranked.sort(key=lambda item: item[0], reverse=True)
        return ranked[0][1]
    return fallback_201d


def is_dbi_storage_desc(desc: str, volume_label: str = "") -> bool:
    """True when a storage description/volume matches DBI's signature virtual storages."""
    blob = f"{desc or ''} {volume_label or ''}".lower()
    if "direct nup" in blob or "direct game" in blob or "direct install" in blob:
        return False
    return (
        "external sd card" in blob
        or "microsd install" in blob
        or "nand install" in blob
        or "installed games" in blob
        or "7: saves" in blob
        or "saves" == blob.strip()
    )


def _has_ouncevault_storage_markers(storages) -> bool:
    for st in storages or []:
        if isinstance(st, dict):
            desc = str(st.get("description") or "")
            vol = str(st.get("volume_label") or "")
        else:
            desc = str(getattr(st, "description", "") or "")
            vol = str(getattr(st, "volume_label", "") or "")
        blob = f"{desc} {vol}".lower()
        if (
            "project spider" in blob
            or "direct game install" in blob
            or "direct nup" in blob
            or "direct install" in blob
            or "root user nand" in blob
        ):
            return True
    return False


def _has_dbi_storage_markers(storages) -> bool:
    for st in storages or []:
        if isinstance(st, dict):
            desc = str(st.get("description") or "")
            vol = str(st.get("volume_label") or "")
        else:
            desc = str(getattr(st, "description", "") or "")
            vol = str(getattr(st, "volume_label", "") or "")
        if is_dbi_storage_desc(desc, vol):
            return True
    return False


def classify_ouncevault_console(device_info=None, storages=None, usb_product: str = "") -> dict:
    """Return device_kind, device_label, is_dbi, is_ouncevault for Switch 2 / Switch 1 / DBI / generic MTP.

    Detects DBI from GetDeviceInfo (model/manufacturer/version) OR DBI's signature virtual storages
    ("1: External SD Card", "4: NAND Install", "5: MicroSD Install", "6: Installed games", "7: Saves").
    Switch 1 OunceVault NX does not expose "1: Project Spider (NAND)" (user:/ is not mounted).
    Switch 2 does. An explicit "OunceVault NX" model or USB product string wins for OunceVault NX.
    """
    model = ""
    manufacturer = ""
    version = ""
    serial = ""
    ops = ()
    if device_info is not None:
        if isinstance(device_info, dict):
            model = str(device_info.get("model") or "")
            manufacturer = str(device_info.get("manufacturer") or "")
            version = str(device_info.get("version") or device_info.get("device_version") or "")
            serial = str(device_info.get("serial") or "")
            ops = device_info.get("operations") or device_info.get("operations_supported") or ()
        else:
            model = str(getattr(device_info, "model", "") or "")
            manufacturer = str(getattr(device_info, "manufacturer", "") or "")
            version = str(getattr(device_info, "version", "") or getattr(device_info, "device_version", "") or "")
            serial = str(getattr(device_info, "serial", "") or "")
            ops = getattr(device_info, "operations", None) or getattr(device_info, "operations_supported", None) or ()

    blob = " ".join([model, manufacturer, version, serial, usb_product or ""]).lower()
    descs = []
    for st in storages or []:
        if isinstance(st, dict):
            descs.append(str(st.get("description") or ""))
            descs.append(str(st.get("volume_label") or ""))
        else:
            descs.append(str(getattr(st, "description", "") or ""))
            descs.append(str(getattr(st, "volume_label", "") or ""))
    desc_blob = " ".join(descs).lower()

    is_dbi_id = bool(re.search(r"(?:^|[^a-z0-9])dbi(?:[^a-z0-9]|$)", blob))
    is_dbi_storages = _has_dbi_storage_markers(storages)
    is_ov_id = ("ouncevault" in blob) or (OP_OV_GET_OBJECT_SHA256 in ops)
    is_ov_storages = _has_ouncevault_storage_markers(storages)

    if is_dbi_id or (is_dbi_storages and not is_ov_id):
        return {
            "device_kind": "dbi",
            "device_label": "Switch 1 (DBI MTP)",
            "is_dbi": True,
            "is_ouncevault": False,
        }
    if "ouncevault nx" in blob or "switch 1" in blob:
        return {
            "device_kind": "switch1",
            "device_label": "Switch 1 (OunceVault NX)",
            "is_dbi": False,
            "is_ouncevault": True,
        }
    if "project spider" in desc_blob:
        return {
            "device_kind": "switch2",
            "device_label": "Switch 2 (OunceVault)",
            "is_dbi": False,
            "is_ouncevault": True,
        }
    if storages:
        if is_ov_id or is_ov_storages:
            kind = "switch1" if ("sd card" in desc_blob and "project spider" not in desc_blob) else "switch2"
            label = "Switch 1 (OunceVault NX)" if kind == "switch1" else "Switch 2 (OunceVault)"
            return {
                "device_kind": kind,
                "device_label": label,
                "is_dbi": False,
                "is_ouncevault": True,
            }
        return {
            "device_kind": "generic",
            "device_label": "Switch (Generic MTP)",
            "is_dbi": False,
            "is_ouncevault": False,
        }
    if device_info is not None and not is_ov_id:
        # DeviceInfo present without OunceVault markers and without storages yet:
        # preserve Switch 2 default label if generic Nintendo Switch, or generic MTP otherwise.
        if "nintendo" in blob or "switch" in blob:
            return {
                "device_kind": "switch2",
                "device_label": "Switch 2 (OunceVault)",
                "is_dbi": False,
                "is_ouncevault": False,
            }
        return {
            "device_kind": "generic",
            "device_label": "Switch (Generic MTP)",
            "is_dbi": False,
            "is_ouncevault": False,
        }
    return {
        "device_kind": "switch2",
        "device_label": "Switch 2 (OunceVault)",
        "is_dbi": False,
        "is_ouncevault": True,
    }


def open_ouncevault_transport(auto_kill_ptp: bool = True) -> PyUsbBulkTransport:
    """Locate OunceVault USB device and claim its MTP Bulk interface."""
    try:
        import usb.core
        import usb.util
    except ImportError as exc:
        raise MtpError(
            "Библиотека pyusb не установлена. Запустите Start OunceVault MTP.command или pip install pyusb."
        ) from exc

    backend = get_pyusb_backend()
    if backend is None:
        raise MtpError(
            "Не найден libusb-1.0. Установите его командой: brew install libusb"
        )

    def _find_device():
        return select_ouncevault_usb_device(
            list(usb.core.find(find_all=True, backend=backend) or []),
            _find_mtp_interface,
        )

    dev = _find_device()
    if dev is None:
        raise MtpDeviceNotFound(
            "Switch (OunceVault MTP) не найден. Откройте вкладку USB (MTP) в OunceVault на Switch 2 или в OunceVault NX на Switch 1 и подключите кабель USB-C."
        )

    last_err = None
    for attempt in range(2):
        try:
            try:
                dev.get_active_configuration()
            except Exception:
                dev.set_configuration()

            intf, ep_in, ep_out = _find_mtp_interface(dev)
            if intf is None:
                raise MtpDeviceNotFound("Найдено USB-устройство, но интерфейс MTP не обнаружен.")

            try:
                if dev.is_kernel_driver_active(intf.bInterfaceNumber):
                    dev.detach_kernel_driver(intf.bInterfaceNumber)
            except (NotImplementedError, usb.core.USBError):
                pass

            usb.util.claim_interface(dev, intf.bInterfaceNumber)
            return PyUsbBulkTransport(dev, intf, ep_in, ep_out)
        except usb.core.USBError as exc:
            last_err = exc
            errno = getattr(exc, "errno", None)
            # macOS EACCES(13) / EBUSY(16) when PTPCamera owns the interface
            if attempt == 0 and auto_kill_ptp and platform.system() == "Darwin":
                release_macos_ptpcamera()
                try:
                    usb.util.dispose_resources(dev)
                except Exception:
                    pass
                dev = _find_device()
                if dev is None:
                    break
                continue
            if errno in (13, 16) or "access" in str(exc).lower() or "busy" in str(exc).lower():
                raise MtpUsbBusyError(
                    "USB-интерфейс занят процессом macOS (PTPCamera). Нажмите «Освободить USB (PTPCamera)» и попробуйте снова."
                ) from exc
            raise MtpError(f"Ошибка USB: {exc}") from exc

    raise MtpUsbBusyError(
        f"Не удалось захватить USB-интерфейс OunceVault: {last_err}"
    )


# ---------------------------------------------------------------------------
# MTP Client (exact OunceVault / libhaze dialect)
# ---------------------------------------------------------------------------
class MtpClient:
    def __init__(
        self,
        transport: Optional[BulkTransport] = None,
        chunk_size: int = DEFAULT_CHUNK_SIZE,
    ):
        self.transport: Optional[BulkTransport] = transport
        self.chunk_size = max(512, (chunk_size // 1024) * 1024)
        self._trans_id = 0
        self.session_open = False
        self._lock = threading.RLock()
        self.device_info: Optional[DeviceInfo] = None
        self._last_storages: List[StorageInfo] = []

    @property
    def connected(self) -> bool:
        return self.transport is not None and self.session_open

    def _next_trans_id(self) -> int:
        self._trans_id = (self._trans_id + 1) & 0xFFFFFFFF
        if self._trans_id == 0:
            self._trans_id = 1
        return self._trans_id

    def connect(self, auto_kill_ptp: bool = True) -> DeviceInfo:
        with self._lock:
            if self.transport is None:
                self.transport = open_ouncevault_transport(auto_kill_ptp=auto_kill_ptp)
            self._trans_id = 0
            try:
                self.open_session(1)
            except MtpProtocolError as exc:
                if exc.response_code != RESP_SESSION_ALREADY_OPEN:
                    self.close()
                    raise
                self.session_open = True
            except Exception:
                self.close()
                raise
            self.device_info = self.get_device_info()
            return self.device_info

    def close(self) -> None:
        with self._lock:
            if self.transport is not None and self.session_open:
                try:
                    self.close_session()
                except Exception:
                    pass
            self.session_open = False
            if self.transport is not None:
                try:
                    self.transport.close()
                except Exception:
                    pass
                self.transport = None
            self.device_info = None
            self._last_storages = []

    # ---- Low-level Bulk framing ----
    def _send_bulk_out(self, payload: bytes, timeout_ms: int = DEFAULT_TIMEOUT_MS) -> None:
        """Write a complete Bulk OUT container + ZLP if multiple of wMaxPacketSize."""
        assert self.transport is not None
        total = len(payload)
        sent = 0
        while sent < total:
            end = min(total, sent + self.chunk_size)
            self.transport.write(payload[sent:end], timeout_ms=timeout_ms)
            sent = end
        # Per libhaze PtpDataParser::Flush(), a transfer ending on wMaxPacketSize boundary
        # requires a ZLP so the Switch USB controller completes the packet and sets m_eot.
        if total > 0 and (total % self.transport.wMaxPacketSize) == 0:
            self.transport.write(b"", timeout_ms=timeout_ms)

    def _send_command(
        self,
        code: int,
        params: Tuple[int, ...] = (),
        timeout_ms: int = DEFAULT_TIMEOUT_MS,
    ) -> int:
        trans_id = self._next_trans_id()
        body = b"".join(struct.pack("<I", p & 0xFFFFFFFF) for p in params)
        pkt = pack_container_header(BULK_HEADER_LEN + len(body), CONTAINER_COMMAND, code, trans_id) + body
        self._send_bulk_out(pkt, timeout_ms=timeout_ms)
        return trans_id

    def _read_packet_skip_zlp(self, max_size: int, timeout_ms: int = DEFAULT_TIMEOUT_MS) -> bytes:
        assert self.transport is not None
        for _ in range(3):
            pkt = self.transport.read(max_size, timeout_ms=timeout_ms)
            if len(pkt) > 0:
                return pkt
        raise MtpProtocolError("Неожиданный пустой USB-пакет (ZLP) вместо заголовка контейнера")

    def _read_container(
        self,
        expected_type: Optional[int] = None,
        timeout_ms: int = DEFAULT_TIMEOUT_MS,
    ) -> Tuple[int, int, int, bytes]:
        """Read a full in-memory MTP container (Data or Response) and consume trailing ZLP if any."""
        assert self.transport is not None
        first = self._read_packet_skip_zlp(self.chunk_size, timeout_ms=timeout_ms)
        length, ctype, code, trans_id = unpack_container_header(first)
        if expected_type is not None and ctype != expected_type:
            raise MtpProtocolError(
                f"Ожидался контейнер типа {expected_type}, получен {ctype} (code=0x{code:04X})",
                response_code=code if ctype == CONTAINER_RESPONSE else None,
            )
        chunks = [first[BULK_HEADER_LEN:]]
        received = len(first)
        if length != SIZE_32BIT_SENTINEL:
            while received < length:
                need = min(self.chunk_size, length - received)
                part = self.transport.read(need, timeout_ms=timeout_ms)
                if not part:
                    break
                chunks.append(part)
                received += len(part)
        else:
            # Unknown length: read until short packet or ZLP
            while len(first) == self.chunk_size:
                part = self.transport.read(self.chunk_size, timeout_ms=timeout_ms)
                if not part:
                    break
                chunks.append(part)
                received += len(part)
                if len(part) < self.chunk_size:
                    break
        return ctype, code, trans_id, b"".join(chunks)

    def _read_response(self, expected_trans_id: int, timeout_ms: int = DEFAULT_TIMEOUT_MS) -> Tuple[int, List[int]]:
        ctype, code, trans_id, payload = self._read_container(CONTAINER_RESPONSE, timeout_ms=timeout_ms)
        if trans_id != expected_trans_id:
            raise MtpProtocolError(
                f"Несовпадение trans_id: ожидался {expected_trans_id}, получен {trans_id}",
                response_code=code,
            )
        params = []
        for off in range(0, len(payload) - (len(payload) % 4), 4):
            params.append(struct.unpack_from("<I", payload, off)[0])
        if code != RESP_OK:
            raise MtpProtocolError(f"MTP ошибка 0x{code:04X}", response_code=code)
        return code, params

    def _transact_no_data(
        self, code: int, params: Tuple[int, ...] = (), timeout_ms: int = DEFAULT_TIMEOUT_MS
    ) -> List[int]:
        trans_id = self._send_command(code, params, timeout_ms=timeout_ms)
        _, resp_params = self._read_response(trans_id, timeout_ms=timeout_ms)
        return resp_params

    def _transact_data_in(
        self, code: int, params: Tuple[int, ...] = (), timeout_ms: int = DEFAULT_TIMEOUT_MS
    ) -> Tuple[bytes, List[int]]:
        trans_id = self._send_command(code, params, timeout_ms=timeout_ms)
        first = self._read_packet_skip_zlp(self.chunk_size, timeout_ms=timeout_ms)
        length, ctype, rcode, rtid = unpack_container_header(first)
        if ctype == CONTAINER_RESPONSE:
            # Responder skipped Data phase and returned an error Response directly
            if rcode != RESP_OK:
                raise MtpProtocolError(f"MTP ошибка 0x{rcode:04X}", response_code=rcode)
            return b"", []
        if ctype != CONTAINER_DATA:
            raise MtpProtocolError(f"Ожидался Data-контейнер, получен тип {ctype}")
        chunks = [first[BULK_HEADER_LEN:]]
        received = len(first)
        if length != SIZE_32BIT_SENTINEL:
            while received < length:
                need = min(self.chunk_size, length - received)
                part = self.transport.read(need, timeout_ms=timeout_ms)
                if not part:
                    break
                chunks.append(part)
                received += len(part)
        data = b"".join(chunks)
        _, resp_params = self._read_response(trans_id, timeout_ms=timeout_ms)
        return data, resp_params

    def _transact_data_out(
        self, code: int, params: Tuple[int, ...], data: bytes, timeout_ms: int = DEFAULT_TIMEOUT_MS
    ) -> List[int]:
        trans_id = self._send_command(code, params, timeout_ms=timeout_ms)
        total_len = BULK_HEADER_LEN + len(data)
        hdr = pack_container_header(
            total_len if total_len < SIZE_32BIT_SENTINEL else SIZE_32BIT_SENTINEL,
            CONTAINER_DATA,
            code,
            trans_id,
        )
        self._send_bulk_out(hdr + data, timeout_ms=timeout_ms)
        _, resp_params = self._read_response(trans_id, timeout_ms=timeout_ms)
        return resp_params

    # ---- High-level MTP Operations ----
    def open_session(self, session_id: int = 1) -> None:
        with self._lock:
            self._transact_no_data(OP_OPEN_SESSION, (session_id,))
            self.session_open = True

    def close_session(self) -> None:
        with self._lock:
            try:
                self._transact_no_data(OP_CLOSE_SESSION)
            finally:
                self.session_open = False

    def get_device_info(self) -> DeviceInfo:
        with self._lock:
            data, _ = self._transact_data_in(OP_GET_DEVICE_INFO)
            off = 0
            # std_ver(u16), vendor_ext_id(u32), vendor_ext_ver(u16)
            off += 8
            _ext_desc, off = decode_ptp_string(data, off)
            off += 2  # functional_mode(u16)
            ops, off = decode_u16_array(data, off)
            _events, off = decode_u16_array(data, off)
            _dev_props, off = decode_u16_array(data, off)
            _cap_fmts, off = decode_u16_array(data, off)
            _play_fmts, off = decode_u16_array(data, off)
            manufacturer, off = decode_ptp_string(data, off)
            model, off = decode_ptp_string(data, off)
            version, off = decode_ptp_string(data, off)
            serial, off = decode_ptp_string(data, off)
            return DeviceInfo(
                manufacturer=manufacturer,
                model=model,
                version=version,
                serial=serial,
                operations=ops,
            )

    def get_storage_ids(self) -> List[int]:
        with self._lock:
            data, _ = self._transact_data_in(OP_GET_STORAGE_IDS)
            ids, _ = decode_u32_array(data, 0)
            return ids

    def get_storage_info(self, storage_id: int) -> StorageInfo:
        with self._lock:
            data, _ = self._transact_data_in(OP_GET_STORAGE_INFO, (storage_id,))
            st_type, fs_type, access_cap, max_cap, free_bytes, _free_imgs = struct.unpack_from(
                "<HHHQQI", data, 0
            )
            off = 26
            desc, off = decode_ptp_string(data, off)
            vol, off = decode_ptp_string(data, off)
            return StorageInfo(
                storage_id=storage_id,
                description=desc or f"Storage 0x{storage_id:08X}",
                volume_label=vol,
                max_capacity=max_cap,
                free_space=free_bytes,
                storage_type=st_type,
                filesystem_type=fs_type,
                access_capability=access_cap,
            )

    def get_storages(self) -> List[StorageInfo]:
        with self._lock:
            storages = [self.get_storage_info(sid) for sid in self.get_storage_ids()]
            self._last_storages = list(storages)
            return storages

    def get_object_handles(
        self, storage_id: int, parent_handle: int = ROOT_PARENT, format_code: int = 0
    ) -> List[int]:
        with self._lock:
            data, _ = self._transact_data_in(
                OP_GET_OBJECT_HANDLES, (storage_id, format_code, parent_handle)
            )
            handles, _ = decode_u32_array(data, 0)
            return handles

    def get_object_size_64(self, handle: int) -> int:
        with self._lock:
            data, _ = self._transact_data_in(OP_MTP_GET_OBJECT_PROP_VALUE, (handle, PROP_OBJECT_SIZE))
            if len(data) < 8:
                raise MtpProtocolError(f"Short ObjectSize property: {len(data)} bytes")
            return struct.unpack_from("<Q", data, 0)[0]

    def get_object_info(self, handle: int) -> ObjectEntry:
        with self._lock:
            data, _ = self._transact_data_in(OP_GET_OBJECT_INFO, (handle,))
            (
                storage_id,
                obj_format,
                _prot_status,
                comp_size,
                _thumb_fmt,
                _thumb_sz,
                _thumb_w,
                _thumb_h,
                _img_w,
                _img_h,
                _img_d,
                parent_obj,
                assoc_type,
                _assoc_desc,
                _seq_num,
            ) = struct.unpack_from("<IHHIHIIIIIIIHII", data, 0)
            off = 52
            filename, _ = decode_ptp_string(data, off)
            is_folder = (obj_format == FMT_ASSOCIATION) or (assoc_type == ASSOC_GENERIC_FOLDER)
            size = comp_size
            if not is_folder and comp_size == SIZE_32BIT_SENTINEL:
                try:
                    size = self.get_object_size_64(handle)
                except Exception:
                    pass
            return ObjectEntry(
                handle=handle,
                storage_id=storage_id,
                parent_handle=parent_obj,
                name=filename,
                size=0 if is_folder else size,
                is_folder=is_folder,
                object_format=obj_format,
            )

    def list_dir(self, storage_id: int, parent_handle: int = ROOT_PARENT) -> List[ObjectEntry]:
        with self._lock:
            handles = self.get_object_handles(storage_id, parent_handle)
            entries = [self.get_object_info(h) for h in handles]
            entries.sort(key=lambda e: (not e.is_folder, e.name.lower()))
            return entries

    def create_folder(self, storage_id: int, parent_handle: int, name: str) -> int:
        with self._lock:
            name = sanitized_mtp_name(name, is_dir=True)
            obj_info = (
                struct.pack(
                    "<IHHIHIIIIIIIHII",
                    storage_id,
                    FMT_ASSOCIATION,
                    0,  # protection_status
                    0,  # compressed_size
                    0,  # thumb_format
                    0,  # thumb_compressed_size
                    0,  # thumb_width
                    0,  # thumb_height
                    0,  # image_width
                    0,  # image_height
                    0,  # image_depth
                    0 if parent_handle == ROOT_PARENT else parent_handle,
                    ASSOC_GENERIC_FOLDER,
                    0,  # association_desc
                    0,  # sequence_number
                )
                + encode_ptp_string(name)
                + encode_ptp_string("")  # capture_date
                + encode_ptp_string("")  # modification_date
                + encode_ptp_string("")  # keywords
            )
            resp_params = self._transact_data_out(
                OP_SEND_OBJECT_INFO, (storage_id, parent_handle), obj_info
            )
            if len(resp_params) < 3:
                raise MtpProtocolError("SendObjectInfo не вернул handle новой папки")
            return resp_params[2]

    def delete_object(self, handle: int) -> None:
        with self._lock:
            self._transact_no_data(OP_DELETE_OBJECT, (handle,))

    def supports_move(self) -> bool:
        return self.supports_op(OP_MOVE_OBJECT)

    def move_object(self, object_id: int, target_storage_id: int, target_parent_id: int) -> None:
        """Instant server-side move (MTP MoveObject 0x1019) inside one storage.

        target_parent_id may be ROOT_PARENT (0xFFFFFFFF) or 0 for the storage root.
        """
        with self._lock:
            if not self.supports_move():
                raise MtpError(MOVE_UNSUPPORTED_MSG)
            try:
                self._transact_no_data(
                    OP_MOVE_OBJECT,
                    (int(object_id) & 0xFFFFFFFF, int(target_storage_id) & 0xFFFFFFFF, int(target_parent_id) & 0xFFFFFFFF),
                )
            except MtpProtocolError as exc:
                code = exc.response_code
                if code == RESP_OPERATION_NOT_SUPPORTED:
                    raise MtpError(MOVE_UNSUPPORTED_MSG) from exc
                if code == RESP_INVALID_PARAMETER:
                    raise MtpError("В папке назначения уже есть файл или папка с таким именем") from exc
                if code == RESP_ACCESS_DENIED:
                    raise MtpError("Перемещение невозможно: нельзя переместить папку в саму себя или в её подпапку, либо хранилище не поддерживает перемещение") from exc
                if code == RESP_INVALID_PARENT_OBJECT:
                    raise MtpError("Папка назначения не найдена или недоступна") from exc
                if code == RESP_INVALID_OBJECT_HANDLE:
                    raise MtpError("Объект не найден на Switch 2 — обновите список") from exc
                if code == RESP_INVALID_STORAGE_ID:
                    raise MtpError("Хранилище назначения не найдено") from exc
                raise

    def rename_object(self, handle: int, new_name: str) -> None:
        with self._lock:
            new_name = sanitized_mtp_name(new_name)
            self._transact_data_out(
                OP_MTP_SET_OBJECT_PROP_VALUE,
                (handle, PROP_OBJECT_FILE_NAME),
                encode_ptp_string(new_name),
            )

    def _send_object_prop_list(
        self, storage_id: int, parent_handle: int, filename: str, total_size: int
    ) -> int:
        base = filename[:-len(MTP_PARTIAL_SUFFIX)] if filename and filename.endswith(MTP_PARTIAL_SUFFIX) else ""
        if base and base == sanitize_mtp_filename(base):
            # Internal resumable upload: preserve the complete final filename (<= 200 bytes).
            pass
        else:
            filename = sanitized_mtp_name(filename)
        size_msb = (total_size >> 32) & 0xFFFFFFFF
        size_lsb = total_size & 0xFFFFFFFF
        # 2 properties: ObjectFileName (String) + ObjectSize (U64)
        prop_payload = (
            struct.pack("<I", 2)
            + struct.pack("<IHH", 0, PROP_OBJECT_FILE_NAME, DTYPE_STRING)
            + encode_ptp_string(filename)
            + struct.pack("<IHHQ", 0, PROP_OBJECT_SIZE, DTYPE_U64, total_size)
        )
        resp_params = self._transact_data_out(
            OP_MTP_SEND_OBJECT_PROP_LIST,
            (storage_id, parent_handle, FMT_UNDEFINED, size_msb, size_lsb),
            prop_payload,
        )
        if len(resp_params) < 3:
            raise MtpProtocolError("SendObjectPropList не вернул handle объекта")
        return resp_params[2]

    def _send_object_info_file(
        self, storage_id: int, parent_handle: int, filename: str, total_size: int
    ) -> int:
        filename = sanitized_mtp_name(filename)
        size32 = SIZE_32BIT_SENTINEL if total_size >= SIZE_32BIT_SENTINEL else total_size
        obj_info = (
            struct.pack(
                "<IHHIHIIIIIIIHII",
                storage_id,
                FMT_UNDEFINED,
                0,
                size32,
                0, 0, 0, 0, 0, 0, 0,
                0 if parent_handle == ROOT_PARENT else parent_handle,
                ASSOC_UNDEFINED,
                0,
                0,
            )
            + encode_ptp_string(filename)
            + encode_ptp_string("")
            + encode_ptp_string("")
            + encode_ptp_string("")
        )
        resp_params = self._transact_data_out(
            OP_SEND_OBJECT_INFO, (storage_id, parent_handle), obj_info
        )
        if len(resp_params) < 3:
            raise MtpProtocolError("SendObjectInfo не вернул handle объекта")
        return resp_params[2]

    def send_stream(
        self,
        storage_id: int,
        parent_handle: int,
        filename: str,
        stream: BinaryIO,
        total_size: int,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        use_prop_list: Optional[bool] = None,
    ) -> int:
        """
        Stream any file (including >4 GiB / 25+ GiB) directly over USB Bulk OUT.

        Protocol guarantees for OunceVault (libhaze):
          1. Announces exact 64-bit size via SendObjectPropList (0x9808) so OunceVault
             sets FsCreateOption_BigFile for >= 0xFFFF0000 and creates size=0 instantly.
          2. SendObject (0x100D) Data container uses length = 0xFFFFFFFF whenever
             (12 + total_size) >= 0xFFFFFFFF.
          3. Prepends the 12-byte Data header to the FIRST chunk so the header is NEVER
             sent as a standalone 12-byte short packet (which would prematurely trigger
             m_eot in libhaze's PtpDataParser::Flush!).
          4. Every intermediate Bulk OUT write is exact self.chunk_size (4 MiB, aligned
             to both 512 and 1024). Only the final chunk may be shorter.
          5. If (12 + total_size) % wMaxPacketSize == 0, sends a trailing 0-byte ZLP.
        """
        filename = sanitized_mtp_name(filename)
        with self._lock:
            assert self.transport is not None
            if self._should_use_prop_list(total_size, use_prop_list):
                handle = self._send_object_prop_list(storage_id, parent_handle, filename, total_size)
            else:
                handle = self._send_object_info_file(storage_id, parent_handle, filename, total_size)

            trans_id = self._send_command(OP_SEND_OBJECT, (), timeout_ms=TRANSFER_TIMEOUT_MS)

            total_wire = BULK_HEADER_LEN + total_size
            hdr_len = total_wire if total_wire < SIZE_32BIT_SENTINEL else SIZE_32BIT_SENTINEL
            header = pack_container_header(hdr_len, CONTAINER_DATA, OP_SEND_OBJECT, trans_id)

            bytes_sent = 0
            start_t = time.monotonic()
            last_cb_t = 0.0

            # First USB write carries the 12-byte header + up to (chunk_size - 12) file bytes
            first_file_cap = self.chunk_size - BULK_HEADER_LEN
            first_data = stream.read(min(first_file_cap, total_size)) if total_size > 0 else b""
            first_pkt = header + first_data
            self.transport.write(first_pkt, timeout_ms=TRANSFER_TIMEOUT_MS)
            bytes_sent += len(first_data)

            if progress_cb:
                elapsed = max(1e-6, time.monotonic() - start_t)
                mbps = (bytes_sent / (1024 * 1024)) / elapsed
                eta = (total_size - bytes_sent) / (bytes_sent / elapsed) if bytes_sent > 0 else 0.0
                progress_cb(bytes_sent, total_size, mbps, eta)
                last_cb_t = time.monotonic()

            # Stream remaining file bytes in exact chunk_size (4 MiB) USB Bulk writes
            while bytes_sent < total_size:
                if cancel_event is not None and cancel_event.is_set():
                    # End the USB transfer cleanly with a short/ZLP packet if needed and abort
                    try:
                        if ((BULK_HEADER_LEN + bytes_sent) % self.transport.wMaxPacketSize) == 0:
                            self.transport.write(b"", timeout_ms=3000)
                        self._read_response(trans_id, timeout_ms=5000)
                    except Exception:
                        pass
                    try:
                        self.delete_object(handle)
                    except Exception:
                        pass
                    raise MtpCancelled("Передача отменена пользователем")

                want = min(self.chunk_size, total_size - bytes_sent)
                chunk = stream.read(want)
                if not chunk:
                    raise MtpError(
                        f"Неожиданный конец файла (отправлено {bytes_sent} из {total_size} байт)"
                    )
                self.transport.write(chunk, timeout_ms=TRANSFER_TIMEOUT_MS)
                bytes_sent += len(chunk)

                now = time.monotonic()
                if progress_cb and (now - last_cb_t >= 0.1 or bytes_sent == total_size):
                    elapsed = max(1e-6, now - start_t)
                    bps = bytes_sent / elapsed
                    mbps = bps / (1024 * 1024)
                    eta = (total_size - bytes_sent) / bps if bps > 0 else 0.0
                    progress_cb(bytes_sent, total_size, mbps, eta)
                    last_cb_t = now

            # Exact packet-boundary ZLP rule
            if (total_wire % self.transport.wMaxPacketSize) == 0:
                self.transport.write(b"", timeout_ms=TRANSFER_TIMEOUT_MS)

            # The responder closes the file before answering SendObject. For the Direct NUP
            # stream storage, CloseFile waits for the HOME install to finish, which can take
            # many minutes for a large game, so allow a long wait for this final response.
            self._read_response(trans_id, timeout_ms=SEND_OBJECT_RESPONSE_TIMEOUT_MS)
            return handle

    def classify_device(self, storages: Optional[List[StorageInfo]] = None) -> dict:
        prod = str(getattr(self.transport, "usb_product", "") or "") if self.transport else ""
        sts = self._last_storages if storages is None else storages
        return classify_ouncevault_console(self.device_info, sts, prod)

    def is_dbi_device(self) -> bool:
        return bool(self.classify_device().get("is_dbi"))

    def is_ouncevault_device(self) -> bool:
        if self.is_dbi_device():
            return False
        model = str(getattr(self.device_info, "model", "") or "").lower() if self.device_info else ""
        mfr = str(getattr(self.device_info, "manufacturer", "") or "").lower() if self.device_info else ""
        prod = str(getattr(self.transport, "usb_product", "") or "").lower() if self.transport else ""
        if ("ouncevault" in model) or ("ouncevault" in mfr) or ("ouncevault" in prod):
            return True
        if self.supports_op(OP_OV_GET_OBJECT_SHA256):
            return True
        if _has_ouncevault_storage_markers(self._last_storages):
            return True
        return False

    def _is_non_ouncevault_responder(self) -> bool:
        if self.is_dbi_device():
            return True
        if self.device_info is None and not self._last_storages:
            return False
        return not self.is_ouncevault_device()

    def _should_use_prop_list(self, total_size: int, use_prop_list: Optional[bool] = None) -> bool:
        if use_prop_list is False:
            return False
        if self._is_non_ouncevault_responder():
            # On DBI and other non-OunceVault MTP responders: always use plain SendObjectInfo (0x100C)
            # + SendObject (0x100D). Only use SendObjectPropList (0x9808) if >= 4 GiB AND 0x9808 is
            # explicitly advertised in operations_supported.
            return bool(total_size >= SIZE_32BIT_SENTINEL and self.supports_op(OP_MTP_SEND_OBJECT_PROP_LIST))
        return True if use_prop_list is None else bool(use_prop_list)

    def send_folder_turbo(
        self,
        storage_id: int,
        parent_handle: int,
        local_dir: str,
        *,
        root_folder_name: Optional[str] = None,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        plan: Optional[TurboFolderPlan] = None,
        stream_chunk_size: int = 1024 * 1024,
    ) -> Dict[str, Any]:
        """Stream an entire folder as a single uncompressed OVPK1 MTP object."""
        if plan is None:
            plan = plan_turbo_folder(local_dir, root_folder_name=root_folder_name)
        stream = _ChunkIteratorStream(iter_turbo_folder_stream(plan, chunk_size=stream_chunk_size))
        handle = self.send_stream(
            storage_id=storage_id,
            parent_handle=parent_handle,
            filename=TURBO_FOLDER_FILENAME,
            stream=stream,  # type: ignore[arg-type]
            total_size=plan.total_stream_bytes,
            progress_cb=progress_cb,
            cancel_event=cancel_event,
            use_prop_list=True,
        )
        return {
            "mode": "turbo",
            "handle": handle,
            "root_name": plan.root_name,
            "total_files": plan.total_files,
            "total_dirs": plan.total_dirs,
            "total_payload_bytes": plan.total_payload_bytes,
            "total_stream_bytes": plan.total_stream_bytes,
        }

    def send_file(
        self,
        storage_id: int,
        parent_handle: int,
        local_path: str,
        remote_name: Optional[str] = None,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        use_prop_list: Optional[bool] = None,
    ) -> int:
        if not os.path.isfile(local_path):
            raise MtpError(f"Файл не найден: {local_path}")
        total_size = os.path.getsize(local_path)
        name = sanitized_mtp_name(remote_name or os.path.basename(local_path))
        with open(local_path, "rb") as f:
            return self.send_stream(
                storage_id=storage_id,
                parent_handle=parent_handle,
                filename=name,
                stream=f,
                total_size=total_size,
                progress_cb=progress_cb,
                cancel_event=cancel_event,
                use_prop_list=use_prop_list,
            )

    def supports_op(self, opcode: int) -> bool:
        if not self.device_info:
            return False
        ops = getattr(self.device_info, "operations", None) or getattr(self.device_info, "operations_supported", None)
        return bool(ops and opcode in ops)

    def supports_resumable(self) -> bool:
        if self._is_non_ouncevault_responder():
            return False
        return self.supports_op(OP_SEND_PARTIAL_OBJECT) and self.supports_op(OP_GET_PARTIAL_OBJECT_64)

    def supports_sha256(self) -> bool:
        return self.supports_op(OP_OV_GET_OBJECT_SHA256)

    def get_object_sha256(self, handle: int, max_len: int = 0) -> Tuple[int, str]:
        """Compute SHA-256 on Switch 2 (max_len == 0 hashes full object). Returns (hashed_size, hex_digest)."""
        with self._lock:
            lo = max_len & 0xFFFFFFFF
            hi = (max_len >> 32) & 0xFFFFFFFF
            data, _ = self._transact_data_in(
                OP_OV_GET_OBJECT_SHA256, (handle, lo, hi), timeout_ms=TRANSFER_TIMEOUT_MS
            )
            if len(data) < 40:
                raise MtpProtocolError(f"Short OvGetObjectSha256 response: {len(data)} bytes")
            hashed_size = struct.unpack_from("<Q", data, 0)[0]
            hex_digest = data[8:40].hex()
            return hashed_size, hex_digest

    def truncate_object(self, handle: int, new_size: int) -> None:
        with self._lock:
            lo = new_size & 0xFFFFFFFF
            hi = (new_size >> 32) & 0xFFFFFFFF
            self._transact_no_data(OP_TRUNCATE_OBJECT, (handle, lo, hi), timeout_ms=TRANSFER_TIMEOUT_MS)

    def get_object_bytes(self, handle: int) -> bytes:
        """Read a small object (e.g. .ov_resume.json) completely into memory."""
        with self._lock:
            data, _ = self._transact_data_in(OP_GET_OBJECT, (handle,), timeout_ms=DEFAULT_TIMEOUT_MS)
            return data

    def get_partial_object_64(
        self,
        handle: int,
        offset: int,
        max_bytes: int,
        out_file: BinaryIO,
        hasher: Optional[Any] = None,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        base_done: int = 0,
        total_size: int = 0,
        start_t: float = 0.0,
    ) -> int:
        """Read up to max_bytes starting at 64-bit offset via Android GetPartialObject64 (0x95C1)."""
        with self._lock:
            assert self.transport is not None
            lo = offset & 0xFFFFFFFF
            hi = (offset >> 32) & 0xFFFFFFFF
            trans_id = self._send_command(
                OP_GET_PARTIAL_OBJECT_64, (handle, lo, hi, max_bytes & 0xFFFFFFFF), timeout_ms=TRANSFER_TIMEOUT_MS
            )
            first = self._read_packet_skip_zlp(self.chunk_size, timeout_ms=TRANSFER_TIMEOUT_MS)
            hdr_len, ctype, rcode, _rtid = unpack_container_header(first)
            if ctype == CONTAINER_RESPONSE:
                raise MtpProtocolError(f"GetPartialObject64 ошибка 0x{rcode:04X}", response_code=rcode)
            if ctype != CONTAINER_DATA:
                raise MtpProtocolError(f"Ожидался Data-контейнер для GetPartialObject64, получен {ctype}")

            wire_len = max_bytes
            if hdr_len != SIZE_32BIT_SENTINEL and hdr_len >= BULK_HEADER_LEN:
                wire_len = hdr_len - BULK_HEADER_LEN

            received = 0
            last_cb_t = 0.0
            t0 = start_t or time.monotonic()

            initial_payload = first[BULK_HEADER_LEN:]
            if initial_payload and wire_len > 0:
                take = initial_payload[: min(len(initial_payload), wire_len)]
                out_file.write(take)
                if hasher is not None:
                    hasher.update(take)
                received += len(take)

            while received < wire_len:
                if cancel_event is not None and cancel_event.is_set():
                    raise MtpCancelled("Скачивание отменено пользователем")
                want = min(self.chunk_size, wire_len - received)
                chunk = self.transport.read(want, timeout_ms=TRANSFER_TIMEOUT_MS)
                if not chunk:
                    break
                out_file.write(chunk)
                if hasher is not None:
                    hasher.update(chunk)
                received += len(chunk)
                now = time.monotonic()
                if progress_cb and (now - last_cb_t >= 0.1 or received == wire_len):
                    done = base_done + received
                    tot = total_size or done
                    elapsed = max(1e-6, now - t0)
                    bps = max(1.0, (done - base_done) / elapsed) if done > base_done else 1.0
                    # Use overall session rate when available
                    mbps = (done / (1024 * 1024)) / elapsed if elapsed > 0 else 0.0
                    eta = max(0.0, (tot - done) / (done / elapsed)) if done > 0 else 0.0
                    progress_cb(done, tot, mbps, eta)
                    last_cb_t = now

            if progress_cb and received == wire_len:
                now = time.monotonic()
                done = base_done + received
                tot = total_size or done
                elapsed = max(1e-6, now - t0)
                mbps = (done / (1024 * 1024)) / elapsed
                eta = max(0.0, (tot - done) / (done / elapsed)) if done > 0 else 0.0
                progress_cb(done, tot, mbps, eta)

            self._read_response(trans_id, timeout_ms=TRANSFER_TIMEOUT_MS)
            return received

    def send_partial_object(
        self,
        handle: int,
        offset: int,
        stream: BinaryIO,
        length: int,
        hasher: Optional[Any] = None,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        base_done: int = 0,
        total_size: int = 0,
        start_t: float = 0.0,
        session_base: int = 0,
        response_timeout_ms: int = TRANSFER_TIMEOUT_MS,
    ) -> int:
        """Write length bytes at 64-bit offset via Android SendPartialObject (0x95C2)."""
        with self._lock:
            assert self.transport is not None
            lo = offset & 0xFFFFFFFF
            hi = (offset >> 32) & 0xFFFFFFFF
            trans_id = self._send_command(
                OP_SEND_PARTIAL_OBJECT, (handle, lo, hi, length & 0xFFFFFFFF), timeout_ms=TRANSFER_TIMEOUT_MS
            )

            total_wire = BULK_HEADER_LEN + length
            hdr_len = total_wire if total_wire < SIZE_32BIT_SENTINEL else SIZE_32BIT_SENTINEL
            header = pack_container_header(hdr_len, CONTAINER_DATA, OP_SEND_PARTIAL_OBJECT, trans_id)

            bytes_sent = 0
            t0 = start_t or time.monotonic()
            last_cb_t = 0.0

            first_cap = self.chunk_size - BULK_HEADER_LEN
            first_data = stream.read(min(first_cap, length)) if length > 0 else b""
            if len(first_data) < min(first_cap, length):
                raise MtpError(f"Преждевременный конец файла при отправке чанка ({len(first_data)} байт)")
            self.transport.write(header + first_data, timeout_ms=TRANSFER_TIMEOUT_MS)
            if hasher is not None and first_data:
                hasher.update(first_data)
            bytes_sent += len(first_data)

            while bytes_sent < length:
                if cancel_event is not None and cancel_event.is_set():
                    try:
                        if ((BULK_HEADER_LEN + bytes_sent) % self.transport.wMaxPacketSize) == 0:
                            self.transport.write(b"", timeout_ms=3000)
                        self._read_response(trans_id, timeout_ms=5000)
                    except Exception:
                        pass
                    raise MtpCancelled("Передача отменена пользователем")
                want = min(self.chunk_size, length - bytes_sent)
                chunk = stream.read(want)
                if not chunk:
                    raise MtpError(f"Преждевременный конец файла: отправлено {bytes_sent} из {length} байт")
                self.transport.write(chunk, timeout_ms=TRANSFER_TIMEOUT_MS)
                if hasher is not None:
                    hasher.update(chunk)
                bytes_sent += len(chunk)

                now = time.monotonic()
                if progress_cb and (now - last_cb_t >= 0.1 or bytes_sent == length):
                    done = base_done + bytes_sent
                    tot = total_size or done
                    elapsed = max(1e-6, now - t0)
                    sent_this_session = max(1, done - session_base)
                    bps = sent_this_session / elapsed
                    mbps = bps / (1024 * 1024)
                    eta = max(0.0, (tot - done) / bps) if bps > 0 else 0.0
                    progress_cb(done, tot, mbps, eta)
                    last_cb_t = now

            if (total_wire % self.transport.wMaxPacketSize) == 0:
                self.transport.write(b"", timeout_ms=TRANSFER_TIMEOUT_MS)

            self._read_response(trans_id, timeout_ms=response_timeout_ms)

            if progress_cb:
                now = time.monotonic()
                done = base_done + bytes_sent
                tot = total_size or done
                elapsed = max(1e-6, now - t0)
                sent_this_session = max(1, done - session_base)
                bps = sent_this_session / elapsed
                mbps = bps / (1024 * 1024)
                eta = max(0.0, (tot - done) / bps) if bps > 0 else 0.0
                progress_cb(done, tot, mbps, eta)

            return bytes_sent

    @staticmethod
    def _hash_local_prefix(local_path: str, prefix_len: int) -> Any:
        h = hashlib.sha256()
        if prefix_len <= 0:
            return h
        left = prefix_len
        with open(local_path, "rb") as f:
            while left > 0:
                buf = f.read(min(4 * 1024 * 1024, left))
                if not buf:
                    break
                h.update(buf)
                left -= len(buf)
        return h

    def send_file_resumable(
        self,
        storage_id: int,
        parent_handle: int,
        local_path: str,
        remote_name: Optional[str] = None,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        verify_sha256: bool = True,
        phase_cb: Optional[Callable[[str], None]] = None,
        chunk_size: int = RESUME_CHUNK_SIZE,
    ) -> Dict[str, Any]:
        """
        Resumable 64-bit upload to NAND / SD Card with on-console SHA-256 verification.

        Streams into <name>.ovpart in chunk_size pieces via SendPartialObject (0x95C2).
        On reconnect after cable pull, verifies the existing .ovpart prefix SHA-256 and
        resumes from the exact byte offset. At EOF, verifies full-file SHA-256 on Switch 2
        before atomically renaming <name>.ovpart -> <name>.
        """
        name = sanitized_mtp_name(remote_name or os.path.basename(local_path))
        total_size = os.path.getsize(local_path)

        if self._is_non_ouncevault_responder() or not self.supports_op(OP_SEND_PARTIAL_OBJECT):
            handle = self.send_file(
                storage_id=storage_id,
                parent_handle=parent_handle,
                local_path=local_path,
                remote_name=name,
                progress_cb=progress_cb,
                cancel_event=cancel_event,
            )
            return {
                "handle": handle,
                "name": name,
                "size": total_size,
                "resumed_from": 0,
                "sha256": "",
                "verified": False,
            }

        part_name = name + MTP_PARTIAL_SUFFIX
        entries = self.list_dir(storage_id, parent_handle)
        existing_part = next((e for e in entries if (not e.is_folder) and e.name == part_name), None)
        existing_final = next((e for e in entries if (not e.is_folder) and e.name == name), None)

        offset = 0
        resumed_from = 0
        part_handle: Optional[int] = None
        hasher = hashlib.sha256()

        if existing_part is not None and 0 < existing_part.size <= total_size:
            can_resume = True
            if self.supports_sha256():
                if phase_cb:
                    phase_cb("checking_resume")
                sw_sz, sw_hex = self.get_object_sha256(existing_part.handle, existing_part.size)
                local_h = self._hash_local_prefix(local_path, existing_part.size)
                if sw_sz == existing_part.size and sw_hex == local_h.hexdigest():
                    hasher = local_h
                    offset = existing_part.size
                    resumed_from = existing_part.size
                    part_handle = existing_part.handle
                else:
                    can_resume = False
            else:
                hasher = self._hash_local_prefix(local_path, existing_part.size)
                offset = existing_part.size
                resumed_from = existing_part.size
                part_handle = existing_part.handle

            if not can_resume:
                try:
                    self.delete_object(existing_part.handle)
                except Exception:
                    pass
                existing_part = None
        elif existing_part is not None:
            try:
                self.delete_object(existing_part.handle)
            except Exception:
                pass
            existing_part = None

        if part_handle is None:
            part_handle = self._send_object_prop_list(storage_id, parent_handle, part_name, total_size)

        if phase_cb:
            phase_cb("transferring")

        start_t = time.monotonic()
        if progress_cb:
            progress_cb(offset, total_size, 0.0, 0.0)

        try:
            with open(local_path, "rb") as f:
                if offset > 0:
                    f.seek(offset)
                while offset < total_size:
                    if cancel_event is not None and cancel_event.is_set():
                        raise MtpCancelled("Передача отменена пользователем")
                    want = min(chunk_size, total_size - offset)
                    sent = self.send_partial_object(
                        handle=part_handle,
                        offset=offset,
                        stream=f,
                        length=want,
                        hasher=hasher,
                        progress_cb=progress_cb,
                        cancel_event=cancel_event,
                        base_done=offset,
                        total_size=total_size,
                        start_t=start_t,
                        session_base=resumed_from,
                    )
                    offset += sent
        except MtpCancelled:
            try:
                self.delete_object(part_handle)
            except Exception:
                pass
            raise

        mac_hex = hasher.hexdigest()
        verified = False
        if verify_sha256 and self.supports_sha256():
            if phase_cb:
                phase_cb("verifying")
            sw_sz, sw_hex = self.get_object_sha256(part_handle, 0)
            if sw_sz != total_size or sw_hex != mac_hex:
                raise MtpIntegrityError(
                    f"Ошибка целостности SHA-256 ({name}): контрольная сумма не совпала "
                    f"(Mac: {mac_hex[:12]}…, Switch: {sw_hex[:12]}…, размер {sw_sz}/{total_size})"
                )
            verified = True

        # Replace existing final file only AFTER SHA-256 passed
        if existing_final is not None:
            try:
                self.delete_object(existing_final.handle)
            except Exception:
                pass
        self.rename_object(part_handle, name)

        return {
            "handle": part_handle,
            "name": name,
            "size": total_size,
            "resumed_from": resumed_from,
            "sha256": mac_hex,
            "verified": verified,
        }

    def probe_paused_direct_stream(self, storage_id: int) -> Optional[Dict[str, Any]]:
        """Inspect a Direct NUP storage (3 or 4) for a paused stream (.ov_resume.json)."""
        if self._is_non_ouncevault_responder():
            return None
        try:
            entries = self.list_dir(storage_id, ROOT_PARENT)
        except Exception:
            return None
        entry = next((e for e in entries if (not e.is_folder) and e.name == ".ov_resume.json"), None)
        if entry is None:
            return None
        try:
            raw = self.get_object_bytes(entry.handle)
            info = json.loads(raw.decode("utf-8", errors="replace"))
            if isinstance(info, dict) and info.get("name") and int(info.get("written", 0)) > 0:
                info["storage_id"] = storage_id
                info["resume_handle"] = entry.handle
                return info
        except Exception:
            return None
        return None

    def cancel_paused_direct_stream(self, storage_id: int) -> bool:
        info = self.probe_paused_direct_stream(storage_id)
        if info is None:
            return False
        self.delete_object(int(info["resume_handle"]))
        return True

    def negotiate_stream_preload(
        self,
        storage_id: int,
        local_path: str,
        cancel_event: Optional[threading.Event] = None,
    ) -> Tuple[bool, Optional[Dict[str, Any]]]:
        """
        Ask Switch 2 via .ov_stream_probe.bin which byte ranges it needs preloaded
        for local_path (supports multi-round negotiation for XCI/HFS0, NSZ/XCZ, and NUP).

        Returns (supported, info):
          - (False, None): Switch 2 is an older build without .ov_stream_probe.bin -> fall back locally.
          - (True, None):  Switch 2 confirmed no preload is needed.
          - (True, dict):  Switch 2 returned final preload ranges, packed into OVNUPTR1.
        Raises MtpError if Switch 2 explicitly rejects the file (e.g. corrupted/truncated or TOC > 64 MiB).
        """
        if self._is_non_ouncevault_responder():
            return False, None
        try:
            file_size = os.path.getsize(local_path)
        except OSError:
            return False, None

        filename = os.path.basename(local_path)
        probe_slices: List[Tuple[int, bytes]] = []
        seen_ranges = set()

        with open(local_path, "rb") as f:
            init_len = min(file_size, 64 * 1024)
            if init_len > 0:
                f.seek(0)
                head = f.read(init_len)
                if head:
                    probe_slices.append((0, head))
                    seen_ranges.add((0, len(head)))

            for round_idx in range(8):
                if cancel_event is not None and cancel_event.is_set():
                    raise MtpCancelled("Передача отменена пользователем")
                req = _pack_probe_request(filename, file_size, probe_slices)
                try:
                    handle = self.send_stream(
                        storage_id=storage_id,
                        parent_handle=ROOT_PARENT,
                        filename=STREAM_PROBE_FILENAME,
                        stream=io.BytesIO(req),
                        total_size=len(req),
                        cancel_event=cancel_event,
                    )
                except MtpCancelled:
                    raise
                except MtpError:
                    if round_idx == 0:
                        return False, None
                    raise

                try:
                    rsp_bytes = self.get_object_bytes(handle)
                except MtpError:
                    if round_idx == 0:
                        return False, None
                    raise
                finally:
                    try:
                        self.delete_object(handle)
                    except Exception:
                        pass

                if not rsp_bytes or not rsp_bytes.startswith(STREAM_PROBE_RSP_MAGIC):
                    if round_idx == 0:
                        return False, None
                    raise MtpError("Некорректный ответ .ov_stream_probe.bin от Switch 2")

                status, msg, ranges = _unpack_probe_response(rsp_bytes)
                if status == STREAM_PROBE_DONE_NO_PRELOAD:
                    return True, None
                if status == STREAM_PROBE_ERROR:
                    raise MtpError(msg or f"Switch 2 отклонил файл {filename}")
                if status == STREAM_PROBE_NEED_MORE:
                    added = False
                    for r_off, r_len in ranges:
                        if r_len <= 0 or r_off >= file_size:
                            continue
                        r_len = min(r_len, file_size - r_off)
                        key = (r_off, r_len)
                        if key in seen_ranges:
                            continue
                        f.seek(r_off)
                        chunk = f.read(r_len)
                        if chunk:
                            probe_slices.append((r_off, chunk))
                            seen_ranges.add(key)
                            added = True
                    if not added:
                        return False, None
                    continue
                if status == STREAM_PROBE_DONE_PRELOAD:
                    raw_slices: List[Tuple[int, bytes]] = []
                    for r_off, r_len in ranges:
                        if r_len <= 0 or r_off >= file_size:
                            continue
                        r_len = min(r_len, file_size - r_off)
                        f.seek(r_off)
                        data = f.read(r_len)
                        if len(data) == r_len:
                            raw_slices.append((r_off, data))
                    merged = _merge_slices(raw_slices)
                    if not merged:
                        return True, None
                    payload = _pack_ovnuptr1(file_size, merged)
                    return True, {
                        "file_size": file_size,
                        "slice_count": len(merged),
                        "total_slice_bytes": sum(len(d) for _, d in merged),
                        "negotiated_by": "switch",
                        "payload": payload,
                    }
                return False, None
        return False, None

    def preseed_nup_trailer(
        self,
        storage_id: int,
        local_path: str,
        cancel_event: Optional[threading.Event] = None,
        threshold: int = NUP_TRAILER_THRESHOLD,
    ) -> Optional[Dict[str, Any]]:
        """
        Determine and pre-upload preload ranges as .ov_nup_trailer.bin on Direct Game Install storage.
        Prefers Switch-driven negotiation (.ov_stream_probe.bin) and falls back to local Python
        inspection when connected to an older OunceVault build.
        """
        supported, info = self.negotiate_stream_preload(storage_id, local_path, cancel_event=cancel_event)
        if not supported:
            info = inspect_sw1_preload(local_path) if is_sw1_stream_name(local_path) else inspect_nup_trailer(local_path, threshold=threshold)
        if info is None:
            return None
        payload: bytes = info["payload"]
        try:
            self.send_stream(
                storage_id=storage_id,
                parent_handle=ROOT_PARENT,
                filename=NUP_TRAILER_FILENAME,
                stream=io.BytesIO(payload),
                total_size=len(payload),
                cancel_event=cancel_event,
            )
        except MtpCancelled:
            raise
        except MtpError as exc:
            raise MtpError(
                "Этот .nup хранит оглавление в конце файла (как Indiana Jones). "
                "Для прямой установки по USB обновите OunceVault_v2b.nro на Switch 2 "
                f"до новой версии (или скопируйте .nup на SD-карту). ({exc})"
            ) from exc
        return info

    def send_direct_nup_resumable(
        self,
        storage_id: int,
        local_path: str,
        remote_name: Optional[str] = None,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        verify_sha256: bool = True,
        phase_cb: Optional[Callable[[str], None]] = None,
        chunk_size: int = RESUME_CHUNK_SIZE,
    ) -> Dict[str, Any]:
        """
        Resumable Direct USB-C NUP streaming to HOME (NAND or SD Card) with SHA-256 verification.

        Streams in chunk_size SendPartialObject pieces so a cable disconnect pauses the Switch 2
        HomePrebuild stream instead of losing gigabytes of progress. On reconnect, verifies the
        prefix SHA-256 from .ov_resume.json and continues from the exact byte offset.
        """
        name = sanitized_mtp_name(remote_name or os.path.basename(local_path))
        total_size = os.path.getsize(local_path)

        if self._is_non_ouncevault_responder():
            if name.lower().endswith(".nup"):
                raise MtpError(
                    "DBI (Switch 1) не поддерживает файлы .nup (Switch 2). Используйте .nsp, .nsz, .xci или .xcz."
                )
            handle = self.send_file(
                storage_id=storage_id,
                parent_handle=ROOT_PARENT,
                local_path=local_path,
                remote_name=name,
                progress_cb=progress_cb,
                cancel_event=cancel_event,
            )
            return {
                "handle": handle,
                "name": name,
                "size": total_size,
                "resumed_from": 0,
                "sha256": "",
                "verified": False,
                "trailer_preseeded": False,
            }

        if not self.supports_op(OP_SEND_PARTIAL_OBJECT):
            trailer_info = self.preseed_nup_trailer(storage_id, local_path, cancel_event=cancel_event)
            handle = self.send_file(
                storage_id=storage_id,
                parent_handle=ROOT_PARENT,
                local_path=local_path,
                remote_name=name,
                progress_cb=progress_cb,
                cancel_event=cancel_event,
            )
            return {
                "handle": handle,
                "name": name,
                "size": total_size,
                "resumed_from": 0,
                "sha256": "",
                "verified": False,
                "trailer_preseeded": trailer_info is not None,
            }

        offset = 0
        resumed_from = 0
        hasher = hashlib.sha256()

        paused = self.probe_paused_direct_stream(storage_id)
        if paused is not None:
            p_name = str(paused.get("name", ""))
            p_total = int(paused.get("total_size", 0))
            p_written = int(paused.get("written", 0))
            p_sha = str(paused.get("sha256", "")).lower()
            if p_name.lower() == name.lower() and p_total == total_size and 0 < p_written < total_size:
                if phase_cb:
                    phase_cb("checking_resume")
                local_h = self._hash_local_prefix(local_path, p_written)
                if not p_sha or local_h.hexdigest() == p_sha:
                    hasher = local_h
                    offset = p_written
                    resumed_from = p_written
                else:
                    try:
                        self.delete_object(int(paused["resume_handle"]))
                    except Exception:
                        pass
            else:
                try:
                    self.delete_object(int(paused["resume_handle"]))
                except Exception:
                    pass

        trailer_info = None
        if offset == 0:
            trailer_info = self.preseed_nup_trailer(storage_id, local_path, cancel_event=cancel_event)

        handle = self._send_object_prop_list(storage_id, ROOT_PARENT, name, total_size)

        if phase_cb:
            phase_cb("transferring")

        start_t = time.monotonic()
        if progress_cb:
            progress_cb(offset, total_size, 0.0, 0.0)

        try:
            with open(local_path, "rb") as f:
                if offset > 0:
                    f.seek(offset)
                while offset < total_size:
                    if cancel_event is not None and cancel_event.is_set():
                        raise MtpCancelled("Передача отменена пользователем")
                    want = min(chunk_size, total_size - offset)
                    is_final_chunk = (offset + want) >= total_size
                    resp_timeout = SEND_OBJECT_RESPONSE_TIMEOUT_MS if is_final_chunk else TRANSFER_TIMEOUT_MS
                    sent = self.send_partial_object(
                        handle=handle,
                        offset=offset,
                        stream=f,
                        length=want,
                        hasher=hasher,
                        progress_cb=progress_cb,
                        cancel_event=cancel_event,
                        base_done=offset,
                        total_size=total_size,
                        start_t=start_t,
                        session_base=resumed_from,
                        response_timeout_ms=resp_timeout,
                    )
                    offset += sent
        except MtpCancelled:
            try:
                self.cancel_paused_direct_stream(storage_id)
            except Exception:
                pass
            raise
        except MtpError as exc:
            # Forensic check: ask Switch 2 for the SHA-256 of the exact bytes it received
            # before aborting, and compare with our local file prefix. That immediately proves
            # whether USB corrupted bytes vs the local .nup failing its internal TOC checksum.
            if self.supports_sha256():
                diag_exc: Optional[Exception] = None
                try:
                    sw_sz, sw_hex = self.get_object_sha256(handle, 0)
                    if sw_sz > 0 and sw_sz <= total_size:
                        local_hex = self._hash_local_prefix(local_path, sw_sz).hexdigest()
                        if local_hex == sw_hex:
                            diag_exc = MtpError(
                                f"{exc} | USB verified 100% bit-exact ({sw_sz} bytes, SHA-256 {sw_hex[:12]}…) — "
                                f"the local .nup file itself failed Switch 2's internal checksum"
                            )
                        else:
                            diag_exc = MtpIntegrityError(
                                f"{exc} | USB corruption detected at {sw_sz} bytes: "
                                f"Mac {local_hex[:12]}… != Switch {sw_hex[:12]}…"
                            )
                except Exception:
                    pass
                if diag_exc is not None:
                    raise diag_exc from exc
            raise

        mac_hex = hasher.hexdigest()
        verified = False
        if verify_sha256 and self.supports_sha256():
            if phase_cb:
                phase_cb("verifying")
            sw_sz, sw_hex = self.get_object_sha256(handle, 0)
            if sw_sz != total_size or sw_hex != mac_hex:
                raise MtpIntegrityError(
                    f"Ошибка целостности SHA-256 при Direct Install ({name}): "
                    f"Mac {mac_hex[:12]}… != Switch {sw_hex[:12]}…"
                )
            verified = True

        return {
            "handle": handle,
            "name": name,
            "size": total_size,
            "resumed_from": resumed_from,
            "sha256": mac_hex,
            "verified": verified,
            "trailer_preseeded": trailer_info is not None,
        }

    def get_file(
        self,
        handle: int,
        local_path: str,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        resume: bool = True,
        verify_sha256: bool = True,
        chunk_size: int = RESUME_CHUNK_SIZE,
    ) -> int:
        """
        Stream a file (including >4 GiB and small/growing .log files) from Switch 2 to Mac.

        Uses GetPartialObject64 (0x95C1) when supported for resumable downloads with optional
        SHA-256 verification. Falls back to standard GetObject (0x1009), honoring the exact
        wire Data container length so growing files (e.g. live logs) never desync USB Bulk IN.
        """
        parent_dir = os.path.dirname(os.path.abspath(local_path))
        if parent_dir:
            os.makedirs(parent_dir, exist_ok=True)

        with self._lock:
            assert self.transport is not None
            total_size = self.get_object_size_64(handle)
            part_path = local_path + ".ovpart"

            # Resumable 64-bit partial download path (for non-empty files when device supports 0x95C1)
            if resume and total_size > 0 and self.supports_op(OP_GET_PARTIAL_OBJECT_64):
                offset = 0
                hasher = hashlib.sha256()
                if os.path.isfile(part_path):
                    existing = os.path.getsize(part_path)
                    if 0 < existing <= total_size:
                        local_h = self._hash_local_prefix(part_path, existing)
                        can_resume = True
                        if self.supports_sha256():
                            try:
                                sw_sz, sw_hex = self.get_object_sha256(handle, existing)
                                if sw_sz != existing or sw_hex != local_h.hexdigest():
                                    can_resume = False
                            except Exception:
                                can_resume = False
                        if can_resume:
                            offset = existing
                            hasher = local_h

                mode = "r+b" if offset > 0 else "wb"
                start_t = time.monotonic()
                try:
                    with open(part_path, mode) as out:
                        if offset > 0:
                            out.seek(offset)
                            out.truncate(offset)
                        if progress_cb:
                            progress_cb(offset, total_size, 0.0, 0.0)
                        while offset < total_size:
                            if cancel_event is not None and cancel_event.is_set():
                                raise MtpCancelled("Скачивание отменено пользователем")
                            want = min(chunk_size, total_size - offset)
                            got = self.get_partial_object_64(
                                handle=handle,
                                offset=offset,
                                max_bytes=want,
                                out_file=out,
                                hasher=hasher,
                                progress_cb=progress_cb,
                                cancel_event=cancel_event,
                                base_done=offset,
                                total_size=total_size,
                                start_t=start_t,
                            )
                            if got == 0:
                                break
                            offset += got

                    if verify_sha256 and self.supports_sha256():
                        sw_sz, sw_hex = self.get_object_sha256(handle, offset)
                        mac_hex = hasher.hexdigest()
                        if sw_sz != offset or sw_hex != mac_hex:
                            raise MtpIntegrityError(
                                f"Ошибка целостности SHA-256 при скачивании: "
                                f"Mac {mac_hex[:12]}… != Switch {sw_hex[:12]}…"
                            )

                    os.replace(part_path, local_path)
                    return offset
                except MtpCancelled:
                    try:
                        if os.path.exists(part_path):
                            os.remove(part_path)
                    except Exception:
                        pass
                    raise
                except MtpIntegrityError:
                    try:
                        if os.path.exists(part_path):
                            os.remove(part_path)
                    except Exception:
                        pass
                    raise

            # Standard GetObject path (0-byte files or older devices without 0x95C1)
            trans_id = self._send_command(OP_GET_OBJECT, (handle,), timeout_ms=TRANSFER_TIMEOUT_MS)

            first = self._read_packet_skip_zlp(self.chunk_size, timeout_ms=TRANSFER_TIMEOUT_MS)
            hdr_len, ctype, rcode, _rtid = unpack_container_header(first)
            if ctype == CONTAINER_RESPONSE:
                raise MtpProtocolError(f"GetObject ошибка 0x{rcode:04X}", response_code=rcode)
            if ctype != CONTAINER_DATA:
                raise MtpProtocolError(f"Ожидался Data-контейнер для GetObject, получен {ctype}")

            # Honor exact wire container length for <4 GiB files so growing logs never desync Bulk IN!
            if hdr_len != SIZE_32BIT_SENTINEL and hdr_len >= BULK_HEADER_LEN:
                wire_size = hdr_len - BULK_HEADER_LEN
            else:
                wire_size = total_size

            received = 0
            start_t = time.monotonic()
            last_cb_t = 0.0

            try:
                with open(part_path, "wb") as out:
                    initial_payload = first[BULK_HEADER_LEN:]
                    if initial_payload and wire_size > 0:
                        to_write = initial_payload[: max(0, wire_size - received)]
                        out.write(to_write)
                        received += len(to_write)

                    if progress_cb:
                        elapsed = max(1e-6, time.monotonic() - start_t)
                        mbps = (received / (1024 * 1024)) / elapsed
                        eta = (wire_size - received) / (received / elapsed) if received > 0 else 0.0
                        progress_cb(received, wire_size, mbps, eta)
                        last_cb_t = time.monotonic()

                    while received < wire_size:
                        if cancel_event is not None and cancel_event.is_set():
                            raise MtpCancelled("Скачивание отменено пользователем")
                        want = min(self.chunk_size, wire_size - received)
                        chunk = self.transport.read(want, timeout_ms=TRANSFER_TIMEOUT_MS)
                        if not chunk:
                            break
                        out.write(chunk)
                        received += len(chunk)
                        now = time.monotonic()
                        if progress_cb and (now - last_cb_t >= 0.1 or received == wire_size):
                            elapsed = max(1e-6, now - start_t)
                            bps = received / elapsed
                            mbps = bps / (1024 * 1024)
                            eta = (wire_size - received) / bps if bps > 0 else 0.0
                            progress_cb(received, wire_size, mbps, eta)
                            last_cb_t = now

                # Read Response container (automatically skips trailing 0-byte ZLP if Switch sent one)
                self._read_response(trans_id, timeout_ms=TRANSFER_TIMEOUT_MS)
                os.replace(part_path, local_path)
                return received
            except Exception:
                try:
                    if os.path.exists(part_path):
                        os.remove(part_path)
                except Exception:
                    pass
                raise

    def resolve_path(self, storage_id: int, remote_path: str) -> Tuple[int, Optional[ObjectEntry]]:
        """Resolve a slash-separated path on a storage to (handle, ObjectEntry|None for root)."""
        parts = [p for p in remote_path.strip("/").split("/") if p]
        cur_handle = ROOT_PARENT
        cur_entry: Optional[ObjectEntry] = None
        for part in parts:
            entries = self.list_dir(storage_id, cur_handle)
            match = next((e for e in entries if e.name == part), None)
            if match is None:
                raise MtpError(f"Путь не найден на Switch: {remote_path}")
            cur_handle = match.handle
            cur_entry = match
        return cur_handle, cur_entry
