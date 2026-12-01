#!/bin/bash
# The supported one-command path: base tree -> image -> flashable package.
#
#   bash scripts/build.sh                # or: make build
#   bash scripts/build.sh --no-pack      # stop at the image, pack by hand
#
# Requires scripts/bootstrap.sh to have run. Everything it writes goes under
# $E2631_OUT (default: <workspace>/out), and the log file is named with the start
# time so a failed run can be compared with the one before it.
#
# This is the same phase order the local WSL path uses (wsl/build-gen1.sh), with
# the pieces that only exist because of this machine's network left out. Set
# E2631_SEGMENTED=1 if downloads crawl there too - see BUILD.md, "the network".
set -eu
cd "$(dirname "$0")/.."
. scripts/env.sh

say() { printf 'build: %s\n' "$*"; }
die() { printf 'build: %s\n' "$*" >&2; exit 1; }

NOPACK=0
[ "${1:-}" = "--no-pack" ] && NOPACK=1

# ---- preconditions, stated before the forty-minute job starts --------------
[ -d "$E2631_TREE/target/linux/sanechips" ] ||
	die "no base tree at $E2631_TREE - run: bash scripts/bootstrap.sh"
[ -f "$E2631_TREE/.config" ] ||
	die "no .config in $E2631_TREE - run: bash scripts/bootstrap.sh"
grep -q 'Makefile.e2631' "$E2631_TREE/target/linux/sanechips/image/Makefile" ||
	die "the overlay is not applied to $E2631_TREE - run: bash scripts/bootstrap.sh"
grep -q '^CONFIG_TARGET_DEVICE_sanechips_generic_DEVICE_zte_zxhn-e2631=y' "$E2631_TREE/.config" ||
	die "the E2631 device is not selected in $E2631_TREE/.config - the seed did not land"
e2631_need_cmd make "run the build" || exit 1

# ttyd 1.7.7 exits on startup with libwebsockets 5.1. Keep the backport in
# the feed's patch queue until the feed upgrades ttyd or carries the fix.
TTYD_FEED="$E2631_TREE/feeds/packages/utils/ttyd"
TTYD_PATCH="$TTYD_FEED/patches/299-e2631-libwebsockets-5.1.patch"
if [ -d "$TTYD_FEED" ]; then
	if grep -Eq '^PKG_VERSION[[:space:]]*:=[[:space:]]*1\.7\.7$' "$TTYD_FEED/Makefile" &&
	   ! grep -rEq --exclude='299-e2631-libwebsockets-5.1.patch' \
		'^\+[[:space:]]*uv_run\(server->loop, UV_RUN_DEFAULT\);' "$TTYD_FEED/patches" 2>/dev/null; then
		mkdir -p "$TTYD_FEED/patches"
		cp "$E2631_KIT/scripts/patches/ttyd-libwebsockets-5.1.patch" "$TTYD_PATCH"
		say "applying ttyd libwebsockets 5.1 compatibility patch"
	else
		rm -f "$TTYD_PATCH"
	fi
fi

STAMP=$(date +%Y%m%d-%H%M%S)
BUILDDIR="$E2631_OUT/build-$STAMP"
LOG="$BUILDDIR/world.log"
mkdir -p "$BUILDDIR"

export CURL_OPTIONS=${CURL_OPTIONS:---speed-limit 20000 --speed-time 20}
MAKEVAR=
if [ "${E2631_SEGMENTED:-0}" = 1 ]; then
	[ -x "$E2631_KIT/wsl/segdl.sh" ] || die "E2631_SEGMENTED=1 but $E2631_KIT/wsl/segdl.sh is not executable"
	# include/download.mk re-exports DOWNLOAD_TOOL_CUSTOM from .config, so the env
	# variable alone gets clobbered; a command-line make assignment survives.
	MAKEVAR="CONFIG_DOWNLOAD_TOOL_CUSTOM=$E2631_KIT/wsl/segdl.sh"
	say "segmented downloads on ($MAKEVAR)"
fi

say "make world  (log: $LOG)"
set +e
( cd "$E2631_TREE" && make -j"$(nproc)" world V=s $MAKEVAR ) >"$LOG" 2>&1
rc=$?
set -e
if [ "$rc" != 0 ]; then
	say "FAILED rc=$rc - the last errors in $LOG:"
	grep -E "^(make.*\*\*\*|.*Error [0-9])" "$LOG" | tail -8
	tail -20 "$LOG"
	die "see $LOG"
fi
say "make world done"

# ---- collect, then pack ----------------------------------------------------
bash "$E2631_KIT/wsl/collect.sh" "$BUILDDIR"
say "images collected into $BUILDDIR"

[ -f "$BUILDDIR/payload/sysupgrade-zte_zxhn-e2631/kernel" ] ||
	[ -n "$(find "$BUILDDIR/payload" -name kernel -print -quit)" ] ||
	die "the collected directory has no kernel payload - look at what $BUILDDIR/payload holds"

if [ "$NOPACK" = 1 ]; then
	say "--no-pack: packing left to you"
	say "  node host/release.mjs --dir $BUILDDIR --out $E2631_OUT/e2631-openwrt-$STAMP.bin"
	exit 0
fi

e2631_need_cmd node "pack the image into the vendor upgrade format" || exit 1
if ! node -e 'const z=require("node:zlib");if(typeof z.crc32!=="function")process.exit(1)' 2>/dev/null; then
	die "node $(node -v) has no zlib.crc32 - the packer needs Node 20.15+ (22 LTS recommended)"
fi
[ -n "$E2631_TEMPLATE" ] || die "no version-header template and no default either.
       env.sh supplies seed/vendor-verhdr-8b8.bin, which ships in this repository -
       unset E2631_TEMPLATE to get it back, or point it at an official package
       (BUILD.md, 'the template'). 'bash scripts/build.sh --no-pack' also works."
# A relative value in .env is taken against E2631_WORK, the way host/release.mjs
# resolves it too, so one .env works for a shell run and a node run alike.
case "$E2631_TEMPLATE" in ""|/*) ;; *) E2631_TEMPLATE="$E2631_WORK/$E2631_TEMPLATE" ;; esac
[ -f "$E2631_TEMPLATE" ] || die "E2631_TEMPLATE=$E2631_TEMPLATE does not exist.
       If you did not move it, the shipped header slice is missing from your clone:
       'git checkout -- seed/vendor-verhdr-8b8.bin'. BUILD.md, 'the template', covers
       cutting your own from an official package."

OUT="$E2631_OUT/e2631-openwrt-$STAMP.bin"
say "packing with template $(basename "$E2631_TEMPLATE")"
node host/release.mjs --dir "$BUILDDIR" --template "$E2631_TEMPLATE" --out "$OUT"
say "package: $OUT"
