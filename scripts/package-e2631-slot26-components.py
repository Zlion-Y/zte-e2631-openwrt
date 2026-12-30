#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Export E2631 26 MiB components from a normal ZWRT build."""

import argparse
import hashlib
import json
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tarfile
import tempfile


SCRIPT_DIR = Path(__file__).resolve().parent


def export_components(sysupgrade, initramfs, output):
    if output.exists():
        raise ValueError(f"output already exists: {output}")
    validate = runpy.run_path(str(SCRIPT_DIR / "check-e2631-ram-image.py"))["validate"]
    slot_budget = runpy.run_path(str(SCRIPT_DIR / "check-e2631-slot-fit.py"))["slot_budget"]
    validate(sysupgrade)
    validate(initramfs)
    prefix = "sysupgrade-zte_zxhn-e2631-26m"
    with tarfile.open(sysupgrade, "r:") as archive:
        kernel = archive.extractfile(f"{prefix}/kernel").read()
        root = archive.extractfile(f"{prefix}/root").read()
    if len(root) < 96:
        raise ValueError("truncated SquashFS superblock")
    root_size = struct.unpack_from("<Q", root, 40)[0]
    if not 96 <= root_size <= len(root):
        raise ValueError("invalid SquashFS bytes_used")
    budget = slot_budget(len(kernel) + 32, root_size)
    source = subprocess.check_output(
        ["git", "-C", str(SCRIPT_DIR.parent), "rev-parse", "HEAD"], text=True
    )

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="e2631-slot26-", dir=output.parent) as tmp:
        stage = Path(tmp) / "components"
        stage.mkdir()
        (stage / "e2631-26m-slot-kernel.uImage").write_bytes(kernel)
        (stage / "e2631-26m-rootfs.squashfs").write_bytes(root[:root_size])
        shutil.copyfile(initramfs, stage / "e2631-26m-initramfs.uImage")
        (stage / "slot-budget.json").write_text(json.dumps(budget, indent=2) + "\n", encoding="utf-8")
        (stage / "SOURCE-SHA.txt").write_text(source, encoding="utf-8")
        for name in ("version.buildinfo", "feeds.buildinfo"):
            shutil.copyfile(sysupgrade.parent / name, stage / name)
        (stage / "说明.md").write_text(
            "# E2631 ZWRT 26 MiB 组件\n\n"
            "- `e2631-26m-slot-kernel.uImage` 是持久化内核。\n"
            "- `e2631-26m-rootfs.squashfs` 是只读根文件系统。\n"
            "- `e2631-26m-initramfs.uImage` 用于串口和 TFTP 的 RAM 启动。\n\n"
            "每槽物理空间为 28 MiB，逻辑占用为 26 MiB（含版本头块），"
            "预留 2 MiB 给 16 个 128 KiB 坏块。独立组件须由相应安装入口使用。\n",
            encoding="utf-8",
        )
        sums = []
        for path in sorted(stage.iterdir()):
            with path.open("rb") as stream:
                sums.append(f"{hashlib.file_digest(stream, 'sha256').hexdigest()}  {path.name}\n")
        (stage / "SHA256SUMS").write_text("".join(sums), encoding="utf-8")
        stage.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sysupgrade", required=True, type=Path)
    parser.add_argument("--initramfs", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        export_components(args.sysupgrade, args.initramfs, args.output)
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")
    print(args.output)
