#!/usr/bin/env python3
"""
OunceVault MTP CLI — command-line tool for transferring files (including >4 GB)
between macOS and Nintendo Switch 2 running OunceVault over USB-C.
"""

from __future__ import annotations

import argparse
import os
import sys
import threading

from mtp_engine import (
    TURBO_FOLDER_MIN_FILES,
    plan_turbo_folder,
    MtpClient,
    MtpError,
    ROOT_PARENT,
    is_direct_install_name,
    sanitized_mtp_name,
    release_macos_ptpcamera,
)


def fmt_size(n: int) -> str:
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if n < 1024 or unit == "TB":
            return f"{n:.2f} {unit}" if unit != "B" else f"{n} B"
        n /= 1024.0
    return f"{n:.2f} TB"


def fmt_eta(sec: float) -> str:
    if sec <= 0 or sec > 86400 * 7:
        return "--:--"
    m, s = divmod(int(sec), 60)
    h, m = divmod(m, 60)
    return f"{h:d}:{m:02d}:{s:02d}" if h else f"{m:02d}:{s:02d}"


def resolve_storage(client: MtpClient, spec: str) -> int:
    storages = client.get_storages()
    if not storages:
        raise MtpError("На Switch 2 не найдено ни одного хранилища")
    if not spec or spec in ("0", "1", "nand", "spider"):
        return storages[0].storage_id
    if spec in ("2", "sd", "sdmc") and len(storages) > 1:
        return storages[1].storage_id
    if spec in ("3", "stream", "direct", "nup"):
        for st in storages:
            if st.is_direct_nup_stream:
                return st.storage_id
        if len(storages) > 2:
            return storages[2].storage_id
    try:
        val = int(spec, 0)
        if 1 <= val <= len(storages):
            return storages[val - 1].storage_id
        for st in storages:
            if st.storage_id == val:
                return st.storage_id
    except ValueError:
        pass
    for st in storages:
        if spec.lower() in st.description.lower():
            return st.storage_id
    raise MtpError(f"Хранилище не найдено: {spec}")


def make_progress(label: str):
    def cb(done: int, total: int, mbps: float, eta: float) -> None:
        pct = (done * 100.0 / total) if total > 0 else 100.0
        sys.stdout.write(
            f"\r{label}: {pct:5.1f}%  {fmt_size(done)} / {fmt_size(total)}  "
            f"({mbps:5.1f} MB/s, ETA {fmt_eta(eta)})   "
        )
        sys.stdout.flush()
        if done >= total:
            sys.stdout.write("\n")
            sys.stdout.flush()
    return cb


def push_recursive(client: MtpClient, storage_id: int, parent_handle: int, local_path: str) -> None:
    if os.path.isdir(local_path):
        if hasattr(client, "is_ouncevault_device") and client.is_ouncevault_device() and hasattr(client, "send_folder_turbo"):
            plan = plan_turbo_folder(local_path)
            if plan.total_files >= TURBO_FOLDER_MIN_FILES:
                label = f"Turbo Folder ({plan.total_files} files, {fmt_size(plan.total_payload_bytes)})"
                try:
                    client.send_folder_turbo(
                        storage_id, parent_handle, local_path,
                        plan=plan, progress_cb=make_progress(label),
                    )
                    return
                except Exception as exc:
                    print(f"Turbo Folder fallback to per-file upload: {exc}", file=sys.stderr, flush=True)
        name = sanitized_mtp_name(os.path.basename(local_path.rstrip(os.sep)), is_dir=True)
        entries = client.list_dir(storage_id, parent_handle)
        existing = next((e for e in entries if e.is_folder and e.name == name), None)
        folder_h = existing.handle if existing else client.create_folder(storage_id, parent_handle, name)
        for item in sorted(os.listdir(local_path)):
            if item.startswith("."):
                continue
            push_recursive(client, storage_id, folder_h, os.path.join(local_path, item))
    else:
        name = os.path.basename(local_path)
        client.send_file(storage_id, parent_handle, local_path, remote_name=name, progress_cb=make_progress(name))


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="ov_mtp_cli.py",
        description="OunceVault MTP CLI для Nintendo Switch 2 (поддержка файлов >4 GB).",
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("info", help="Показать информацию об устройстве и хранилищах")
    sub.add_parser("release-usb", help="Освободить USB от PTPCamera на macOS")

    p_ls = sub.add_parser("ls", help="Список файлов на Switch 2")
    p_ls.add_argument("path", nargs="?", default="/", help="Путь на Switch (по умолчанию /)")
    p_ls.add_argument("-s", "--storage", default="1", help="Хранилище: 1/nand, 2/sd или ID")

    p_di = sub.add_parser("direct-install", help="Прямая установка .nup/.nsp/.nsz/.xci/.xcz по USB-C в HOME без копии на SD/NAND")
    p_di.add_argument("nup_path", help="Локальный .nup файл на Mac")

    p_push = sub.add_parser("push", help="Загрузить файл или папку с Mac на Switch 2")
    p_push.add_argument("local_path", help="Локальный файл или папка на Mac")
    p_push.add_argument("remote_dir", nargs="?", default="/", help="Папка назначения на Switch 2")
    p_push.add_argument("-s", "--storage", default="1", help="Хранилище: 1/nand, 2/sd или ID")

    p_pull = sub.add_parser("pull", help="Скачать файл со Switch 2 на Mac")
    p_pull.add_argument("remote_path", help="Путь к файлу на Switch 2")
    p_pull.add_argument("local_dir", nargs="?", default=".", help="Локальная папка или путь на Mac")
    p_pull.add_argument("-s", "--storage", default="1", help="Хранилище: 1/nand, 2/sd или ID")

    p_mkdir = sub.add_parser("mkdir", help="Создать папку на Switch 2")
    p_mkdir.add_argument("remote_path", help="Путь создаваемой папки (например /games)")
    p_mkdir.add_argument("-s", "--storage", default="1", help="Хранилище: 1/nand, 2/sd или ID")

    p_rm = sub.add_parser("rm", help="Удалить файл или папку на Switch 2")
    p_rm.add_argument("remote_path", help="Путь на Switch 2")
    p_rm.add_argument("-s", "--storage", default="1", help="Хранилище: 1/nand, 2/sd или ID")

    args = parser.parse_args(argv)

    if args.cmd == "release-usb":
        ok, msg = release_macos_ptpcamera()
        print(msg)
        return 0 if ok else 1

    client = MtpClient()
    try:
        info = client.connect()
        if args.cmd == "info":
            print(f"Устройство: {info.manufacturer} {info.model} (FW {info.version})")
            for idx, st in enumerate(client.get_storages(), 1):
                used = max(0, st.max_capacity - st.free_space)
                print(
                    f"  [{idx}] 0x{st.storage_id:08X}  {st.description} — "
                    f"свободно {fmt_size(st.free_space)} из {fmt_size(st.max_capacity)} "
                    f"(занято {fmt_size(used)})"
                )
        elif args.cmd == "ls":
            sid = resolve_storage(client, args.storage)
            handle, _ = client.resolve_path(sid, args.path)
            for e in client.list_dir(sid, handle):
                tag = "<DIR>" if e.is_folder else fmt_size(e.size).rjust(10)
                print(f"{tag:>10}  {e.name}")
        elif args.cmd == "direct-install":
            if not os.path.isfile(args.nup_path) or not is_direct_install_name(args.nup_path):
                raise MtpError("Укажите существующий файл .nup/.nsp/.nsz/.xci/.xcz для прямой установки")
            sid = resolve_storage(client, "stream")
            name = os.path.basename(args.nup_path)
            client.send_direct_nup_resumable(sid, args.nup_path, remote_name=name, progress_cb=make_progress("Direct " + name))
        elif args.cmd == "push":
            sid = resolve_storage(client, args.storage)
            parent_h, entry = client.resolve_path(sid, args.remote_dir)
            if entry is not None and not entry.is_folder:
                raise MtpError(f"{args.remote_dir} не является папкой")
            push_recursive(client, sid, parent_h, args.local_path)
            print("Готово!")
        elif args.cmd == "pull":
            sid = resolve_storage(client, args.storage)
            handle, entry = client.resolve_path(sid, args.remote_path)
            if entry is None or entry.is_folder:
                raise MtpError("Укажите путь к файлу, а не к папке")
            dst = args.local_dir
            if os.path.isdir(dst):
                dst = os.path.join(dst, entry.name)
            client.get_file(handle, dst, progress_cb=make_progress(entry.name))
            print(f"Сохранено: {dst}")
        elif args.cmd == "mkdir":
            sid = resolve_storage(client, args.storage)
            norm = args.remote_path.strip("/")
            if not norm:
                raise MtpError("Укажите имя папки")
            parent_path, _, name = norm.rpartition("/")
            parent_h, _ = client.resolve_path(sid, "/" + parent_path if parent_path else "/")
            client.create_folder(sid, parent_h, name)
            print(f"Создана папка: /{norm}")
        elif args.cmd == "rm":
            sid = resolve_storage(client, args.storage)
            handle, entry = client.resolve_path(sid, args.remote_path)
            if entry is None:
                raise MtpError("Нельзя удалить корень хранилища")
            client.delete_object(handle)
            print(f"Удалено: {args.remote_path}")
        return 0
    except KeyboardInterrupt:
        print("\nПрервано.")
        return 130
    except MtpError as exc:
        print(f"Ошибка: {exc}", file=sys.stderr)
        return 1
    finally:
        client.close()


if __name__ == "__main__":
    raise SystemExit(main())
