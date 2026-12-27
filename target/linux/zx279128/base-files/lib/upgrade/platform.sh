#!/bin/sh
# Only upgrade an installed E2631 system with an intact factory fallback.

E2631_FWSLOT=/usr/sbin/e2631-fwslot
RAMFS_COPY_BIN="$E2631_FWSLOT"

e2631_legacy_image() {
	[ "$(dd if="$1" bs=16 count=1 2>/dev/null | sha256sum | cut -c1-32)" = 3d25b5b9bf4079c6760449611963b6f1 ]
}

e2631_native_image() (
	local mode="$1" image="$2" dir profile=sysupgrade-zte_zxhn-e2631
	local max_size=$((28 * 1024 * 1024))

	[ "$(wc -c <"$image")" -le "$max_size" ] || return 1
	dir=$(mktemp -d /tmp/e2631-image.XXXXXX) || return 1
	trap 'rm -f "$dir/kernel" "$dir/root"; rmdir "$dir"' EXIT
	tar -xOf "$image" "$profile/kernel" >"$dir/kernel" &&
		tar -xOf "$image" "$profile/root" >"$dir/root" &&
		"$E2631_FWSLOT" "$mode" "$dir/kernel" "$dir/root"
)

platform_check_image() {
	if ! grep -qsE ' /(|rom) squashfs ' /proc/mounts; then
		echo "Install this image from an existing E2631 slot system."
		return 1
	fi

	if [ "$SAVE_CONFIG" = 1 ]; then
		echo "Uncheck Keep settings. Export a backup before changing firmware."
		return 1
	fi

	if e2631_legacy_image "$1"; then
		"$E2631_FWSLOT" check "$1" && "$E2631_FWSLOT" upgrade-check
	else
		REQUIRE_IMAGE_METADATA=1 fwtool_check_image "$1" &&
			e2631_native_image native-check "$1"
	fi
}

platform_do_upgrade() {
	if e2631_legacy_image "$1"; then
		"$E2631_FWSLOT" upgrade-check && "$E2631_FWSLOT" upgrade "$1"
	else
		e2631_native_image native-upgrade "$1"
	fi || {
		v "The E2631 slot update did not complete."
		exit 1
	}
}
