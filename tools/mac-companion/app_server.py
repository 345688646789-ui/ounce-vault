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
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import webbrowser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Deque, Dict, List, Optional

from mtp_engine import (
    find_stream_storage,
    MtpCancelled,
    MtpClient,
    MtpDeviceNotFound,
    MtpError,
    MtpUsbBusyError,
    ROOT_PARENT,
    release_macos_ptpcamera,
)

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
UI_INDEX = os.path.join(BASE_DIR, "ui", "index.html")


@dataclasses.dataclass
class TransferJob:
    direction: str  # "upload" | "download"
    label: str
    storage_id: int
    parent_handle: int = ROOT_PARENT
    local_path: str = ""
    remote_handle: int = 0
    remote_name: str = ""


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
        self._job_signal = threading.Event()
        self._shutdown = threading.Event()
        self.server_ref: Optional[ThreadingHTTPServer] = None

        self._worker = threading.Thread(target=self._worker_loop, daemon=True)
        self._worker.start()

    def stop(self) -> None:
        self._shutdown.set()
        self.cancel_event.set()
        self._job_signal.set()
        self.client.close()

    def get_status(self) -> Dict[str, Any]:
        with self.state_lock:
            connected = self.client.connected
            dev = None
            storages = []
            stream_storage_id = None
            if connected and not self.transfer_active:
                try:
                    if self.client.device_info:
                        dev = dataclasses.asdict(self.client.device_info)
                    st_objs = self.client.get_storages()
                    st_stream = find_stream_storage(st_objs)
                    if st_stream is not None:
                        stream_storage_id = st_stream.storage_id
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
                "storages": storages,
                "stream_storage_id": stream_storage_id,
                "last_error": self.last_error,
                "last_notice": self.last_notice,
                "transfer": {
                    "active": self.transfer_active,
                    "direction": self.transfer_direction,
                    "filename": self.transfer_file,
                    "bytes_done": self.transfer_done,
                    "total_bytes": self.transfer_total,
                    "mb_per_sec": round(self.transfer_mbps, 2),
                    "eta_sec": round(self.transfer_eta, 1),
                    "queue_len": len(self.transfer_queue),
                },
            }

    def connect(self) -> Dict[str, Any]:
        with self.state_lock:
            self.last_error = ""
            self.last_notice = ""
            try:
                if self.client.connected:
                    self.client.close()
                info = self.client.connect(auto_kill_ptp=True)
                self.last_notice = f"Подключено: {info.manufacturer} {info.model}"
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
        h = self.client.create_folder(storage_id, parent_handle, name.strip())
        return {"ok": True, "handle": h}

    def delete_switch(self, handle: int) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        self.client.delete_object(handle)
        return {"ok": True}


    def enqueue_direct_nup_install(self, local_paths: List[str]) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        if not local_paths:
            raise MtpError("Не выбраны .nup файлы для прямой установки")
        for p in local_paths:
            if not os.path.isfile(p) or not p.lower().endswith(".nup"):
                raise MtpError(f"Прямая установка поддерживает только файлы .nup: {os.path.basename(p)}")
        st_stream = find_stream_storage(self.client.get_storages())
        if st_stream is None:
            raise MtpError("На Switch 2 не найдено хранилище '3: Direct NUP Install (Stream)'. Обновите OunceVault.")
        return self.enqueue_upload(st_stream.storage_id, ROOT_PARENT, local_paths)

    def enqueue_upload(self, storage_id: int, parent_handle: int, local_paths: List[str]) -> Dict[str, Any]:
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
                    )
                )
                added += 1
            if added:
                self.cancel_event.clear()
                self._job_signal.set()
        return {"ok": True, "queued": added}

    def enqueue_download(
        self, storage_id: int, remote_handle: int, remote_name: str, local_dir: str
    ) -> Dict[str, Any]:
        if not self.client.connected:
            raise MtpError("Switch 2 не подключён")
        if not os.path.isdir(local_dir):
            raise MtpError(f"Папка на Mac не найдена: {local_dir}")
        dst = os.path.join(local_dir, remote_name)
        with self.state_lock:
            self.transfer_queue.append(
                TransferJob(
                    direction="download",
                    label=remote_name,
                    storage_id=storage_id,
                    local_path=dst,
                    remote_handle=remote_handle,
                    remote_name=remote_name,
                )
            )
            self.cancel_event.clear()
            self._job_signal.set()
        return {"ok": True, "destination": dst}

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

    def _upload_item_recursive(self, storage_id: int, parent_handle: int, local_path: str) -> None:
        if os.path.isdir(local_path):
            name = os.path.basename(local_path.rstrip(os.sep))
            entries = self.client.list_dir(storage_id, parent_handle)
            existing = next((e for e in entries if e.is_folder and e.name == name), None)
            folder_h = existing.handle if existing else self.client.create_folder(storage_id, parent_handle, name)
            for item in sorted(os.listdir(local_path)):
                if item.startswith("."):
                    continue
                if self.cancel_event.is_set():
                    raise MtpCancelled("Передача отменена пользователем")
                self._upload_item_recursive(storage_id, folder_h, os.path.join(local_path, item))
        else:
            name = os.path.basename(local_path)
            total = os.path.getsize(local_path)
            with self.state_lock:
                self.transfer_file = name
                self.transfer_done = 0
                self.transfer_total = total
                self.transfer_mbps = 0.0
                self.transfer_eta = 0.0
            self.client.send_file(
                storage_id=storage_id,
                parent_handle=parent_handle,
                local_path=local_path,
                remote_name=name,
                progress_cb=self._on_progress,
                cancel_event=self.cancel_event,
            )

    def _worker_loop(self) -> None:
        while not self._shutdown.is_set():
            self._job_signal.wait(timeout=0.5)
            self._job_signal.clear()
            while not self._shutdown.is_set():
                with self.state_lock:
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

                try:
                    if job.direction == "upload":
                        self._upload_item_recursive(job.storage_id, job.parent_handle, job.local_path)
                        with self.state_lock:
                            self.last_notice = f"Загружено на Switch 2: {job.label}"
                    else:
                        self.client.get_file(
                            handle=job.remote_handle,
                            local_path=job.local_path,
                            progress_cb=self._on_progress,
                            cancel_event=self.cancel_event,
                        )
                        with self.state_lock:
                            self.last_notice = f"Скачано на Mac: {job.label}"
                except MtpCancelled:
                    with self.state_lock:
                        self.transfer_queue.clear()
                        self.last_notice = "Передача отменена"
                except Exception as exc:
                    with self.state_lock:
                        self.last_error = f"Ошибка передачи ({job.label}): {exc}"
                        self.transfer_queue.clear()
                finally:
                    with self.state_lock:
                        if not self.transfer_queue:
                            self.transfer_active = False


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
                    self.end_headers()
                    self.wfile.write(html)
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

        def do_POST(self) -> None:
            parsed = urllib.parse.urlparse(self.path)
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
                elif parsed.path == "/api/switch/delete":
                    self._send_json(controller.delete_switch(int(data["handle"])))
                elif parsed.path == "/api/direct-install":
                    self._send_json(
                        controller.enqueue_direct_nup_install(
                            list(data.get("local_paths") or []),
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
                    self._send_json(
                        controller.enqueue_download(
                            int(data["storage_id"]),
                            int(data["handle"]),
                            str(data["name"]),
                            str(data["local_dir"]),
                        )
                    )
                elif parsed.path == "/api/transfer/cancel":
                    self._send_json(controller.cancel_transfers())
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
