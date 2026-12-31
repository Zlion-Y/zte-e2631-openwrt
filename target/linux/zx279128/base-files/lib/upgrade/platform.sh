#!/bin/sh
# Only upgrade an installed E2631 ZWRT system with an intact factory fallback.

E2631_FWSLOT=/usr/sbin/e2631-fwslot
RAMFS_COPY_BIN="$E2631_FWSLOT"

e2631_native_image() {
	local mode="$1" image="$2"
	local max_size=$((26 * 1024 * 1024))
	shift 2
	[ "$(wc -c <"$image")" -le "$max_size" ] || return 1
	"$E2631_FWSLOT" "$mode" "$image" "$@"
}

platform_check_image() {
	if ! grep -qsE ' /(|rom) squashfs ' /proc/mounts; then
		echo "This sysupgrade image requires an installed E2631 ZWRT system."
		return 1
	fi

	REQUIRE_IMAGE_METADATA=1 fwtool_check_image "$1" &&
		e2631_native_image native-check "$1"
}

platform_do_upgrade() {
	if [ -n "$UPGRADE_BACKUP" ]; then
		[ -s "$UPGRADE_BACKUP" ] && gzip -t "$UPGRADE_BACKUP" || {
			v "The sysupgrade configuration backup is missing or damaged."
			exit 1
		}
		set -- "$1" "$UPGRADE_BACKUP"
	fi
	e2631_native_image native-upgrade "$@" || {
		v "The E2631 slot update did not complete."
		exit 1
	}
}
