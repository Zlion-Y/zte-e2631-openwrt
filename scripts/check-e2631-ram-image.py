#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check E2631 RAM and native upgrade images, including flash permissions."""

import argparse
import runpy
import struct
import subprocess
import tempfile
import tarfile
import zlib
from pathlib import Path

E2631_HANDOFFS = (
    bytes.fromhex("083000e3 003249e3 00c0a0e3 00c083e5 4ff07ff5 090000ea")
    + bytes.fromhex("00f020e3") * 10,
    bytes.fromhex(
        "003000e3 353249e3 00c093e5 0fc8cce3 00c083e5 4ff07ff5 003008e3 343249e3 "
        "00c0a0e3 00c083e5 4ff07ff5 083000e3 003249e3 00c083e5 4ff07ff5 ffffffea"
    ),
)


def validate_uimage(image, address, writable, slot_mib=None, variable=False):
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
    if (load, entry) != (address, address) or header[28:32] != bytes((5, 2, 2, 0)):
        raise ValueError("unexpected uImage load address or image type")
    name = header[32:64].split(b"\0", 1)[0]
    if (name == b"E2631-slot26") != (slot_mib == 26 and not variable) or \
            (name == b"E2631-slot-v1") != variable:
        raise ValueError("uImage name does not match the E2631 slot layout")
    zimage_offset = 0 if writable else 64
    if not writable and payload[:64] not in E2631_HANDOFFS:
        raise ValueError("missing E2631 Ethernet reset handoff")
    if payload[zimage_offset + 36:zimage_offset + 40] != bytes.fromhex("18286f01"):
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
                paths = ["/"]
                found = {}
                root_devices = set()
                while paths:
                    node = paths.pop()
                    children = subprocess.check_output(["fdtget", "-l", str(dtb), node],
                                                       text=True).split()
                    paths.extend(f"{node.rstrip('/')}/{child}" for child in children)
                    if not node.endswith("/partitions"):
                        continue
                    properties = subprocess.check_output(["fdtget", "-p", str(dtb), node],
                                                         text=True).split()
                    if ("zte,require-slot26-map" in properties) != (slot_mib == 26 and not variable) or \
                            ("zte,require-variable-slot-map" in properties) != variable:
                        raise ValueError("unexpected E2631 good-block map policy")
                    if slot_mib in (26, 27):
                        delta = subprocess.check_output([
                            "fdtget", "-t", "x", str(dtb), node, "zte,expanded-hdr-delta"
                        ], text=True).strip()
                        if int(delta, 16) != 27 * 1024**2:
                            raise ValueError("invalid expanded E2631 header offset")
                    for child in children:
                        part = f"{node}/{child}"
                        label = subprocess.check_output(["fdtget", str(dtb), part, "label"],
                                                        text=True).strip()
                        properties = subprocess.check_output(["fdtget", "-p", str(dtb), part],
                                                             text=True).split()
                        found[label] = "read-only" in properties
                        if "linux,rootfs" in properties:
                            root_devices.add(label)
                writable_windows = {"slot0", "slot1", "rootfs", "userdata"} if writable else set()
                if not {"slot0", "slot1", "rootfs", "userdata", "wifi", "bootloader",
                        "tag", "slot1-header", "usercfg", "defcfg"}.issubset(found):
                    raise ValueError("incomplete E2631 partition layout")
                if {name for name, readonly in found.items() if not readonly} != writable_windows:
                    raise ValueError("unexpected writable E2631 partitions")
                if root_devices != ({"rootfs"} if writable else set()):
                    raise ValueError("unexpected E2631 MTD root device")
                return
    raise ValueError("missing appended E2631 DTB")


def validate(path):
    if path.suffix != ".tar":
        validate_uimage(path.read_bytes(), 0x42800040, False)
        return

    with tarfile.open(path, "r:") as archive:
        prefix = "sysupgrade-zte_zxhn-e2631"
        names = archive.getnames()
        variable_prefix = f"{prefix}-v1"
        if f"{variable_prefix}/CONTROL" in names:
            members = {f"{variable_prefix}/{name}" for name in ("CONTROL", "kernel", "root")}
            if len(names) != len(members) or set(names) != members or \
                    any(not archive.getmember(name).isfile() for name in names):
                raise ValueError("expected exactly three regular E2631 variable-slot members")
            helpers = runpy.run_path(str(Path(__file__).with_name("e2631-variable-image.py")))
            control = archive.extractfile(f"{variable_prefix}/CONTROL").read()
            kernel = archive.extractfile(f"{variable_prefix}/kernel").read()
            root = archive.extractfile(f"{variable_prefix}/root").read()
            helpers["image_budget"](kernel, root, helpers["archive_overlay"](control))
            validate_uimage(kernel, 0x40008000, True, 26, variable=True)
            return
        layouts = [(mib, prefix + suffix) for mib, suffix in ((21, ""), (26, "-26m"), (27, "-27m"))
                   if f"{prefix}{suffix}/CONTROL" in names]
        if len(layouts) != 1:
            raise ValueError("expected exactly one E2631 slot layout")
        slot_mib, prefix = layouts[0]
        control = archive.extractfile(f"{prefix}/CONTROL").read()
        if control != f"BOARD={prefix.removeprefix('sysupgrade-')}\n".encode():
            raise ValueError("unexpected E2631 sysupgrade board identifier")
        kernel = archive.getmember(f"{prefix}/kernel")
        rootfs = archive.getmember(f"{prefix}/root")
        if not kernel.isfile() or kernel.size > 4 * 1024**2 - 32:
            raise ValueError("slot kernel exceeds the E2631 kernel window")
        rootfs_window = (slot_mib - 4) * 1024**2 - (128 * 1024 if slot_mib == 26 else 0)
        if not rootfs.isfile() or rootfs.size > rootfs_window - 128 * 1024:
            raise ValueError("slot rootfs leaves insufficient internal overlay")
        if archive.extractfile(rootfs).read(4) != b"hsqs":
            raise ValueError("slot rootfs is not SquashFS")
        validate_uimage(archive.extractfile(kernel).read(), 0x40008000, True, slot_mib)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    args = parser.parse_args()
    try:
        validate(args.image)
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{args.image}: {error}\n")
    print(f"{args.image}: E2631 image format, CRCs and partition permissions passed")
