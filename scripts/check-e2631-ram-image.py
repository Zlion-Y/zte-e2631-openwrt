#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the E2631 RAM image header, payload and appended device tree."""

import argparse
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path


def validate(path):
    image = path.read_bytes()
    if len(image) < 64:
        raise ValueError("truncated uImage header")
    header = image[:64]
    magic, header_crc, _, size, load, entry, data_crc = struct.unpack_from(">7I", header)
    payload = image[64:]
    if magic != 0x27051956 or size != len(payload):
        raise ValueError("invalid uImage or payload size")
    if zlib.crc32(header[:4] + bytes(4) + header[8:]) != header_crc:
        raise ValueError("uImage header CRC mismatch")
    if zlib.crc32(payload) != data_crc:
        raise ValueError("uImage payload CRC mismatch")
    if (load, entry) != (0x48008000, 0x48008000) or header[28:32] != bytes((5, 2, 2, 0)):
        raise ValueError("unexpected RAM load address or image type")
    if payload[36:40] != bytes.fromhex("18286f01"):
        raise ValueError("payload does not contain an ARM zImage")

    end = len(payload)
    marker = bytes.fromhex("d00dfeed")
    while (offset := payload.rfind(marker, 0, end)) >= 0:
        end = offset
        if offset + 40 > len(payload):
            continue
        dtb_size = struct.unpack_from(">I", payload, offset + 4)[0]
        if dtb_size < 40 or offset + dtb_size != len(payload):
            continue
        with tempfile.TemporaryDirectory() as temp:
            dtb = Path(temp) / "board.dtb"
            dtb.write_bytes(payload[offset:])
            result = subprocess.run(["fdtget", str(dtb), "/", "compatible"],
                                    capture_output=True, text=True, check=False)
            if result.returncode == 0 and result.stdout.split() == ["zte,zxhn-e2631", "zte,zx279128s"]:
                return
    raise ValueError("missing appended E2631 DTB")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    args = parser.parse_args()
    try:
        validate(args.image)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{args.image}: {error}\n")
    print(f"{args.image}: E2631 RAM image format, CRCs and DTB passed")
