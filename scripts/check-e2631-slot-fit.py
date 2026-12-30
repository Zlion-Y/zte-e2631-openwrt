#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Measure standard build components against the E2631 persistent slot budget."""

import argparse
import json
from pathlib import Path


KERNEL_WINDOW = 4 * 1024**2
ERASEBLOCK = 128 * 1024
KERNEL_WRAPPERS = 64 + 32  # legacy uImage header and E2631 boot marker
DEFAULT_OVERLAY_BLOCKS = 64
MIN_OVERLAY_BLOCKS = 32


def slot_budget(kernel_extent, rootfs_size, layout=26, overlay_blocks=None):
    slot_size = 28 * 1024**2
    rootfs_extent = (rootfs_size + ERASEBLOCK - 1) // ERASEBLOCK * ERASEBLOCK
    body_limit = layout * 1024**2 - (ERASEBLOCK if layout == 26 else 0)
    if overlay_blocks is None:
        body_size = body_limit
    else:
        if layout != 26 or overlay_blocks < MIN_OVERLAY_BLOCKS:
            raise ValueError("E2631 variable slots require at least 32 overlay blocks")
        body_size = KERNEL_WINDOW + rootfs_extent + overlay_blocks * ERASEBLOCK
    rootfs_window = body_size - KERNEL_WINDOW
    reserve = slot_size - body_size - ERASEBLOCK if layout == 26 else 0
    if body_size > body_limit or kernel_extent > KERNEL_WINDOW or not rootfs_size or \
            rootfs_extent + ERASEBLOCK > rootfs_window:
        raise ValueError("persistent slot budget exceeded")
    return {
        "slot_physical_bytes": slot_size,
        "slot_body_bytes": body_size,
        "slot_header_block_bytes": ERASEBLOCK,
        "slot_logical_bytes_with_header_block": body_size + ERASEBLOCK,
        "slot_bad_block_reserve_bytes": reserve,
        "slot_max_bad_blocks": reserve // ERASEBLOCK,
        "slot_required_good_blocks": body_size // ERASEBLOCK + 1,
        "kernel_bytes_with_wrappers": kernel_extent,
        "kernel_free_bytes": KERNEL_WINDOW - kernel_extent,
        "squashfs_size": rootfs_size,
        "squashfs_aligned_size": rootfs_extent,
        "internal_overlay_bytes": rootfs_window - rootfs_extent,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("dtb", type=Path)
    parser.add_argument("rootfs", type=Path)
    parser.add_argument("--layout", type=int, choices=(21, 26, 27), default=26,
                        help="slot layout in MiB (26 includes the version header block)")
    parser.add_argument("--overlay-blocks", type=int,
                        help="128 KiB JFFS2 blocks (default for variable slots: 64)")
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
        overlay = args.overlay_blocks
        if overlay is None and args.layout == 26:
            overlay = DEFAULT_OVERLAY_BLOCKS
        budget = slot_budget(kernel_extent, rootfs_size, args.layout, overlay)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")

    print(json.dumps(budget, indent=2))


if __name__ == "__main__":
    main()
