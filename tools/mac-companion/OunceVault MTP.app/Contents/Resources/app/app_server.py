#!/usr/bin/env python3
"""
OunceVault MTP — Local Web UI Server (Python stdlib only, zero external web deps).
"""

from __future__ import annotations

import argparse
import collections
import dataclasses
import json
import os
import platform
import queue
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import webbrowser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Deque, Dict, List, Optional, Tuple

from mtp_engine import (
    MtpCancelled,
    MtpClient,
    MtpDeviceNotFound,
    MtpError,
    MtpIntegrityError,
    MtpUsbBusyError,
    MOVE_UNSUPPORTED_MSG,
    DIRECT_INSTALL_EXTS,
    ROOT_PARENT,
    is_direct_install_name,
    sanitize_mtp_filename,
    sanitized_mtp_name,
    TURBO_FOLDER_FILENAME,
    TURBO_FOLDER_MIN_FILES,
    plan_turbo_folder,
    classify_ouncevault_console,
    release_macos_ptpcamera,
)

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
UI_INDEX = os.path.join(BASE_DIR, "ui", "index.html")


def get_resume_state_path() -> str:
    env_dir = os.environ.get("OUNCEVAULT_STATE_DIR")
    if env_dir:
        d = env_dir
    elif platform.system() == "Darwin":
        d = os.path.expanduser("~/Library/Application Support/OunceVault MTP")
    else:
        d = os.path.expanduser("~/.local/share/OunceVault MTP")
    return os.path.join(d, "resume_state.json")



DIRECT_BUNDLE_PACE_SEC = 0.75
PHASE_BASE = 0
PHASE_UPDATE = 1
PHASE_DLC = 2
PHASE_LABELS = {
    PHASE_BASE: "Base",
    PHASE_UPDATE: "Update",
    PHASE_DLC: "DLC",
}

_RE_TID_BRACKET = re.compile(r"[\[\(]([0-9a-fA-F]{16})[\]\)]")
_RE_TID_BARE = re.compile(r"(?<![0-9a-fA-F])(01[0-9a-fA-F]{14})(?![0-9a-fA-F])")
_RE_VER_BRACKET = re.compile(r"[\[\(]\s*v(\d+)\s*[\]\)]", re.IGNORECASE)
_RE_VER_BARE = re.compile(r"(?:^|[\s._\-])v(\d+)(?:$|[\s._\-])", re.IGNORECASE)
_RE_DLC_DIR = re.compile(r"(?:^|[^a-z0-9])(dlc|dlcs|aoc|addon|addons|add-on)(?:$|[^a-z0-9])", re.IGNORECASE)
_RE_UPD_DIR = re.compile(r"(?:^|[^a-z0-9])(upd|update|updates|patch|patches)(?:$|[^a-z0-9])", re.IGNORECASE)
_RE_DLC_TAG = re.compile(r"\[dlc\]|\[aoc\]|(?:^|[^a-z0-9])dlc(?:$|[^a-z0-9])", re.IGNORECASE)
_RE_UPD_TAG = re.compile(r"\[upd(?:ate)?\]|\[patch\]|(?:^|[^a-z0-9])(upd|update|patch)(?:$|[^a-z0-9])", re.IGNORECASE)
_RE_NATURAL_SPLIT = re.compile(r"(\d+)")


@dataclasses.dataclass
class DirectInstallItem:
    path: str
    real_path: str
    name: str
    rel_path: str
    size: int
    phase: int
    phase_label: str
    title_id: Optional[int] = None
    title_id_hex: str = ""
    version: Optional[int] = None


def _natural_sort_key(text: str) -> Tuple[Any, ...]:
    parts = _RE_NATURAL_SPLIT.split(text or "")
    out: List[Any] = []
    for p in parts:
        if not p:
            continue
        if p.isdigit():
            out.append((0, int(p), p))
        else:
            out.append((1, p.lower()))
    return tuple(out)


def _is_ignored_bundle_entry(name: str) -> bool:
    if not name:
        return True
    if name.startswith("."):
        return True
    if name.lower() == "__macosx":
        return True
    return False


def _extract_title_id(filename: str) -> Optional[int]:
    m = _RE_TID_BRACKET.search(filename or "")
    if m:
        return int(m.group(1), 16)
    m = _RE_TID_BARE.search(filename or "")
    if m:
        return int(m.group(1), 16)
    return None


def _extract_version(filename: str) -> Optional[int]:
    stem = os.path.splitext(filename or "")[0]
    m = _RE_VER_BRACKET.search(stem)
    if m:
        return int(m.group(1))
    m = _RE_VER_BARE.search(stem)
    if m:
        return int(m.group(1))
    return None


def inspect_direct_install_paths(local_paths: List[str]) -> Dict[str, Any]:
    """Recursively collect, deduplicate, classify and sort game packages for Direct Install.

    Install order:
      Phase 0 (Base):   .nup, or TitleID ending in 000 (not DLC/Update), or unlabelled root package;
                        tie-broken by file size descending so a larger base precedes a smaller unlabelled file.
      Phase 1 (Update): TitleID ending in 800, or [UPD]/update/patch tag/folder, or [vN] with N > 0 (not DLC);
                        sorted by version ascending.
      Phase 2 (DLC):    inside a DLC subfolder, or [DLC]/dlc tag, or TitleID with DLC bits
                        ((tid & 0xFFF) not in (0, 0x800), or in a sibling base's +0x1000 DLC range);
                        sorted naturally by filename.
    """
    raw_entries: List[Dict[str, Any]] = []
    seen_real: set = set()
    direct_source_paths: List[str] = []
    other_paths: List[str] = []

    for raw_p in local_paths or []:
        if not raw_p:
            continue
        p = os.path.abspath(os.path.expanduser(str(raw_p)))
        if not os.path.exists(p):
            continue
        if os.path.isdir(p):
            found_in_dir = 0
            top_name = os.path.basename(p.rstrip(os.sep)).strip().lower()
            top_parts = [top_name] if top_name in (
                "dlc", "dlcs", "aoc", "addon", "addons", "add-on",
                "update", "updates", "upd", "patch", "patches",
            ) else []
            for root, dirs, files in os.walk(p):
                dirs[:] = sorted(d for d in dirs if not _is_ignored_bundle_entry(d))
                rel_dir = os.path.relpath(root, p)
                sub_parts = [] if rel_dir in (".", "") else rel_dir.split(os.sep)
                rel_parts = top_parts + sub_parts
                for fn in sorted(files):
                    if _is_ignored_bundle_entry(fn):
                        continue
                    if not is_direct_install_name(fn):
                        continue
                    full = os.path.join(root, fn)
                    if not os.path.isfile(full):
                        continue
                    rp = os.path.realpath(full)
                    if rp in seen_real:
                        found_in_dir += 1
                        continue
                    seen_real.add(rp)
                    found_in_dir += 1
                    try:
                        sz = os.path.getsize(full)
                    except OSError:
                        sz = 0
                    rel_path = os.path.join(*rel_parts, fn) if rel_parts else fn
                    raw_entries.append({
                        "path": full,
                        "real_path": rp,
                        "name": fn,
                        "rel_parts": rel_parts,
                        "rel_path": rel_path,
                        "size": sz,
                    })
            if found_in_dir > 0:
                direct_source_paths.append(p)
            else:
                other_paths.append(p)
        elif os.path.isfile(p):
            bn = os.path.basename(p)
            if _is_ignored_bundle_entry(bn) or not is_direct_install_name(bn):
                other_paths.append(p)
                continue
            rp = os.path.realpath(p)
            direct_source_paths.append(p)
            if rp in seen_real:
                continue
            seen_real.add(rp)
            try:
                sz = os.path.getsize(p)
            except OSError:
                sz = 0
            raw_entries.append({
                "path": p,
                "real_path": rp,
                "name": bn,
                "rel_parts": [],
                "rel_path": bn,
                "size": sz,
            })

    # Pass 1: extract tags, TitleID, version, and collect candidate base TitleIDs
    base_tids: set = set()
    for ent in raw_entries:
        name = ent["name"]
        stem = os.path.splitext(name)[0]
        rel_parts = ent["rel_parts"]
        in_dlc_dir = any(_RE_DLC_DIR.search(part) for part in rel_parts)
        in_upd_dir = any(_RE_UPD_DIR.search(part) for part in rel_parts)
        has_dlc_tag = bool(_RE_DLC_TAG.search(stem))
        has_upd_tag = bool(_RE_UPD_TAG.search(stem))
        tid = _extract_title_id(name)
        ver = _extract_version(name)
        is_nup = name.lower().endswith(".nup")

        ent.update({
            "in_dlc_dir": in_dlc_dir,
            "in_upd_dir": in_upd_dir,
            "has_dlc_tag": has_dlc_tag,
            "has_upd_tag": has_upd_tag,
            "tid": tid,
            "ver": ver,
            "is_nup": is_nup,
        })
        if (
            tid is not None
            and (tid & 0xFFF) == 0x000
            and not in_dlc_dir
            and not has_dlc_tag
            and not in_upd_dir
            and not has_upd_tag
        ):
            base_tids.add(tid)

    # Pass 2: assign install phase (Base=0, Update=1, DLC=2)
    items: List[DirectInstallItem] = []
    for ent in raw_entries:
        tid = ent["tid"]
        ver = ent["ver"]
        in_sibling_dlc = False
        if tid is not None:
            cand_base = (tid & ~0xFFF) - 0x1000
            if cand_base in base_tids:
                in_sibling_dlc = True

        tid_low = (tid & 0xFFF) if tid is not None else None
        if (
            ent["in_dlc_dir"]
            or ent["has_dlc_tag"]
            or (tid_low is not None and tid_low not in (0x000, 0x800))
            or in_sibling_dlc
        ):
            phase = PHASE_DLC
        elif (
            tid_low == 0x800
            or ent["in_upd_dir"]
            or ent["has_upd_tag"]
            or (not ent["is_nup"] and ver is not None and ver > 0)
        ):
            phase = PHASE_UPDATE
        else:
            phase = PHASE_BASE

        items.append(
            DirectInstallItem(
                path=ent["path"],
                real_path=ent["real_path"],
                name=ent["name"],
                rel_path=ent["rel_path"],
                size=ent["size"],
                phase=phase,
                phase_label=PHASE_LABELS[phase],
                title_id=tid,
                title_id_hex=f"{tid:016X}" if tid is not None else "",
                version=ver,
            )
        )

    def _sort_key(it: DirectInstallItem) -> Tuple[Any, ...]:
        if it.phase == PHASE_BASE:
            return (0, -it.size, _natural_sort_key(it.name))
        if it.phase == PHASE_UPDATE:
            return (1, it.version if it.version is not None else 0, _natural_sort_key(it.name))
        return (2, _natural_sort_key(it.name))

    items.sort(key=_sort_key)
    counts = {
        "base": sum(1 for it in items if it.phase == PHASE_BASE),
        "update": sum(1 for it in items if it.phase == PHASE_UPDATE),
        "dlc": sum(1 for it in items if it.phase == PHASE_DLC),
    }
    return {
        "items": items,
        "game_count": len(items),
        "counts": counts,
        "direct_source_paths": direct_source_paths,
        "other_paths": other_paths,
    }


def plan_direct_install_bundle(local_paths: List[str]) -> List[DirectInstallItem]:
    return inspect_direct_install_paths(local_paths)["items"]


def format_direct_bundle_summary(
    succeeded_items: List[DirectInstallItem],
    failed_items: List[Dict[str, Any]],
    total_count: int,
) -> str:
    n_base = sum(1 for it in succeeded_items if it.phase == PHASE_BASE)
    n_upd = sum(1 for it in succeeded_items if it.phase == PHASE_UPDATE)
    n_dlc = sum(1 for it in succeeded_items if it.phase == PHASE_DLC)
    parts: List[str] = []
    if n_base:
        parts.append(f"{n_base} Base")
    if n_upd:
        parts.append(f"{n_upd} Update")
    if n_dlc:
        parts.append(f"{n_dlc} DLC")
    head = f"Installed {len(succeeded_items)}/{total_count}"
    if parts:
        head += ": " + ", ".join(parts)
    if failed_items:
        names = ", ".join(str(f.get("name", "?")) for f in failed_items[:5])
        if len(failed_items) > 5:
            names += f" (+{len(failed_items) - 5})"
        head += f" — {len(failed_items)} failed: {names}"
    return head


@dataclasses.dataclass
class TransferJob:
    direction: str  # "upload" | "download" | "backup"
    label: str
    storage_id: int
    parent_handle: int = ROOT_PARENT
    local_path: str = ""
    remote_handle: int = 0
    remote_name: str = ""
    skip_existing: bool = True
    is_folder: bool = False
    direct_target: str = ""
    bundle_items: Optional[List[DirectInstallItem]] = None


class AppController:
    def __init__(self, client: Optional[MtpClient] = None):
        self.client = client or MtpClient()
        self.state_lock = threading.RLock()
        self.last_error: str = ""
        self.last_notice: str = ""
        self.transfer_active: bool = False
        self.transfer_direction: str = ""
        self.transfer_file: str = ""
        self.transfer_done: int = 0
        self.transfer_total: int = 0
        self.transfer_mbps: float = 0.0
        self.transfer_eta: float = 0.0
        self.transfer_queue: Deque[TransferJob] = collections.deque()
        self.cancel_event = threading.Event()
        self._stream_claimed = False
        self._job_signal = threading.Event()
        self._shutdown = threading.Event()
        self.server_ref: Optional[ThreadingHTTPServer] = None
        self.backup: Optional[Dict[str, Any]] = None
        self._backup_seq = 0
        self._event_seq = 0
        self.transfer_phase: str = ""
        self.last_verified: Optional[Dict[str, Any]] = None
        self.paused_transfer: Optional[Dict[str, Any]] = self._load_resume_state()
        self._direct_storage_ids: Dict[int, str] = {}
        self.direct_bundle: Optional[Dict[str, Any]] = None
        self.direct_bundle_pace_sec: float = DIRECT_BUNDLE_PACE_SEC
        self._device_kind: str = ""
        self._device_label: str = ""
        self._is_dbi: bool = False
        self._is_ouncevault: bool = False

        self._worker = threading.Thread(target=self._worker_loop, daemon=True)
        self._worker.start()

    def stop(self) -> None:
        self._shutdown.set()
        self.cancel_event.set()
        self._job_signal.set()
        self.client.close()

    def _bump_event(self, notice: Optional[str] = None, error: Optional[str] = None) -> None:
        if notice is not None:
            self.last_notice = notice
        if error is not None:
            self.last_error = error
        self._event_seq += 1

    def _load_resume_state(self) -> Optional[Dict[str, Any]]:
        path = get_resume_state_path()
        try:
            if os.path.isfile(path):
                with open(path, "r", encoding="utf-8") as f:
                    data = json.load(f)
                if isinstance(data, dict) and data.get("status") == "paused" and data.get("local_path"):
                    return data
        except Exception:
            pass
        return None

    def _save_resume_state(self, state: Optional[Dict[str, Any]]) -> None:
        path = get_resume_state_path()
        try:
            if state is None:
                if os.path.exists(path):
                    os.remove(path)
                return
            os.makedirs(os.path.dirname(path), exist_ok=True)
            tmp = path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(state, f, ensure_ascii=False, indent=2)
            os.replace(tmp, path)
        except Exception:
            pass

    def _set_phase(self, phase: str) -> None:
        with self.state_lock:
            self.transfer_phase = phase

    def _probe_switch_paused_streams(self, storages: List[Any]) -> Optional[Dict[str, Any]]:
        if not self._is_ouncevault_connected():
            return None
        if not hasattr(self.client, "probe_paused_direct_stream"):
            return None
        for st in storages:
            if is_stream_storage_desc(getattr(st, "description", "")):
                info = self.client.probe_paused_direct_stream(st.storage_id)
                if info:
                    target = "sd" if _storage_is_sd_direct(st) else "nand"
                    merged = dict(self.paused_transfer or {})
                    saved_name = merged.get("remote_name")
                    paused_name = info.get("name")
                    if saved_name != paused_name and (
                        not saved_name or not paused_name
                        or sanitize_mtp_filename(str(saved_name)) != sanitize_mtp_filename(str(paused_name))
                    ):
                        merged = {}
                    merged.update({
                        "kind": "direct-install",
                        "storage_id": st.storage_id,
                        "remote_name": info["name"],
                        "total_size": int(info.get("total_size", 0)),
                        "bytes_done": int(info.get("written", 0)),
                        "target": target,
                        "sha256_prefix": info.get("sha256", ""),
                        "switch_paused": True,
                        "status": "paused",
                    })
                    return merged
        return None

    def get_status(self) -> Dict[str, Any]:
        with self.state_lock:
            connected = self.client.connected
            dev = None
            storages = []
            stream_storage_id = None
            stream_sd_storage_id = None
            if connected and not self.transfer_active:
                try:
                    if self.client.device_info:
                        dev = dataclasses.asdict(self.client.device_info)
                    st_objs = self.client.get_storages()
                    st_stream = _find_direct_storage(st_objs, "nand")
                    if st_stream is not None:
                        stream_storage_id = st_stream.storage_id
                    st_sd = _find_direct_storage(st_objs, "sd")
                    if st_sd is not None:
                        stream_sd_storage_id = st_sd.storage_id
                    self._direct_storage_ids = {}
                    if stream_storage_id is not None:
                        self._direct_storage_ids[stream_storage_id] = "nand"
                    if stream_sd_storage_id is not None:
                        self._direct_storage_ids[stream_sd_storage_id] = "sd"
                    usb_product = str(getattr(self.client.transport, "usb_product", "") or "")
                    classified = classify_ouncevault_console(self.client.device_info, st_objs, usb_product)
                    self._device_kind = classified["device_kind"]
                    self._device_label = classified["device_label"]
                    self._is_dbi = bool(classified.get("is_dbi"))
                    self._is_ouncevault = bool(classified.get("is_ouncevault"))
                    sw_paused = self._probe_switch_paused_streams(st_objs)
                    if sw_paused is not None:
                        self.paused_transfer = sw_paused
                    storages = [dataclasses.asdict(s) for s in st_objs]
                except Exception as exc:
                    self.last_error = f"Соединение потеряно: {exc}"
                    self.client.close()
                    connected = False
            elif connected and self.client.device_info:
                dev = dataclasses.asdict(self.client.device_info)

            return {
                "connected": connected,
                "device": dev,
                "device_kind": self._device_kind if connected else "",
                "device_label": self._device_label if connected else "",
                "is_dbi": self._is_dbi if connected else False,
                "is_ouncevault": self._is_ouncevault if connected else False,
                "storages": storages,
                "stream_storage_id": stream_storage_id,
                "stream_sd_storage_id": stream_sd_storage_id,
                "direct_targets": {
                    "nand": stream_storage_id is not None,
                    "sd": stream_sd_storage_id is not None,
                },
                "last_error": self.last_error,
                "last_notice": self.last_notice,
                "event_seq": self._event_seq,
                "last_verified": dict(self.last_verified) if self.last_verified else None,
                "paused_transfer": dict(self.paused_transfer) if self.paused_transfer else None,
                "capabilities": {
                    "resumable": bool(connected and self._is_ouncevault_connected() and hasattr(self.client, "supports_resumable") and self.client.supports_resumable()),
                    "sha256": bool(connected and self._is_ouncevault_connected() and hasattr(self.client, "supports_sha256") and self.client.supports_sha256()),
                },
                "transfer": {
                    "active": self.transfer_active,
                    "direction": self.transfer_direction,
                    "phase": self.transfer_phase,
                    "filename": self.transfer_file,
                    "bytes_done": self.transfer_done,
                    "total_bytes": self.transfer_total,
                    "mb_per_sec": round(self.transfer_mbps, 2),
                    "eta_sec": round(self.transfer_eta, 1),
                    "queue_len": len(self.transfer_queue),
                },
                "backup": dict(self.backup) if self.backup is not None else None,
                "direct_bundle": dict(self.direct_bundle) if self.direct_bundle is not None else None,
            }

    def connect(self) -> Dict[str, Any]:
        with self.state_lock:
            self.last_error = ""
            self.last_notice = ""
            try:
                if self.client.connected:
                    self.client.close()
                info = self.client.connect(auto_kill_ptp=True)
                try:
                    st_objs = self.client.get_storages()
                except Exception:
                    st_objs = []
                usb_product = str(getattr(self.client.transport, "usb_product", "") or "")
                classified = classify_ouncevault_console(info, st_objs, usb_product)
                self._device_kind = classified["device_kind"]
                self._device_label = classified["device_label"]
                self._is_dbi = bool(classified.get("is_dbi"))
                self._is_ouncevault = bool(classified.get("is_ouncevault"))
                self.last_notice = f"Подключено: {self._device_label}"
            except (MtpDeviceNotFound, MtpUsbBusyError, MtpError) as exc:
                self.last_error = str(exc)
                raise
            return self.get_status()

    def disconnect(self) -> Dict[str, Any]:
        with self.state_lock:
            self.cancel_transfers()
            self.client.close()
            self.last_notice = "Отключено от Switch 2"
            return self.get_status()

    def release_usb(self) -> Dict[str, Any]:
        ok, msg = release_macos_ptpcamera()
        with self.state_lock:
            self.last_notice = msg
            if ok:
                self.last_error = ""
        return {"ok": ok, "message": msg}

    def list_switch(self, storage_id: int, parent_handle: int = ROOT_PARENT) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        if self.transfer_active:
            raise MtpError("Идёт передача файла — дождитесь завершения или отмените её")
        try:
            entries = self.client.list_dir(storage_id, parent_handle)
            return {
                "storage_id": storage_id,
                "parent_handle": parent_handle,
                "entries": [dataclasses.asdict(e) for e in entries],
            }
        except Exception as exc:
            with self.state_lock:
                self.last_error = str(exc)
            raise

    def mkdir_switch(self, storage_id: int, parent_handle: int, name: str) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        h = self.client.create_folder(storage_id, parent_handle, sanitized_mtp_name(name, is_dir=True))
        return {"ok": True, "handle": h}

    def delete_switch(self, handle: Optional[int] = None, handles: Optional[List[int]] = None) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        to_delete: List[int] = []
        if handles:
            to_delete.extend(int(h) for h in handles)
        elif handle is not None:
            to_delete.append(int(handle))
        if not to_delete:
            raise MtpError("Не выбраны объекты для удаления")
        for h in to_delete:
            self.client.delete_object(h)
        with self.state_lock:
            msg = f"Удалено со Switch 2: {len(to_delete)}" if len(to_delete) > 1 else "Удалено со Switch 2"
            self._bump_event(notice=msg, error="")
        return {"ok": True, "deleted": len(to_delete)}


    def _object_path_chain(self, storage_id: int, handle: int) -> List[int]:
        """Handles from the storage root down to the given handle (root itself -> [])."""
        chain: List[int] = []
        cur = int(handle)
        guard = 0
        while cur not in (0, ROOT_PARENT, storage_id) and guard < 256:
            chain.append(cur)
            info = self.client.get_object_info(cur)
            cur = int(info.parent_handle)
            guard += 1
        chain.reverse()
        return chain

    def move_switch(
        self,
        storage_id: int,
        handles: Optional[List[int]] = None,
        handle: Optional[int] = None,
        target_parent_id: Optional[int] = None,
        target_dir: Optional[str] = None,
        target_storage_id: Optional[int] = None,
    ) -> Dict[str, Any]:
        """Move files/folders inside one Switch 2 storage (instant, server-side MoveObject)."""
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        if self.transfer_active:
            raise MtpError("Идёт передача файла — дождитесь завершения или отмените её")
        storage_id = int(storage_id)
        if target_storage_id is None:
            target_storage_id = storage_id
        target_storage_id = int(target_storage_id)

        storages = {st.storage_id: st for st in self.client.get_storages()}
        for sid in (storage_id, target_storage_id):
            st = storages.get(sid)
            if st is None:
                raise MtpError("Хранилище не найдено на Switch 2")
            if is_stream_storage_desc(st.description or "") or is_stream_storage_desc(getattr(st, "volume_label", "") or "") or (getattr(st, "volume_label", "") or "").lower().startswith("stream"):
                raise MtpError("Перемещение доступно только внутри SD-карты или обычного файлового хранилища, не в Direct NUP")
        if target_storage_id != storage_id:
            raise MtpError("Перемещение между разными хранилищами не поддерживается — только внутри одной SD-карты")

        if not self.client.supports_move():
            raise MtpError(MOVE_UNSUPPORTED_MSG)

        items: List[int] = []
        if handles:
            items.extend(int(h) for h in handles)
        elif handle is not None:
            items.append(int(handle))
        seen = set()
        items = [h for h in items if not (h in seen or seen.add(h))]
        if not items:
            raise MtpError("Не выбраны объекты для перемещения")

        if target_dir is not None and target_parent_id is None:
            target_parent_id, _ = self.client.resolve_path(storage_id, str(target_dir))
        if target_parent_id is None:
            raise MtpError("Не указана папка назначения")
        target_parent_id = int(target_parent_id)
        if target_parent_id in (0, ROOT_PARENT):
            target_parent_id = ROOT_PARENT
            target_chain: List[int] = []
            dest_entries = self.client.list_dir(storage_id, ROOT_PARENT)
        else:
            tinfo = self.client.get_object_info(target_parent_id)
            if not tinfo.is_folder:
                raise MtpError("Назначение должно быть папкой")
            if tinfo.storage_id != storage_id:
                raise MtpError("Папка назначения находится в другом хранилище")
            target_chain = self._object_path_chain(storage_id, target_parent_id)
            dest_entries = self.client.list_dir(storage_id, target_parent_id)
        dest_names = {e.name.lower(): e for e in dest_entries}

        results: List[Dict[str, Any]] = []
        moved = 0
        for h in items:
            res: Dict[str, Any] = {"handle": h, "name": "", "ok": False}
            try:
                if h == storage_id or h in storages:
                    raise MtpError("Корень хранилища переместить нельзя")
                info = self.client.get_object_info(h)
                res["name"] = info.name
                if info.storage_id != storage_id:
                    raise MtpError("Объект находится в другом хранилище")
                cur_parent = int(info.parent_handle)
                if cur_parent in (0, storage_id):
                    cur_parent = ROOT_PARENT
                if cur_parent == target_parent_id:
                    res["ok"] = True
                    res["skipped"] = True
                    res["message"] = "Уже находится в этой папке"
                    results.append(res)
                    continue
                if info.is_folder and (h == target_parent_id or h in target_chain):
                    raise MtpError("Нельзя переместить папку в саму себя или в её подпапку")
                existing = dest_names.get(info.name.lower())
                if existing is not None and existing.handle != h:
                    raise MtpError("В папке назначения уже есть «" + info.name + "»")
                self.client.move_object(h, target_storage_id, target_parent_id)
                res["ok"] = True
                moved += 1
                dest_names[info.name.lower()] = info
            except Exception as exc:
                res["error"] = str(exc)
            results.append(res)

        failed = [r for r in results if not r["ok"]]
        if len(items) > 1:
            summary = f"Перемещено на Switch 2: {moved} из {len(items)}"
        else:
            summary = "Перемещено на Switch 2" if moved else "Ничего не перемещено"
        if failed:
            summary += f"; ошибок: {len(failed)}"
        with self.state_lock:
            if failed and not moved and not any(r.get("skipped") for r in results):
                self._bump_event(error=summary + " — " + str(failed[0].get("error", "")))
            else:
                self._bump_event(notice=summary, error="")
        return {
            "ok": not failed,
            "moved": moved,
            "failed": len(failed),
            "total": len(items),
            "target_parent_id": target_parent_id,
            "storage_id": storage_id,
            "results": results,
            "summary": summary,
        }

    def enqueue_direct_nup_install(self, local_paths: List[str], target: Any = "nand") -> Dict[str, Any]:
        target = normalize_direct_target(target)
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        if not local_paths:
            raise MtpError("Не выбраны файлы игр (.nup/.nsp/.nsz/.xci/.xcz) для прямой установки")

        # Preserve single-file Direct Install behavior 100%
        if len(local_paths) == 1 and not os.path.isdir(local_paths[0]):
            p = local_paths[0]
            if not os.path.isfile(p) or not is_direct_install_name(p):
                raise MtpError(f"Прямая установка поддерживает только .nup/.nsp/.nsz/.xci/.xcz: {os.path.basename(p)}")
            st_objs = self.client.get_storages()
            self._sync_device_classification(st_objs)
            if self._is_dbi_connected() and p.lower().endswith(".nup"):
                raise MtpError(
                    "DBI (Switch 1) не поддерживает файлы .nup (Switch 2). Выберите .nsp, .nsz, .xci или .xcz."
                )
            st_stream = _find_direct_storage(st_objs, target)
            if st_stream is None:
                raise MtpError(SD_DIRECT_MISSING if target == "sd" else NAND_DIRECT_MISSING)
            with self.state_lock:
                self._direct_storage_ids[st_stream.storage_id] = target
            res = self.enqueue_upload(st_stream.storage_id, ROOT_PARENT, [p], direct_target=target)
            res["target"] = target
            res["storage_id"] = st_stream.storage_id
            return res

        # Folder or multi-file bundle: recursively scan, classify and sort Base -> Update -> DLC
        info = inspect_direct_install_paths(local_paths)
        plan: List[DirectInstallItem] = info["items"]
        if not plan:
            bad = os.path.basename(str(local_paths[0]).rstrip(os.sep))
            raise MtpError(
                f"Прямая установка поддерживает только .nup/.nsp/.nsz/.xci/.xcz (в «{bad}» не найдено подходящих файлов)"
            )
        st_objs = self.client.get_storages()
        self._sync_device_classification(st_objs)
        if self._is_dbi_connected():
            nup_items = [it for it in plan if it.name.lower().endswith(".nup")]
            if nup_items:
                raise MtpError(
                    f"DBI (Switch 1) не поддерживает файлы .nup (Switch 2): {nup_items[0].name}. "
                    "Используйте .nsp, .nsz, .xci или .xcz."
                )
        st_stream = _find_direct_storage(st_objs, target)
        if st_stream is None:
            raise MtpError(SD_DIRECT_MISSING if target == "sd" else NAND_DIRECT_MISSING)
        with self.state_lock:
            self._direct_storage_ids[st_stream.storage_id] = target

        # Single game inside a dropped folder -> still clean single upload, with plan metadata
        if len(plan) == 1:
            res = self.enqueue_upload(st_stream.storage_id, ROOT_PARENT, [plan[0].path], direct_target=target)
            res["target"] = target
            res["storage_id"] = st_stream.storage_id
            res["counts"] = info["counts"]
            res["items"] = [
                {"name": it.name, "phase": it.phase_label, "size": it.size, "path": it.path}
                for it in plan
            ]
            return res

        total_bytes = sum(it.size for it in plan)
        with self.state_lock:
            self.direct_bundle = {
                "phase": "queued",
                "target": target,
                "total_items": len(plan),
                "done_items": 0,
                "succeeded": 0,
                "failed": 0,
                "failed_items": [],
                "counts": dict(info["counts"]),
                "current_index": 0,
                "current_phase": "",
                "current_file": "",
                "total_bytes": total_bytes,
                "done_bytes": 0,
                "summary": "",
            }
            self.transfer_queue.append(
                TransferJob(
                    direction="direct_bundle",
                    label=f"Direct Install Bundle ({len(plan)} items)",
                    storage_id=st_stream.storage_id,
                    parent_handle=ROOT_PARENT,
                    direct_target=target,
                    bundle_items=plan,
                )
            )
            self.cancel_event.clear()
            self._job_signal.set()
        return {
            "ok": True,
            "queued": len(plan),
            "bundle": True,
            "target": target,
            "storage_id": st_stream.storage_id,
            "counts": info["counts"],
            "items": [
                {"name": it.name, "phase": it.phase_label, "size": it.size, "path": it.path}
                for it in plan
            ],
        }

    def enqueue_upload(self, storage_id: int, parent_handle: int, local_paths: List[str], direct_target: str = "") -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        added = 0
        with self.state_lock:
            for p in local_paths:
                if not p or not os.path.exists(p):
                    continue
                self.transfer_queue.append(
                    TransferJob(
                        direction="upload",
                        label=os.path.basename(p.rstrip(os.sep)),
                        storage_id=storage_id,
                        parent_handle=parent_handle,
                        local_path=p,
                        direct_target=direct_target,
                    )
                )
                added += 1
            if added:
                self.cancel_event.clear()
                self._job_signal.set()
        return {"ok": True, "queued": added}

    def enqueue_download(
        self,
        storage_id: int,
        remote_handle: Optional[int] = None,
        remote_name: str = "",
        local_dir: str = "",
        items: Optional[List[Dict[str, Any]]] = None,
    ) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        if not local_dir or not os.path.isdir(local_dir):
            raise MtpError(f"Папка на Mac не найдена: {local_dir}")
        batch: List[Dict[str, Any]] = []
        if items:
            for it in items:
                h = int(it["handle"])
                nm = safe_backup_component(str(it.get("name", "")))
                if not nm:
                    raise MtpError(f"Недопустимое имя файла: {it.get('name', '')}")
                batch.append({"handle": h, "name": nm, "is_folder": bool(it.get("is_folder", False))})
        elif remote_handle is not None and remote_name:
            nm = safe_backup_component(remote_name)
            if not nm:
                raise MtpError(f"Недопустимое имя файла: {remote_name}")
            batch.append({"handle": int(remote_handle), "name": nm, "is_folder": False})
        if not batch:
            raise MtpError("Не выбраны файлы для скачивания")

        destinations: List[str] = []
        with self.state_lock:
            for it in batch:
                dst = os.path.join(local_dir, it["name"])
                destinations.append(dst)
                self.transfer_queue.append(
                    TransferJob(
                        direction="download_dir" if it["is_folder"] else "download",
                        label=it["name"],
                        storage_id=storage_id,
                        local_path=dst,
                        remote_handle=it["handle"],
                        remote_name=it["name"],
                        is_folder=it["is_folder"],
                    )
                )
            self.cancel_event.clear()
            self._job_signal.set()
        return {"ok": True, "queued": len(batch), "destination": destinations[0], "destinations": destinations}

    def resume_paused_transfer(self) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        with self.state_lock:
            st = dict(self.paused_transfer) if self.paused_transfer else None
        if not st:
            raise MtpError("Нет приостановленной передачи для возобновления")
        kind = st.get("kind", "")
        local_path = st.get("local_path", "")
        if kind == "direct-install":
            if not local_path or not os.path.isfile(local_path):
                raise MtpError(f"Локальный .nup файл не найден на Mac: {local_path or st.get('remote_name', '')}")
            return self.enqueue_direct_nup_install([local_path], target=st.get("target", "nand"))
        if kind == "upload":
            if not local_path or not os.path.exists(local_path):
                raise MtpError(f"Локальный файл не найден на Mac: {local_path}")
            return self.enqueue_upload(int(st["storage_id"]), int(st.get("parent_handle", ROOT_PARENT)), [local_path])
        if kind == "download":
            dst_dir = os.path.dirname(local_path)
            return self.enqueue_download(
                int(st["storage_id"]),
                remote_handle=int(st["remote_handle"]),
                remote_name=str(st.get("remote_name") or os.path.basename(local_path)),
                local_dir=dst_dir,
            )
        raise MtpError(f"Неизвестный тип передачи: {kind}")

    def discard_paused_transfer(self) -> Dict[str, Any]:
        with self.state_lock:
            st = dict(self.paused_transfer) if self.paused_transfer else None
            self.paused_transfer = None
            self._save_resume_state(None)
        if st and st.get("kind") == "direct-install" and self.client.connected and hasattr(self.client, "cancel_paused_direct_stream"):
            try:
                self.client.cancel_paused_direct_stream(int(st["storage_id"]))
            except Exception:
                pass
        with self.state_lock:
            self._bump_event(notice="Приостановленная передача отменена", error="")
        return {"ok": True}

    # ---- Drag-and-drop streaming upload (browser File -> HTTP body -> MTP) ----

    def prepare_stream_upload(
        self, storage_id: Optional[int], parent_handle: int, name: str, direct: bool,
        target: Any = "nand",
    ) -> Tuple[int, int, str]:
        """Validate a dropped-file upload before its body is consumed. Returns (storage, parent, name)."""
        name = sanitized_mtp_name(sanitize_remote_name(name))
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        if direct:
            target = normalize_direct_target(target)
            if not is_direct_install_name(name):
                raise MtpError(f"Прямая установка поддерживает только .nup/.nsp/.nsz/.xci/.xcz: {name}")
            st_objs = self.client.get_storages()
            self._sync_device_classification(st_objs)
            if self._is_dbi_connected() and name.lower().endswith(".nup"):
                raise MtpError(
                    "DBI (Switch 1) не поддерживает файлы .nup (Switch 2). Выберите .nsp, .nsz, .xci или .xcz."
                )
            st_stream = _find_direct_storage(st_objs, target)
            if st_stream is None:
                raise MtpError(SD_DIRECT_MISSING if target == "sd" else NAND_DIRECT_MISSING)
            return st_stream.storage_id, ROOT_PARENT, name
        if storage_id is None:
            raise MtpError("Не указано хранилище Switch 2")
        return int(storage_id), int(parent_handle), name

    def stream_upload(
        self,
        storage_id: int,
        parent_handle: int,
        name: str,
        reader: "HttpBodyReader",
        direct: bool = False,
        wait_timeout: float = 6 * 3600.0,
    ) -> Dict[str, Any]:
        """
        Send a dropped file straight from the HTTP request body to the Switch 2 over MTP,
        without writing a temporary copy on the Mac and without loading it into RAM.
        Waits (FIFO-ish) while another transfer is running.
        """
        deadline = time.monotonic() + wait_timeout
        while True:
            with self.state_lock:
                if self._shutdown.is_set():
                    raise MtpError("OunceVault MTP завершает работу")
                if not self.transfer_active and not self.transfer_queue and not self._stream_claimed:
                    self._stream_claimed = True
                    self.transfer_active = True
                    self.transfer_direction = "upload"
                    self.transfer_file = name
                    self.transfer_done = 0
                    self.transfer_total = reader.length
                    self.transfer_mbps = 0.0
                    self.transfer_eta = 0.0
                    self.last_error = ""
                    self.cancel_event.clear()
                    break
            if time.monotonic() > deadline:
                raise MtpError("Другая передача не завершилась вовремя")
            time.sleep(0.1)

        try:
            if not self.client.connected:
                raise MtpError("Switch 2 не подключён")
            handle = self.client.send_stream(
                storage_id=storage_id,
                parent_handle=parent_handle,
                filename=sanitized_mtp_name(name),
                stream=reader,
                total_size=reader.length,
                progress_cb=self._on_progress,
                cancel_event=self.cancel_event,
            )
            if not reader.complete:
                raise MtpError("Передача из браузера оборвалась")
            with self.state_lock:
                remote_name = sanitize_mtp_filename(name)
                if direct:
                    self.last_notice = f"Прямая установка завершена: {remote_name}"
                else:
                    self.last_notice = f"Загружено на Switch 2: {remote_name}"
            return {"ok": True, "handle": handle, "name": remote_name, "size": reader.length, "direct": direct}
        except MtpCancelled:
            with self.state_lock:
                self.last_notice = "Передача отменена"
            raise
        except Exception as exc:
            with self.state_lock:
                self.last_error = f"Ошибка передачи ({name}): {exc}"
            raise
        finally:
            with self.state_lock:
                self._stream_claimed = False
                if not self.transfer_queue:
                    self.transfer_active = False
            self._job_signal.set()

    def cancel_transfers(self) -> Dict[str, Any]:
        with self.state_lock:
            self.transfer_queue.clear()
            self.cancel_event.set()
            self.last_notice = "Запрошена отмена передачи..."
        return {"ok": True}

    def _on_progress(self, done: int, total: int, mbps: float, eta: float) -> None:
        with self.state_lock:
            self.transfer_done = done
            self.transfer_total = total
            self.transfer_mbps = mbps
            self.transfer_eta = eta

    @staticmethod
    def _fmt_turbo_size(n: int) -> str:
        if n >= 1024 * 1024 * 1024:
            return f"{n / (1024 * 1024 * 1024):.2f} GB"
        if n >= 1024 * 1024:
            return f"{n / (1024 * 1024):.1f} MB"
        if n >= 1024:
            return f"{n / 1024:.1f} KB"
        return f"{n} B"

    def _sync_device_classification(self, st_objs: Optional[List[Any]] = None) -> None:
        usb_product = str(getattr(getattr(self.client, "transport", None), "usb_product", "") or "")
        classified = classify_ouncevault_console(getattr(self.client, "device_info", None), st_objs, usb_product)
        self._device_kind = classified["device_kind"]
        self._device_label = classified["device_label"]
        self._is_dbi = bool(classified.get("is_dbi"))
        self._is_ouncevault = bool(classified.get("is_ouncevault"))

    def _is_dbi_connected(self) -> bool:
        if getattr(self, "_is_dbi", False) or getattr(self, "_device_kind", "") == "dbi":
            return True
        if hasattr(self.client, "is_dbi_device"):
            try:
                return bool(self.client.is_dbi_device())
            except Exception:
                return False
        return False

    def _is_ouncevault_connected(self) -> bool:
        if self._is_dbi_connected() or getattr(self, "_device_kind", "") == "generic":
            return False
        if getattr(self, "_is_ouncevault", False) or getattr(self, "_device_kind", "") in ("switch1", "switch2"):
            return True
        if hasattr(self.client, "is_ouncevault_device"):
            try:
                return bool(self.client.is_ouncevault_device())
            except Exception:
                return False
        return False

    def _upload_item_recursive(
        self, storage_id: int, parent_handle: int, local_path: str, direct_target: str = ""
    ) -> Optional[Dict[str, Any]]:
        if os.path.isdir(local_path):
            is_direct = bool(direct_target) or (storage_id in self._direct_storage_ids)
            if (not is_direct) and self._is_ouncevault_connected() and hasattr(self.client, "send_folder_turbo"):
                plan = plan_turbo_folder(local_path)
                if plan.total_files >= TURBO_FOLDER_MIN_FILES:
                    label = (
                        f"Turbo Folder: {plan.total_files:,} files "
                        f"({self._fmt_turbo_size(plan.total_payload_bytes)}) — single stream"
                    )
                    with self.state_lock:
                        self.transfer_file = label
                        self.transfer_phase = "transferring"
                        self.transfer_done = 0
                        self.transfer_total = plan.total_stream_bytes
                        self.transfer_mbps = 0.0
                        self.transfer_eta = 0.0
                    try:
                        res = self.client.send_folder_turbo(
                            storage_id=storage_id,
                            parent_handle=parent_handle,
                            local_dir=local_path,
                            plan=plan,
                            progress_cb=self._on_progress,
                            cancel_event=self.cancel_event,
                        )
                        with self.state_lock:
                            self.last_notice = (
                                f"Turbo Folder: {plan.total_files:,} files "
                                f"({self._fmt_turbo_size(plan.total_payload_bytes)}) загружены одним потоком"
                            )
                        return res
                    except MtpCancelled:
                        raise
                    except Exception as exc:
                        with self.state_lock:
                            self.last_notice = (
                                f"Turbo Folder отклонён ({exc}) — переключаюсь на обычную загрузку по файлам..."
                            )
                        # Best-effort cleanup if an older build created a literal .ov_turbo_upload.ovpack file
                        try:
                            rem_entries = self.client.list_dir(storage_id, parent_handle)
                            leftover = next(
                                (e for e in rem_entries if (not e.is_folder) and e.name == TURBO_FOLDER_FILENAME),
                                None,
                            )
                            if leftover is not None:
                                self.client.delete_object(leftover.handle)
                        except Exception:
                            pass

            name = sanitized_mtp_name(os.path.basename(local_path.rstrip(os.sep)), is_dir=True)
            entries = self.client.list_dir(storage_id, parent_handle)
            existing = next((e for e in entries if e.is_folder and e.name == name), None)
            folder_h = existing.handle if existing else self.client.create_folder(storage_id, parent_handle, name)
            last_res = None
            for item in sorted(os.listdir(local_path)):
                if item.startswith("."):
                    continue
                if self.cancel_event.is_set():
                    raise MtpCancelled("Передача отменена пользователем")
                last_res = self._upload_item_recursive(storage_id, folder_h, os.path.join(local_path, item))
            return last_res
        else:
            name = os.path.basename(local_path)
            total = os.path.getsize(local_path)
            is_direct = bool(direct_target) or (storage_id in self._direct_storage_ids)
            target = direct_target or self._direct_storage_ids.get(storage_id, "")
            remote_name = sanitized_mtp_name(name)
            with self.state_lock:
                self.transfer_file = name
                self.transfer_phase = "transferring"
                self.transfer_done = 0
                self.transfer_total = total
                self.transfer_mbps = 0.0
                self.transfer_eta = 0.0
                self._active_resume_meta = {
                    "kind": "direct-install" if is_direct else "upload",
                    "local_path": local_path,
                    "storage_id": storage_id,
                    "parent_handle": parent_handle,
                    "remote_name": remote_name,
                    "target": target,
                    "total_size": total,
                    "bytes_done": 0,
                    "status": "active",
                }
            use_ov = self._is_ouncevault_connected()
            if is_direct and not use_ov:
                if self._is_dbi_connected() and remote_name.lower().endswith(".nup"):
                    raise MtpError(
                        "DBI (Switch 1) не поддерживает файлы .nup (Switch 2). Используйте .nsp, .nsz, .xci или .xcz."
                    )
                h = self.client.send_file(
                    storage_id=storage_id,
                    parent_handle=ROOT_PARENT,
                    local_path=local_path,
                    remote_name=remote_name,
                    progress_cb=self._on_progress,
                    cancel_event=self.cancel_event,
                )
                res = {"handle": h, "name": remote_name, "size": total, "resumed_from": 0, "sha256": "", "verified": False}
            elif is_direct and hasattr(self.client, "send_direct_nup_resumable"):
                res = self.client.send_direct_nup_resumable(
                    storage_id=storage_id,
                    local_path=local_path,
                    remote_name=remote_name,
                    progress_cb=self._on_progress,
                    cancel_event=self.cancel_event,
                    phase_cb=self._set_phase,
                )
            elif use_ov and hasattr(self.client, "send_file_resumable"):
                res = self.client.send_file_resumable(
                    storage_id=storage_id,
                    parent_handle=parent_handle,
                    local_path=local_path,
                    remote_name=remote_name,
                    progress_cb=self._on_progress,
                    cancel_event=self.cancel_event,
                    phase_cb=self._set_phase,
                )
            else:
                h = self.client.send_file(
                    storage_id=storage_id,
                    parent_handle=parent_handle,
                    local_path=local_path,
                    remote_name=remote_name,
                    progress_cb=self._on_progress,
                    cancel_event=self.cancel_event,
                )
                res = {"handle": h, "name": remote_name, "size": total, "resumed_from": 0, "sha256": "", "verified": False}
            return res

    def _download_dir_recursive(self, storage_id: int, folder_handle: int, local_dir: str) -> int:
        os.makedirs(local_dir, exist_ok=True)
        count = 0
        entries = self.client.list_dir(storage_id, folder_handle)
        for e in entries:
            if self.cancel_event.is_set():
                raise MtpCancelled("Скачивание отменено пользователем")
            safe_name = safe_backup_component(e.name)
            if not safe_name:
                continue
            dst = os.path.join(local_dir, safe_name)
            if e.is_folder:
                count += self._download_dir_recursive(storage_id, e.handle, dst)
            else:
                with self.state_lock:
                    self.transfer_file = safe_name
                    self.transfer_phase = "transferring"
                    self.transfer_done = 0
                    self.transfer_total = e.size
                self.client.get_file(
                    handle=e.handle,
                    local_path=dst,
                    progress_cb=self._on_progress,
                    cancel_event=self.cancel_event,
                )
                count += 1
        return count


    # ---- Full SD card backup -------------------------------------------------

    def find_sd_storage_id(self, requested: Optional[int] = None) -> Tuple[int, str]:
        storages = self.client.get_storages()
        if requested is not None:
            for st in storages:
                if st.storage_id == requested:
                    if is_root_user_nand_storage(st) or is_stream_storage_desc(st.description or ""):
                        raise MtpError("Бэкап SD можно делать только с хранилища «2: SD Card», не с Root USER NAND и не с Direct NUP")
                    return st.storage_id, st.description
            raise MtpError(f"Хранилище 0x{requested:08X} не найдено на Switch 2")
        for st in storages:
            if is_root_user_nand_storage(st):
                continue
            desc = (st.description or "").lower()
            vol = (st.volume_label or "").lower()
            if is_stream_storage_desc(desc):
                continue
            if "sd card" in desc or vol.startswith("sdmc"):
                return st.storage_id, st.description
        for st in storages:
            if is_root_user_nand_storage(st):
                continue
            desc = (st.description or "").lower()
            vol = (st.volume_label or "").lower()
            if is_stream_storage_desc(desc):
                continue
            if "sd" in desc or vol.startswith("sdmc"):
                return st.storage_id, st.description
        raise MtpError("На Switch 2 не найдено хранилище «SD Card». Вставлена ли microSD?")

    def enqueue_sd_backup(
        self, dest_dir: str, storage_id: Optional[int] = None, skip_existing: bool = True
    ) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        dest_dir = (dest_dir or "").strip()
        if not dest_dir:
            raise MtpError("Не указана папка для бэкапа на Mac")
        dest_dir = os.path.abspath(os.path.expanduser(dest_dir))
        if os.path.exists(dest_dir) and not os.path.isdir(dest_dir):
            raise MtpError(f"Путь существует и не является папкой: {dest_dir}")
        with self.state_lock:
            if self.transfer_active or self.transfer_queue or self._stream_claimed:
                raise MtpError("Идёт другая передача — дождитесь её завершения или отмените её")
        sid, desc = self.find_sd_storage_id(storage_id)
        try:
            os.makedirs(dest_dir, exist_ok=True)
        except OSError as exc:
            raise MtpError(f"Не удалось создать папку {dest_dir}: {exc}") from exc
        if not os.access(dest_dir, os.W_OK):
            raise MtpError(f"Нет прав на запись в папку {dest_dir}")
        with self.state_lock:
            if self.transfer_active or self.transfer_queue or self._stream_claimed:
                raise MtpError("Идёт другая передача — дождитесь её завершения или отмените её")
            self._backup_seq += 1
            self.backup = {
                "id": self._backup_seq,
                "phase": "queued",
                "message": "Бэкап SD-карты поставлен в очередь...",
                "storage_id": sid,
                "storage_desc": desc,
                "dest_dir": dest_dir,
                "skip_existing": bool(skip_existing),
                "total_files": 0,
                "done_files": 0,
                "skipped_files": 0,
                "failed_files": 0,
                "failed_list": [],
                "total_dirs": 0,
                "total_bytes": 0,
                "done_bytes": 0,
                "speed_bps": 0.0,
                "current_file": "",
                "summary": "",
                "error": "",
            }
            self.transfer_queue.append(
                TransferJob(
                    direction="backup",
                    label="Бэкап всей SD-карты",
                    storage_id=sid,
                    local_path=dest_dir,
                    skip_existing=bool(skip_existing),
                )
            )
            self.cancel_event.clear()
            self._job_signal.set()
            return {"ok": True, "dest_dir": dest_dir, "storage_id": sid, "backup_id": self._backup_seq}

    def _bk_update(self, **kw: Any) -> None:
        with self.state_lock:
            if self.backup is None:
                return
            self.backup.update(kw)
            msg = self.backup.get("message")
            if "message" in kw and msg:
                self.transfer_file = msg if self.backup["phase"] == "scanning" else self.transfer_file

    def _run_sd_backup(self, job: TransferJob) -> None:
        dest_dir = job.local_path
        sid = job.storage_id
        cancel = self.cancel_event
        self._bk_update(phase="scanning", message="Сканирование SD-карты: найдено 0 файлов (0 Б)...")
        with self.state_lock:
            self.transfer_direction = "backup"
            self.transfer_file = "Сканирование SD-карты..."
            self.transfer_done = 0
            self.transfer_total = 0

        dirs: List[str] = []
        files: List[Tuple[int, str, int]] = []
        failed: List[Dict[str, str]] = []
        total_bytes = 0
        scanned_files = 0
        last_scan_ui = 0.0

        # Phase 1: scan (iterative DFS; keeps empty directories)
        stack: List[Tuple[int, str]] = [(ROOT_PARENT, "")]
        while stack:
            if cancel.is_set():
                raise MtpCancelled("Бэкап отменён пользователем")
            parent_handle, rel_dir = stack.pop()
            try:
                entries = self.client.list_dir(sid, parent_handle)
            except MtpCancelled:
                raise
            except Exception as exc:
                if parent_handle == ROOT_PARENT:
                    raise MtpError(f"Не удалось прочитать корень SD-карты: {exc}") from exc
                failed.append({"path": rel_dir + "/", "error": f"Не удалось прочитать папку: {exc}"})
                continue
            subdirs = []
            for e in entries:
                comp = safe_backup_component(e.name)
                if comp is None:
                    failed.append({"path": (rel_dir + "/" if rel_dir else "") + repr(e.name),
                                   "error": "Недопустимое имя на SD-карте (пропущено)"})
                    continue
                rel = comp if not rel_dir else rel_dir + "/" + comp
                if e.is_folder:
                    dirs.append(rel)
                    subdirs.append((e.handle, rel))
                else:
                    size = int(e.size or 0)
                    files.append((e.handle, rel, size))
                    total_bytes += size
                    scanned_files += 1
            # reverse so that listing order is preserved by the LIFO stack
            stack.extend(reversed(subdirs))
            now = time.monotonic()
            if now - last_scan_ui >= 0.2:
                last_scan_ui = now
                self._bk_update(
                    total_files=scanned_files, total_dirs=len(dirs), total_bytes=total_bytes,
                    message=f"Сканирование SD-карты: найдено {fmt_int_ru(scanned_files)} файлов ({fmt_size_ru(total_bytes)})...",
                )

        self._bk_update(
            total_files=scanned_files, total_dirs=len(dirs), total_bytes=total_bytes,
            message=f"Сканирование завершено: {fmt_int_ru(scanned_files)} файлов ({fmt_size_ru(total_bytes)})",
        )

        # Create the directory tree (including empty directories)
        for rel in dirs:
            if cancel.is_set():
                raise MtpCancelled("Бэкап отменён пользователем")
            d = os.path.join(dest_dir, *rel.split("/"))
            try:
                if not path_inside(dest_dir, d):
                    failed.append({"path": rel + "/", "error": "Путь выходит за пределы папки бэкапа (пропущено)"})
                    continue
                os.makedirs(d, exist_ok=True)
            except OSError as exc:
                failed.append({"path": rel + "/", "error": f"Не удалось создать папку: {exc}"})

        # Decide what still needs downloading (smart resume)
        plan: List[Tuple[int, str, int, str, bool]] = []
        remaining = 0
        skipped = 0
        done_files = 0
        done_bytes = 0
        for handle, rel, size in files:
            dst = os.path.join(dest_dir, *rel.split("/"))
            skip = False
            if job.skip_existing:
                try:
                    skip = os.path.isfile(dst) and not os.path.islink(dst) and os.path.getsize(dst) == size
                except OSError:
                    skip = False
            plan.append((handle, rel, size, dst, skip))
            if skip:
                skipped += 1
            else:
                remaining += size
                # stale partial from a killed previous run
                part = dst + ".ovpart"
                if os.path.exists(part):
                    try:
                        os.remove(part)
                    except OSError:
                        pass

        # Free space check (leave a tiny margin for filesystem overhead)
        try:
            free = shutil.disk_usage(dest_dir).free
        except OSError:
            free = None
        if free is not None and remaining > 0 and free < remaining:
            raise MtpError(
                f"Недостаточно места на Mac: для бэкапа нужно {fmt_size_ru(remaining)}, "
                f"а свободно только {fmt_size_ru(free)} в {dest_dir}. "
                f"Выберите другой диск (например, внешний) или освободите место."
            )

        self._bk_update(phase="downloading", skipped_files=skipped)
        with self.state_lock:
            self.transfer_total = total_bytes

        dl_start = time.monotonic()
        downloaded_bytes = 0  # bytes actually pulled over USB (for speed)

        for handle, rel, size, dst, skip in plan:
            if cancel.is_set():
                raise MtpCancelled("Бэкап отменён пользователем")
            if skip:
                done_files += 1
                done_bytes += size
                self._bk_progress(done_bytes, total_bytes, downloaded_bytes, dl_start, done_files, skipped, len(failed), rel)
                continue

            base_done = done_bytes

            def _cb(received: int, total: int, mbps: float, eta: float, _base=base_done, _rel=rel) -> None:
                self._bk_progress(_base + received, total_bytes, downloaded_bytes + received, dl_start,
                                  done_files, skipped, len(failed), _rel)

            self._bk_update(current_file=rel, message=rel)
            with self.state_lock:
                self.transfer_file = rel
            part = dst + ".ovpart"
            try:
                if not path_inside(dest_dir, dst):
                    raise MtpError("Путь выходит за пределы папки бэкапа (пропущено)")
                parent = os.path.dirname(dst)
                if parent and not os.path.isdir(parent):
                    os.makedirs(parent, exist_ok=True)
                if os.path.isdir(dst):
                    raise MtpError("На Mac по этому пути уже есть папка с таким именем")
                self.client.get_file(handle=handle, local_path=dst, progress_cb=_cb, cancel_event=cancel)
                got = os.path.getsize(dst) if os.path.exists(dst) else -1
                if got != size:
                    try:
                        if os.path.exists(dst):
                            os.remove(dst)
                    except OSError:
                        pass
                    raise MtpError(f"Размер не совпал: получено {got} из {size} байт")
                downloaded_bytes += size
                done_files += 1
            except MtpCancelled:
                raise
            except Exception as exc:
                if cancel.is_set():
                    raise MtpCancelled("Бэкап отменён пользователем")
                failed.append({"path": rel, "error": str(exc)})
                done_files += 1
            finally:
                if os.path.exists(part):
                    try:
                        os.remove(part)
                    except OSError:
                        pass
            done_bytes += size
            self._bk_progress(done_bytes, total_bytes, downloaded_bytes, dl_start, done_files, skipped, len(failed), rel)

        elapsed = max(1e-6, time.monotonic() - dl_start)
        ok_files = len(files) - skipped - sum(1 for f in failed if not f["path"].endswith("/"))
        summary = (
            f"Бэкап SD завершён: {fmt_int_ru(len(files))} файлов ({fmt_size_ru(total_bytes)}) в {dest_dir}, "
            f"скачано {fmt_int_ru(max(0, ok_files))}, пропущено {fmt_int_ru(skipped)}, ошибок {fmt_int_ru(len(failed))}"
        )
        if failed:
            summary += ". НЕ все файлы сохранены — проверьте список ошибок перед заменой SD-карты!"
        self._bk_update(
            phase="done", done_files=done_files, skipped_files=skipped, failed_files=len(failed),
            failed_list=failed[:500], done_bytes=total_bytes if not failed else done_bytes,
            speed_bps=downloaded_bytes / elapsed, current_file="", summary=summary, message=summary,
        )
        with self.state_lock:
            self.transfer_done = self.backup["done_bytes"] if self.backup else total_bytes
            self.transfer_total = total_bytes
            if failed:
                self.last_error = summary
                self.last_notice = ""
            else:
                self.last_notice = summary
                self.last_error = ""

    def _bk_progress(self, done_bytes: int, total_bytes: int, downloaded: int, dl_start: float,
                     done_files: int, skipped: int, failed_n: int, rel: str) -> None:
        elapsed = max(1e-6, time.monotonic() - dl_start)
        bps = downloaded / elapsed
        with self.state_lock:
            self.transfer_done = done_bytes
            self.transfer_total = total_bytes
            self.transfer_mbps = bps / (1024 * 1024)
            remaining = max(0, total_bytes - done_bytes)
            self.transfer_eta = remaining / bps if bps > 0 else 0.0
            if self.backup is not None:
                self.backup.update(
                    done_bytes=done_bytes, total_bytes=total_bytes, speed_bps=bps,
                    done_files=done_files, skipped_files=skipped, failed_files=failed_n,
                )

    def _bk_finish_abnormal(self, phase: str, text: str) -> None:
        with self.state_lock:
            if self.backup is not None:
                self.backup.update(phase=phase, message=text, summary=text, current_file="")
                if phase == "error":
                    self.backup["error"] = text


    def _run_direct_bundle(self, job: TransferJob) -> None:
        items = list(job.bundle_items or [])
        total_items = len(items)
        total_bytes = sum(it.size for it in items)
        succeeded_items: List[DirectInstallItem] = []
        failed_items: List[Dict[str, Any]] = []
        completed_bytes = 0

        with self.state_lock:
            self.direct_bundle = {
                "phase": "installing",
                "target": job.direct_target or "nand",
                "total_items": total_items,
                "done_items": 0,
                "succeeded": 0,
                "failed": 0,
                "failed_items": [],
                "counts": {
                    "base": sum(1 for it in items if it.phase == PHASE_BASE),
                    "update": sum(1 for it in items if it.phase == PHASE_UPDATE),
                    "dlc": sum(1 for it in items if it.phase == PHASE_DLC),
                },
                "current_index": 0,
                "current_phase": "",
                "current_file": "",
                "total_bytes": total_bytes,
                "done_bytes": 0,
                "summary": "",
            }

        for idx, item in enumerate(items, start=1):
            if self.cancel_event.is_set():
                raise MtpCancelled("Передача отменена пользователем")
            if idx > 1 and self.direct_bundle_pace_sec > 0:
                if self.cancel_event.wait(timeout=self.direct_bundle_pace_sec):
                    raise MtpCancelled("Передача отменена пользователем")

            item_label = f"[{idx}/{total_items} {item.phase_label}] {item.name}"
            with self.state_lock:
                self.transfer_file = item_label
                self.transfer_phase = "transferring"
                self.transfer_done = 0
                self.transfer_total = item.size
                self.transfer_mbps = 0.0
                self.transfer_eta = 0.0
                if self.direct_bundle is not None:
                    self.direct_bundle.update(
                        current_index=idx,
                        current_phase=item.phase_label,
                        current_file=item.name,
                        done_bytes=completed_bytes,
                    )

            base_done = completed_bytes

            def _bundle_prog(done: int, total: int, mbps: float, eta: float, _base=base_done) -> None:
                with self.state_lock:
                    self.transfer_done = done
                    self.transfer_total = total
                    self.transfer_mbps = mbps
                    self.transfer_eta = eta
                    if self.direct_bundle is not None:
                        self.direct_bundle["done_bytes"] = _base + done

            try:
                use_ov = self._is_ouncevault_connected()
                if use_ov and hasattr(self.client, "send_direct_nup_resumable"):
                    self.client.send_direct_nup_resumable(
                        storage_id=job.storage_id,
                        local_path=item.path,
                        remote_name=sanitized_mtp_name(item.name),
                        progress_cb=_bundle_prog,
                        cancel_event=self.cancel_event,
                        phase_cb=self._set_phase,
                    )
                elif use_ov and hasattr(self.client, "send_file_resumable"):
                    self.client.send_file_resumable(
                        storage_id=job.storage_id,
                        parent_handle=ROOT_PARENT,
                        local_path=item.path,
                        remote_name=sanitized_mtp_name(item.name),
                        progress_cb=_bundle_prog,
                        cancel_event=self.cancel_event,
                        phase_cb=self._set_phase,
                    )
                else:
                    if self._is_dbi_connected() and item.name.lower().endswith(".nup"):
                        raise MtpError(
                            "DBI (Switch 1) не поддерживает файлы .nup (Switch 2). Используйте .nsp, .nsz, .xci или .xcz."
                        )
                    self.client.send_file(
                        storage_id=job.storage_id,
                        parent_handle=ROOT_PARENT,
                        local_path=item.path,
                        remote_name=sanitized_mtp_name(item.name),
                        progress_cb=_bundle_prog,
                        cancel_event=self.cancel_event,
                    )
                succeeded_items.append(item)
            except MtpCancelled:
                with self.state_lock:
                    if self.direct_bundle is not None:
                        self.direct_bundle["phase"] = "cancelled"
                raise
            except Exception as exc:
                if self.cancel_event.is_set():
                    raise MtpCancelled("Передача отменена пользователем")
                failed_items.append({
                    "name": item.name,
                    "phase": item.phase_label,
                    "error": str(exc),
                })
                if not self.client.connected:
                    for rem in items[idx:]:
                        failed_items.append({
                            "name": rem.name,
                            "phase": rem.phase_label,
                            "error": "Switch 2 отключён",
                        })
                    completed_bytes = total_bytes
                    break
            completed_bytes += item.size
            with self.state_lock:
                if self.direct_bundle is not None:
                    self.direct_bundle.update(
                        done_items=len(succeeded_items) + len(failed_items),
                        succeeded=len(succeeded_items),
                        failed=len(failed_items),
                        failed_items=list(failed_items),
                        done_bytes=min(total_bytes, completed_bytes),
                    )

        summary = format_direct_bundle_summary(succeeded_items, failed_items, total_items)
        with self.state_lock:
            self.paused_transfer = None
            self._save_resume_state(None)
            self.transfer_done = total_bytes if not failed_items else min(total_bytes, completed_bytes)
            self.transfer_total = total_bytes
            if self.direct_bundle is not None:
                self.direct_bundle.update(
                    phase="done",
                    done_items=len(succeeded_items) + len(failed_items),
                    succeeded=len(succeeded_items),
                    failed=len(failed_items),
                    failed_items=list(failed_items),
                    done_bytes=total_bytes if not failed_items else min(total_bytes, completed_bytes),
                    summary=summary,
                )
            if failed_items:
                self._bump_event(notice="" if not succeeded_items else summary, error=summary)
            else:
                self._bump_event(notice=summary, error="")

    def _worker_loop(self) -> None:
        while not self._shutdown.is_set():
            self._job_signal.wait(timeout=0.5)
            self._job_signal.clear()
            while not self._shutdown.is_set():
                with self.state_lock:
                    if self._stream_claimed:
                        # A drag-and-drop stream upload owns the USB link; retry later.
                        break
                    if not self.transfer_queue:
                        self.transfer_active = False
                        break
                    job = self.transfer_queue.popleft()
                    self.transfer_active = True
                    self.transfer_direction = job.direction
                    self.transfer_file = job.label
                    self.transfer_done = 0
                    self.transfer_total = 0
                    self.transfer_mbps = 0.0
                    self.transfer_eta = 0.0
                    self.last_error = ""

                self._active_resume_meta = None
                try:
                    if job.direction == "backup":
                        self._run_sd_backup(job)
                        with self.state_lock:
                            self._event_seq += 1
                    elif job.direction == "direct_bundle":
                        self._run_direct_bundle(job)
                    elif job.direction == "upload":
                        res = self._upload_item_recursive(
                            job.storage_id, job.parent_handle, job.local_path, direct_target=job.direct_target
                        )
                        with self.state_lock:
                            self.paused_transfer = None
                            self._save_resume_state(None)
                            if res and res.get("verified"):
                                self.last_verified = {
                                    "name": res.get("name", job.label),
                                    "sha256": res.get("sha256", ""),
                                    "resumed_from": int(res.get("resumed_from", 0)),
                                }
                                resumed_txt = (
                                    f" (продолжено с {fmt_size_ru(res['resumed_from'])})"
                                    if res.get("resumed_from", 0) > 0 else ""
                                )
                                self._bump_event(
                                    notice=f"✓ Проверено (SHA-256 совпал): {job.label}{resumed_txt}",
                                    error="",
                                )
                            else:
                                self.last_verified = None
                                self._bump_event(notice=f"Загружено на Switch 2: {job.label}", error="")
                    elif job.direction == "download_dir":
                        n_files = self._download_dir_recursive(job.storage_id, job.remote_handle, job.local_path)
                        with self.state_lock:
                            self._bump_event(
                                notice=f"Скачана папка «{job.label}» ({n_files} файл.) на Mac",
                                error="",
                            )
                    else:
                        with self.state_lock:
                            self.transfer_phase = "transferring"
                            self._active_resume_meta = {
                                "kind": "download",
                                "local_path": job.local_path,
                                "storage_id": job.storage_id,
                                "remote_handle": job.remote_handle,
                                "remote_name": job.remote_name,
                                "total_size": 0,
                                "bytes_done": 0,
                                "status": "active",
                            }
                        rx = self.client.get_file(
                            handle=job.remote_handle,
                            local_path=job.local_path,
                            progress_cb=self._on_progress,
                            cancel_event=self.cancel_event,
                        )
                        with self.state_lock:
                            self.paused_transfer = None
                            self._save_resume_state(None)
                            self._bump_event(
                                notice=f"Скачано на Mac: {job.label} ({fmt_size_ru(rx)})",
                                error="",
                            )
                except MtpCancelled:
                    with self.state_lock:
                        self.transfer_queue.clear()
                        self.paused_transfer = None
                        self._save_resume_state(None)
                        self._bump_event(notice="Передача отменена", error="")
                    if job.direction == "backup":
                        self._bk_finish_abnormal(
                            "canceled",
                            "Бэкап SD отменён. Уже скачанные файлы сохранены — запустите бэкап снова в ту же папку, "
                            "и они будут пропущены (докачка).",
                        )
                        with self.state_lock:
                            self._bump_event(notice=self.backup["summary"] if self.backup else "Бэкап отменён")
                except MtpIntegrityError as exc:
                    with self.state_lock:
                        self.transfer_queue.clear()
                        self._bump_event(error=str(exc))
                except Exception as exc:
                    with self.state_lock:
                        meta = getattr(self, "_active_resume_meta", None)
                        if meta and job.direction in ("upload", "download"):
                            meta["bytes_done"] = self.transfer_done
                            if self.transfer_total > 0:
                                meta["total_size"] = self.transfer_total
                            meta["status"] = "paused"
                            meta["error"] = str(exc)
                            self.paused_transfer = dict(meta)
                            self._save_resume_state(self.paused_transfer)
                        self._bump_event(error=f"Ошибка передачи ({job.label}): {exc}")
                        self.transfer_queue.clear()
                    if job.direction == "backup":
                        self._bk_finish_abnormal("error", f"Бэкап SD остановлен: {exc}")
                        with self.state_lock:
                            self._bump_event(error=self.backup["summary"] if self.backup else str(exc))
                finally:
                    with self.state_lock:
                        self.transfer_phase = ""
                        self._active_resume_meta = None
                        if not self.transfer_queue and not self._stream_claimed:
                            self.transfer_active = False


STREAM_READ_CHUNK = 4 * 1024 * 1024


class HttpBodyReader:
    """
    File-like reader over an HTTP request body of a known length (Content-Length).

    Never buffers more than one read request in memory, and always returns exactly the
    requested number of bytes unless the client closed the connection early, so
    MtpClient.send_stream keeps its exact 4 MiB USB Bulk framing even if the browser /
    socket delivers the body in small pieces.
    """

    def __init__(self, rfile: Any, length: int):
        self._rfile = rfile
        self.length = int(length)
        self.remaining = int(length)
        self.bytes_read = 0

    def read(self, n: int = -1) -> bytes:
        if self.remaining <= 0:
            return b""
        if n is None or n < 0 or n > self.remaining:
            n = self.remaining
        if n <= 0:
            return b""
        buf = bytearray()
        while len(buf) < n:
            want = min(n - len(buf), STREAM_READ_CHUNK)
            try:
                part = self._rfile.read(want)
            except (OSError, ValueError):
                break
            if not part:
                break
            buf += part
        got = len(buf)
        self.remaining -= got
        self.bytes_read += got
        return bytes(buf)

    @property
    def complete(self) -> bool:
        return self.remaining == 0



def is_root_user_nand_storage(st: Any) -> bool:
    """True for the opt-in '5: Root USER NAND (user:/)' storage. Never an SD or Direct NUP target."""
    desc = (getattr(st, "description", "") or "").lower()
    vol = (getattr(st, "volume_label", "") or "").lower()
    blob = desc + " " + vol
    if "direct nup" in blob or "direct game" in blob or "direct install" in blob:
        return False
    return "root user nand" in blob or "user:/" in blob


def is_stream_storage_desc(desc: str) -> bool:
    d = (desc or "").lower()
    return (
        "direct nup" in d
        or "direct game" in d
        or "direct install" in d
        or "microsd install" in d
        or "nand install" in d
        or "sd install" in d
        or ("stream" in d and ("nup" in d or "game" in d or "install" in d))
    )


SD_DIRECT_MISSING = (
    "На Switch 2 не найдено хранилище Direct NUP → SD Card. "
    "Обновите OunceVault_v2b.nro на консоли или выберите NAND."
)
NAND_DIRECT_MISSING = "На Switch 2 не найдено хранилище '3: Direct NUP Install (Stream)'. Обновите OunceVault."


def normalize_direct_target(target: Any) -> str:
    """'nand' (default) or 'sd'. Raises MtpError for anything else."""
    if target is None:
        return "nand"
    t = str(target).strip().lower()
    if t in ("", "nand", "system", "internal"):
        return "nand"
    if t in ("sd", "sdcard", "sd_card", "sd-card", "microsd"):
        return "sd"
    raise MtpError(f"Неизвестное место установки: {target} (ожидается 'nand' или 'sd')")


def _storage_is_sd_direct(st: Any) -> bool:
    desc = (getattr(st, "description", "") or "").lower()
    vol = (getattr(st, "volume_label", "") or "").lower()
    return "sd" in desc or vol.startswith("streamsd")


def _find_direct_storage(storages: List[Any], target: str = "nand") -> Optional[Any]:
    """Find the Direct NUP Install storage for target 'nand' or 'sd'.

    nand: a Direct NUP storage that is not the SD one — matches both the new
          "3: Direct NUP Install (NAND)" and the legacy "3: Direct NUP Install (Stream)".
    sd:   the Direct NUP storage whose description contains "SD"
          ("4: Direct NUP Install (SD Card)").
    """
    target = normalize_direct_target(target)
    for st in storages or []:
        desc = (getattr(st, "description", "") or "")
        vol = (getattr(st, "volume_label", "") or "")
        if not (is_stream_storage_desc(desc) or is_stream_storage_desc(vol)
                or vol.lower().startswith("stream")):
            continue
        is_sd = _storage_is_sd_direct(st)
        if target == "sd" and is_sd:
            return st
        if target == "nand" and not is_sd:
            return st
    return None


def safe_backup_component(name: str) -> Optional[str]:
    """Return a safe single path component for a remote SD entry name, or None if unsafe."""
    if name is None:
        return None
    n = str(name)
    if n in ("", ".", ".."):
        return None
    if "/" in n or "\\" in n or "\x00" in n:
        return None
    return n


def path_inside(base: str, path: str) -> bool:
    """True if path's parent resolves inside base (guards against symlinked folders escaping)."""
    base_r = os.path.realpath(base)
    parent_r = os.path.realpath(os.path.dirname(path))
    try:
        return os.path.commonpath([base_r, parent_r]) == base_r
    except ValueError:
        return False


def fmt_int_ru(n: int) -> str:
    return f"{int(n):,}".replace(",", " ")


def fmt_size_ru(n: int) -> str:
    n = float(n or 0)
    units = ["Б", "КБ", "МБ", "ГБ", "ТБ"]
    i = 0
    while n >= 1024 and i < len(units) - 1:
        n /= 1024
        i += 1
    if i == 0:
        return f"{int(n)} {units[i]}"
    return f"{n:.1f}".replace(".", ",") + " " + units[i]


def sanitize_remote_name(raw: str) -> str:
    """Keep only a bare file name (no directories, no traversal)."""
    name = (raw or "").replace("\\", "/").split("/")[-1].strip()
    name = name.replace("\x00", "")
    if not name or name in (".", ".."):
        raise MtpError("Недопустимое имя файла")
    return name


def list_local_dir(path_str: str) -> Dict[str, Any]:
    home = os.path.expanduser("~")
    if not path_str:
        target = home
    else:
        target = os.path.abspath(os.path.expanduser(path_str))
    if not os.path.isdir(target):
        target = home

    entries = []
    try:
        with os.scandir(target) as it:
            for de in it:
                if de.name.startswith("."):
                    continue
                try:
                    st = de.stat(follow_symlinks=True)
                    is_dir = de.is_dir(follow_symlinks=True)
                    entries.append(
                        {
                            "name": de.name,
                            "path": de.path,
                            "is_dir": is_dir,
                            "size": 0 if is_dir else st.st_size,
                            "mtime": int(st.st_mtime),
                        }
                    )
                except OSError:
                    continue
    except OSError as exc:
        raise MtpError(f"Нет доступа к папке {target}: {exc}") from exc

    entries.sort(key=lambda e: (not e["is_dir"], e["name"].lower()))

    shortcuts = [
        {"label": "Home", "path": home},
        {"label": "Desktop", "path": os.path.join(home, "Desktop")},
        {"label": "Downloads", "path": os.path.join(home, "Downloads")},
    ]
    if os.path.isdir("/Volumes"):
        shortcuts.append({"label": "/Volumes", "path": "/Volumes"})
    parent = os.path.dirname(target) if target != "/" else "/"

    return {
        "path": target,
        "parent": parent,
        "shortcuts": shortcuts,
        "entries": entries,
    }


def pick_macos_files() -> List[str]:
    if platform.system() != "Darwin":
        return []
    script = (
        'set picked to choose file with prompt "Выберите файлы для загрузки на Switch 2" '
        "with multiple selections allowed\n"
        "set out to {}\n"
        "repeat with f in picked\n"
        "  set end of out to POSIX path of f\n"
        "end repeat\n"
        'set AppleScript\'s text item delimiters to linefeed\n'
        "return out as text"
    )
    res = subprocess.run(["osascript", "-e", script], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if res.returncode != 0:
        return []
    return [line.strip() for line in res.stdout.splitlines() if line.strip()]


def make_handler(controller: AppController):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args: Any) -> None:
            return  # keep terminal clean

        def _send_json(self, obj: Any, status: int = 200) -> None:
            raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(raw)

        def _read_json(self) -> Dict[str, Any]:
            length = int(self.headers.get("Content-Length", "0") or "0")
            if length <= 0:
                return {}
            body = self.rfile.read(length)
            return json.loads(body.decode("utf-8"))

        def do_GET(self) -> None:
            parsed = urllib.parse.urlparse(self.path)
            qs = urllib.parse.parse_qs(parsed.query)
            try:
                if parsed.path in ("/", "/index.html"):
                    with open(UI_INDEX, "rb") as f:
                        html = f.read()
                    self.send_response(HTTPStatus.OK)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Content-Length", str(len(html)))
                    # Never let Safari/Chrome reuse an older index.html from cache.
                    self.send_header("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0")
                    self.send_header("Pragma", "no-cache")
                    self.send_header("Expires", "0")
                    self.end_headers()
                    self.wfile.write(html)
                elif parsed.path == "/api/version":
                    self._send_json(app_version_info())
                elif parsed.path == "/api/status":
                    self._send_json(controller.get_status())
                elif parsed.path == "/api/local":
                    path_arg = qs.get("path", [""])[0]
                    self._send_json(list_local_dir(path_arg))
                elif parsed.path == "/api/switch/ls":
                    sid = int(qs.get("storage_id", ["0"])[0], 0)
                    parent = int(qs.get("parent_handle", [str(ROOT_PARENT)])[0], 0)
                    self._send_json(controller.list_switch(sid, parent))
                else:
                    self._send_json({"error": "Not found"}, status=404)
            except Exception as exc:
                self._send_json({"error": str(exc)}, status=400)


        def _handle_stream_upload(self, parsed: urllib.parse.ParseResult) -> None:
            """
            PUT/POST /api/upload-stream?name=<file name>&storage_id=<id>&parent_handle=<h>[&direct=1]
            Body: raw file bytes, Content-Length required. Streamed in <=4 MiB pieces to MTP.
            """
            qs = urllib.parse.parse_qs(parsed.query)
            try:
                length = int(self.headers.get("Content-Length", "") or "-1")
            except ValueError:
                length = -1
            if length < 0 or self.headers.get("Transfer-Encoding"):
                self.close_connection = True
                self._send_json({"error": "Нужен заголовок Content-Length (потоковая загрузка)"}, status=411)
                return

            reader = HttpBodyReader(self.rfile, length)
            try:
                name = qs.get("name", [""])[0]
                if not name:
                    name = urllib.parse.unquote(self.headers.get("X-OV-Filename", "") or "")
                direct = qs.get("direct", ["0"])[0] in ("1", "true", "yes")
                target = qs.get("target", ["nand"])[0]
                sid_raw = qs.get("storage_id", [""])[0]
                storage_id = int(sid_raw, 0) if sid_raw else None
                parent = int(qs.get("parent_handle", [str(ROOT_PARENT)])[0] or str(ROOT_PARENT), 0)
                sid, parent, name = controller.prepare_stream_upload(storage_id, parent, name, direct, target)
            except Exception as exc:
                # Body not consumed: close the connection instead of misparsing leftover bytes.
                self.close_connection = True
                self._send_json({"error": str(exc)}, status=400)
                return

            try:
                res = controller.stream_upload(sid, parent, name, reader, direct=direct)
                self._send_json(res)
            except MtpCancelled as exc:
                self.close_connection = True
                self._send_json({"error": str(exc), "cancelled": True}, status=409)
            except Exception as exc:
                self.close_connection = True
                self._send_json({"error": str(exc)}, status=400)

        def do_PUT(self) -> None:
            parsed = urllib.parse.urlparse(self.path)
            if parsed.path == "/api/upload-stream":
                self._handle_stream_upload(parsed)
            else:
                self._send_json({"error": "Not found"}, status=404)

        def do_POST(self) -> None:
            parsed = urllib.parse.urlparse(self.path)
            if parsed.path == "/api/upload-stream":
                self._handle_stream_upload(parsed)
                return
            try:
                data = self._read_json()
                if parsed.path == "/api/connect":
                    self._send_json(controller.connect())
                elif parsed.path == "/api/disconnect":
                    self._send_json(controller.disconnect())
                elif parsed.path == "/api/release-usb":
                    self._send_json(controller.release_usb())
                elif parsed.path == "/api/pick-files":
                    self._send_json({"paths": pick_macos_files()})
                elif parsed.path == "/api/switch/mkdir":
                    self._send_json(
                        controller.mkdir_switch(
                            int(data["storage_id"]),
                            int(data.get("parent_handle", ROOT_PARENT)),
                            str(data["name"]),
                        )
                    )
                elif parsed.path == "/api/switch/move":
                    hs = data.get("object_ids", data.get("handles"))
                    tp = data.get("target_parent_id", data.get("target_parent_handle"))
                    self._send_json(
                        controller.move_switch(
                            int(data["storage_id"]),
                            handles=[int(h) for h in hs] if isinstance(hs, list) else None,
                            handle=int(data["handle"]) if data.get("handle") is not None else None,
                            target_parent_id=int(tp) if tp is not None else None,
                            target_dir=data.get("target_dir") if isinstance(data.get("target_dir"), str) else None,
                            target_storage_id=int(data["target_storage_id"]) if data.get("target_storage_id") is not None else None,
                        )
                    )
                elif parsed.path == "/api/switch/delete":
                    if "handles" in data and isinstance(data["handles"], list):
                        self._send_json(controller.delete_switch(handles=[int(h) for h in data["handles"]]))
                    else:
                        self._send_json(controller.delete_switch(handle=int(data["handle"])))
                elif parsed.path == "/api/direct-install/inspect":
                    info = inspect_direct_install_paths(list(data.get("local_paths") or []))
                    self._send_json({
                        "ok": True,
                        "game_count": info["game_count"],
                        "counts": info["counts"],
                        "direct_source_paths": info["direct_source_paths"],
                        "other_paths": info["other_paths"],
                        "items": [
                            {
                                "name": it.name,
                                "rel_path": it.rel_path,
                                "phase": it.phase_label,
                                "size": it.size,
                                "path": it.path,
                                "title_id": it.title_id_hex,
                                "version": it.version,
                            }
                            for it in info["items"]
                        ],
                    })
                elif parsed.path == "/api/direct-install":
                    self._send_json(
                        controller.enqueue_direct_nup_install(
                            list(data.get("local_paths") or []),
                            data.get("target", "nand"),
                        )
                    )
                elif parsed.path == "/api/upload":
                    self._send_json(
                        controller.enqueue_upload(
                            int(data["storage_id"]),
                            int(data.get("parent_handle", ROOT_PARENT)),
                            list(data.get("paths", [])),
                        )
                    )
                elif parsed.path == "/api/download":
                    if "items" in data and isinstance(data["items"], list):
                        self._send_json(
                            controller.enqueue_download(
                                int(data["storage_id"]),
                                local_dir=str(data["local_dir"]),
                                items=list(data["items"]),
                            )
                        )
                    else:
                        self._send_json(
                            controller.enqueue_download(
                                int(data["storage_id"]),
                                remote_handle=int(data["handle"]),
                                remote_name=str(data["name"]),
                                local_dir=str(data["local_dir"]),
                            )
                        )
                elif parsed.path == "/api/backup-sd":
                    sid_raw = data.get("storage_id", None)
                    sid = None
                    if sid_raw not in (None, ""):
                        sid = int(sid_raw, 0) if isinstance(sid_raw, str) else int(sid_raw)
                    skip = data.get("skip_existing", True)
                    if isinstance(skip, str):
                        skip = skip.strip().lower() not in ("0", "false", "no", "off")
                    self._send_json(
                        controller.enqueue_sd_backup(str(data.get("dest_dir", "") or ""), sid, bool(skip))
                    )
                elif parsed.path == "/api/transfer/cancel":
                    self._send_json(controller.cancel_transfers())
                elif parsed.path == "/api/transfer/resume":
                    self._send_json(controller.resume_paused_transfer())
                elif parsed.path == "/api/transfer/discard-resume":
                    self._send_json(controller.discard_paused_transfer())
                elif parsed.path == "/api/quit":
                    self._send_json({"ok": True})
                    def _bye():
                        time.sleep(0.15)
                        controller.stop()
                        if controller.server_ref:
                            controller.server_ref.shutdown()
                    threading.Thread(target=_bye, daemon=True).start()
                else:
                    self._send_json({"error": "Not found"}, status=404)
            except Exception as exc:
                self._send_json({"error": str(exc)}, status=400)

    return Handler


APP_NAME = "OunceVault MTP"


def app_build_id() -> str:
    """Short hash of the server + UI sources, so a launcher can detect a stale server."""
    import hashlib

    h = hashlib.sha256()
    for path in (os.path.join(BASE_DIR, "app_server.py"), os.path.join(BASE_DIR, "mtp_engine.py"), UI_INDEX):
        try:
            with open(path, "rb") as f:
                h.update(f.read())
        except OSError:
            h.update(b"missing:" + path.encode("utf-8"))
    return h.hexdigest()[:16]


def app_version_info() -> Dict[str, Any]:
    return {"app": APP_NAME, "build": app_build_id(), "pid": os.getpid(), "base_dir": BASE_DIR}


def find_free_port(preferred: int = 8765) -> int:
    for port in (preferred, 0):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            try:
                s.bind(("127.0.0.1", port))
                return s.getsockname()[1]
            except OSError:
                continue
    return 8765


def create_server(controller: Optional[AppController] = None, port: int = 0) -> ThreadingHTTPServer:
    ctrl = controller or AppController()
    actual_port = port if port != 0 else find_free_port(8765)
    srv = ThreadingHTTPServer(("127.0.0.1", actual_port), make_handler(ctrl))
    ctrl.server_ref = srv
    return srv


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="OunceVault MTP Web UI Server")
    parser.add_argument("--port", type=int, default=8765, help="Предпочитаемый локальный порт")
    parser.add_argument("--no-browser", action="store_true", help="Не открывать браузер автоматически")
    args = parser.parse_args()

    port = find_free_port(args.port)
    ctrl = AppController()
    srv = ThreadingHTTPServer(("127.0.0.1", port), make_handler(ctrl))
    ctrl.server_ref = srv

    url = f"http://127.0.0.1:{port}/"
    print(f"OunceVault MTP запущен: {url}")
    print("Нажмите Ctrl+C или кнопку «Выход» в интерфейсе для завершения.")

    if not args.no_browser:
        threading.Timer(0.4, lambda: webbrowser.open(url)).start()

    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\nЗавершение OunceVault MTP...")
    finally:
        ctrl.stop()
        srv.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
