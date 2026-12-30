#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build the E2631 variable-slot native upgrade archive."""

import argparse
import io
import os
from pathlib import Path
import runpy
import struct
import tarfile


BOARD = "zte_zxhn-e2631-v1"
KERNEL_NAME = b"E2631-slot-v1"
CONTROL_PREFIX = f"BOARD={BOARD}\nOVERLAY_BLOCKS=".encode()
SLOT_FIT = runpy.run_path(str(Path(__file__).with_name("check-e2631-slot-fit.py")))


def archive_overlay(control):
    digits = control[len(CONTROL_PREFIX):-1]
    if not control.startswith(CONTROL_PREFIX) or not control.endswith(b"\n") or \
            len(digits) != 3 or not digits.isdigit():
        raise ValueError("invalid E2631 variable-slot CONTROL member")
    return int(digits)


def image_budget(kernel, root, overlay_blocks):
    if len(kernel) < 64 or kernel[32:64].split(b"\0", 1)[0] != KERNEL_NAME:
        raise ValueError("expected an E2631 variable-slot kernel")
    if len(root) < 96 or root[:4] != b"hsqs":
        raise ValueError("expected a SquashFS rootfs")
    used = struct.unpack_from("<Q", root, 40)[0]
    if not 96 <= used <= len(root):
        raise ValueError("invalid SquashFS extent")
    budget = SLOT_FIT["slot_budget"](len(kernel) + 32, used, 26, overlay_blocks)
    if len(root) > budget["squashfs_aligned_size"]:
        raise ValueError("rootfs data extends past its erase-aligned SquashFS window")
    return budget


def pack(args):
    kernel = args.kernel.read_bytes()
    root = args.rootfs.read_bytes()
    budget = image_budget(kernel, root, args.overlay_blocks)
    control = CONTROL_PREFIX + f"{args.overlay_blocks:03d}\n".encode()
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH", "0"))
    with tarfile.open(args.output, "w", format=tarfile.USTAR_FORMAT) as archive:
        for name, data in (("CONTROL", control), ("kernel", kernel),
                           ("root", root[:budget["squashfs_size"]])):
            member = tarfile.TarInfo(f"sysupgrade-{BOARD}/{name}")
            member.size = len(data)
            member.mtime = epoch
            archive.addfile(member, io.BytesIO(data))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--overlay-blocks", type=int, default=SLOT_FIT["DEFAULT_OVERLAY_BLOCKS"])
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        pack(args)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
