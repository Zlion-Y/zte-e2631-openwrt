#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Select an OpenWrt board and resolve optional package requests."""

import argparse
import re
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
NAME = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9_.+-]*")
PACKAGE_LINE = re.compile(r"CONFIG_PACKAGE_([a-zA-Z0-9_.+-]+)=([ymn])")
DISABLED_LINE = re.compile(r"# CONFIG_PACKAGE_([a-zA-Z0-9_.+-]+) is not set")


def identifier(value):
    if not NAME.fullmatch(value):
        raise argparse.ArgumentTypeError(f"Invalid name: {value!r}")
    return value


def package_list(value):
    return [identifier(name) for name in re.split(r"[\s,]+", value.strip()) if name]


def read_fragment(value):
    directory = ROOT / ".github/firmware"
    path = (ROOT / value).resolve()
    if Path(value).is_absolute() or not path.is_relative_to(directory) or not path.is_file():
        raise ValueError(f"Package file must be under .github/firmware: {value}")
    result = {}
    for number, line in enumerate(path.read_text().splitlines(), 1):
        line = line.strip()
        match = PACKAGE_LINE.fullmatch(line) or DISABLED_LINE.fullmatch(line)
        if match is None:
            if not line or line.startswith("# "):
                continue
            raise ValueError(f"{path.name}:{number}: expected CONFIG_PACKAGE_NAME=y/m/n")
        name, *state = match.groups()
        if name in result:
            raise ValueError(f"{path.name}:{number}: duplicate request for {name}")
        result[name] = state[0] if state else "n"
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", default="zx279128", type=identifier)
    parser.add_argument("--subtarget", default="generic", type=identifier)
    parser.add_argument("--profile", default="zte_zxhn-e2631", type=identifier)
    parser.add_argument("--packages-file")
    parser.add_argument("--add-packages", default="", type=package_list)
    parser.add_argument("--remove-packages", default="", type=package_list)
    args = parser.parse_args()

    board = f"{args.target}_{args.subtarget}"
    profile = f"CONFIG_TARGET_{board}_DEVICE_{args.profile}"
    requested = {}
    try:
        if args.packages_file:
            requested = read_fragment(args.packages_file)
        conflicting = set(args.add_packages) & set(args.remove_packages)
        if conflicting:
            raise ValueError(f"Packages requested for both add and remove: {', '.join(sorted(conflicting))}")
        requested.update(dict.fromkeys(args.add_packages, "y"))
        requested.update(dict.fromkeys(args.remove_packages, "n"))
    except ValueError as error:
        parser.error(str(error))

    config = ROOT / ".config"
    board_lines = [f"CONFIG_TARGET_{args.target}=y", f"CONFIG_TARGET_{board}=y", f"{profile}=y"]
    package_lines = [
        f"# CONFIG_PACKAGE_{name} is not set" if state == "n"
        else f"CONFIG_PACKAGE_{name}={state}"
        for name, state in sorted(requested.items())
    ]
    config.write_text("\n".join(board_lines + package_lines) + "\n")
    result = subprocess.run(["make", "defconfig"], cwd=ROOT, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
    print(result.stdout, end="")
    if result.returncode or "error: recursive dependency" in result.stdout:
        parser.error("OpenWrt could not resolve the requested configuration")

    defined = set(re.findall(r"^Package: (.+)$",
                             (ROOT / "tmp/.packageinfo").read_text(), re.MULTILINE))
    unknown = requested.keys() - defined
    if unknown:
        parser.error(f"Unknown packages: {', '.join(sorted(unknown))}")

    final_lines = set(config.read_text().splitlines())
    if any(line not in final_lines for line in board_lines):
        parser.error(f"Unknown or incomplete profile: {args.target}/{args.subtarget}/{args.profile}")

    packages = {}
    for line in final_lines:
        match = PACKAGE_LINE.fullmatch(line)
        if match:
            packages[match[1]] = match[2]
    required = {"kmod-mt7915e", "kmod-mt7916-firmware", "e2631-fwslot",
                "luci-app-e2631-stock", "tar"} if (
        board == "zx279128_generic" and args.profile == "zte_zxhn-e2631"
    ) else set()
    missing = sorted(name for name in required if packages.get(name) != "y")
    if missing:
        parser.error(f"Board packages must be built in: {', '.join(missing)}")
    differences = [
        f"{name} requested {state}, resolved {packages.get(name, 'n')}"
        for name, state in sorted(requested.items()) if packages.get(name, "n") != state
    ]
    if differences:
        parser.error("Package resolution differences:\n" + "\n".join(differences))
    print(f"Configured {args.target}/{args.subtarget}/{args.profile}")


if __name__ == "__main__":
    main()
