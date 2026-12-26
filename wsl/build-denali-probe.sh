#!/bin/bash
# Build a RAM diagnostic from an already prepared E2631 OpenWrt kernel.
set -euo pipefail
cd "$(dirname "$0")/.."
. scripts/env.sh

probe="$E2631_KIT/re/denali"
host="$E2631_TREE/staging_dir/host/bin"
output="${E2631_DENALI_OUT:-$E2631_OUT/denali-probe}"
shopt -s nullglob
sources=()
for dir in "$E2631_TREE"/build_dir/target-arm_cortex-a9_*/linux-sanechips_generic/linux-*; do
	[ ! -d "$dir" ] || sources+=("$dir")
done
compilers=("$E2631_TREE"/staging_dir/toolchain-arm_cortex-a9_*/bin/arm-openwrt-linux-muslgnueabi-gcc)
if [ "${#sources[@]}" != 1 ] || [ "${#compilers[@]}" != 1 ] ||
   [ ! -f "${sources[0]}/.config" ] || [ ! -x "$host/mkimage" ]; then
	echo "Build the E2631 SPI-NAND baseline first or point E2631_TREE at its build tree." >&2
	exit 1
fi

export ARCH=arm CROSS_COMPILE="${compilers[0]%gcc}"
target=$(basename "$(dirname "$(dirname "${sources[0]}")")")
export STAGING_DIR="$E2631_TREE/staging_dir/$target"
mkdir -p "$output"
work=$(mktemp -d "$output/work.XXXXXX")
kernel="$work/linux"
echo "Denali diagnostic workspace: $work"
cp -a --reflink=auto "${sources[0]}" "$kernel"
cp "$kernel/.config" "$work/base.config"
make -C "$kernel" mrproper >"$work/reset.log" 2>&1

cp "$probe/zx279128s-denali-probe.c" "$kernel/drivers/mtd/"
printf '\nobj-y += zx279128s-denali-probe.o\n' >> "$kernel/drivers/mtd/Makefile"
cp "$probe/zx279128s-e2631-denali-probe.dts" "$kernel/arch/arm/boot/dts/zte/"
cp "$work/base.config" "$kernel/.config"
"${CROSS_COMPILE}gcc" -Os -static -s -Wall -Wextra -Werror "$probe/init.c" -o "$work/init"
printf 'dir /dev 0755 0 0\nnod /dev/console 0600 0 0 c 5 1\nfile /init %s 0755 0 0\n' "$work/init" >"$work/initramfs.list"

"$kernel/scripts/config" --file "$kernel/.config" \
	-e MTD -d MTD_RAW_NAND -d MTD_SPI_NAND \
	-e BLK_DEV_INITRD --set-str INITRAMFS_SOURCE "$work/initramfs.list" \
	-e CMDLINE_BOOL -e CMDLINE_FORCE \
	--set-str CMDLINE 'console=ttyAMA0,115200n8 earlycon rdinit=/init clk_ignore_unused'
make -C "$kernel" olddefconfig >"$work/config.log" 2>&1
if grep -Eq '^CONFIG_MTD_(RAW_NAND|SPI_NAND)=[ym]' "$kernel/.config"; then
	echo "A persistent NAND driver is enabled in the diagnostic config." >&2
	exit 1
fi
grep -qx 'CONFIG_MTD=y' "$kernel/.config"
grep -Fqx "CONFIG_INITRAMFS_SOURCE=\"$work/initramfs.list\"" "$kernel/.config"

dtb=zx279128s-e2631-denali-probe.dtb
if ! make -C "$kernel" -j"${E2631_DENALI_JOBS:-6}" zImage "zte/$dtb" >"$work/build.log" 2>&1; then
	tail -n 24 "$work/build.log" >&2
	exit 1
fi
grep -q 'zx_denali_probe' "$kernel/System.map"
"$kernel/scripts/dtc/dtc" -q -I dtb -O dts "$kernel/arch/arm/boot/dts/zte/$dtb" >"$work/diagnostic.dts"
grep -Fq 'zte,zx279128s-denali-probe' "$work/diagnostic.dts"
if grep -Fq 'compatible = "spi-nand"' "$work/diagnostic.dts"; then
	echo "Unexpected SPI-NAND node in the diagnostic DT." >&2
	exit 1
fi

cat "$kernel/arch/arm/boot/zImage" "$kernel/arch/arm/boot/dts/zte/$dtb" >"$work/zImage.dtb"
# Use the same separate load/entry address as the E2631 uImage-ramboot rule.
name=e2631-denali-read-id-ram.uImage
"$host/mkimage" -A arm -O linux -T kernel -C none -a 0x48008000 -e 0x48008000 \
	-n 'E2631 Denali READ ID (RAM only)' -d "$work/zImage.dtb" "$work/$name"
"$host/mkimage" -l "$work/$name"
cp "$work/$name" "$output/$name"
(cd "$output" && sha256sum "$name" > SHA256SUMS && sha256sum -c SHA256SUMS)
