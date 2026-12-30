#!/bin/sh
# Only upgrade an installed E2631 ZWRT system with an intact factory fallback.

E2631_FWSLOT=/usr/sbin/e2631-fwslot
RAMFS_COPY_BIN="$E2631_FWSLOT"

e2631_native_image() {
	local mode="$1" image="$2"
	local max_size=$((28 * 1024 * 1024))
	[ "$(wc -c <"$image")" -le "$max_size" ] || return 1
	local control
	if control=$(tar -xOf "$image" sysupgrade-zte_zxhn-e2631-26m/CONTROL 2>/dev/null) &&
	   [ "$control" = "BOARD=zte_zxhn-e2631-26m" ]; then
		"$E2631_FWSLOT" "$mode" --26m "$image"
		return $?
	fi
	if control=$(tar -xOf "$image" sysupgrade-zte_zxhn-e2631-27m/CONTROL 2>/dev/null) &&
	   [ "$control" = "BOARD=zte_zxhn-e2631-27m" ]; then
		"$E2631_FWSLOT" "$mode" --27m "$image"
	else
		"$E2631_FWSLOT" "$mode" "$image"
	fi
}

platform_check_image() {
	if ! grep -qsE ' /(|rom) squashfs ' /proc/mounts; then
		echo "This sysupgrade image requires an installed E2631 ZWRT system."
		return 1
	fi

	if [ "$SAVE_CONFIG" = 1 ]; then
		echo "Uncheck Keep settings. Export a backup before changing firmware."
		return 1
	fi

	REQUIRE_IMAGE_METADATA=1 fwtool_check_image "$1" &&
		e2631_native_image native-check "$1"
}

platform_do_upgrade() {
	e2631_native_image native-upgrade "$1" || {
		v "The E2631 slot update did not complete."
		exit 1
	}
}
