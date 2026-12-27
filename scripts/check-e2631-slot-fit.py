#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Measure standard build components against the E2631 persistent slot budget."""

import argparse
import json
from pathlib import Path


KERNEL_WINDOW = 4 * 1024**2
ROOTFS_WINDOW = 17 * 1024**2
ERASEBLOCK = 128 * 1024
KERNEL_WRAPPERS = 64 + 32  # legacy uImage header and E2631 boot marker


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("dtb", type=Path)
    parser.add_argument("rootfs", type=Path)
    args = parser.parse_args()
    try:
        with args.kernel.open("rb") as f:
            f.seek(36)
            if f.read(4) != bytes.fromhex("18286f01"):
                raise ValueError("expected ARM zImage")
        with args.dtb.open("rb") as f:
            if f.read(4) != bytes.fromhex("d00dfeed"):
                raise ValueError("expected a flattened device tree")
        with args.rootfs.open("rb") as f:
            if f.read(4) != b"hsqs":
                raise ValueError("expected little-endian SquashFS")
        kernel_extent = args.kernel.stat().st_size + args.dtb.stat().st_size + KERNEL_WRAPPERS
        rootfs_size = args.rootfs.stat().st_size
        rootfs_extent = (rootfs_size + ERASEBLOCK - 1) // ERASEBLOCK * ERASEBLOCK
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")

    print(json.dumps({
        "kernel_bytes_with_wrappers": kernel_extent,
        "kernel_free_bytes": KERNEL_WINDOW - kernel_extent,
        "squashfs_size": rootfs_size,
        "squashfs_aligned_size": rootfs_extent,
        "internal_overlay_bytes": ROOTFS_WINDOW - rootfs_extent,
    }, indent=2))
    if kernel_extent > KERNEL_WINDOW or rootfs_extent + ERASEBLOCK > ROOTFS_WINDOW:
        parser.exit(1, "Persistent slot budget exceeded\n")


if __name__ == "__main__":
    main()
