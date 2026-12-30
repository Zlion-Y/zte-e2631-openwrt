#!/bin/sh
# Preinit can run before hotplug has made the nodes in its tmpfs /dev.
e2631_create_devnode() {
	local node="$1" kind="$2" devnum
	[ "-$kind" "$node" ] && return 0
	devnum=$(cat "$3" 2>/dev/null) || return 1
	# Hotplug can create this node between the test and mknod.
	mknod "$node" "$kind" "${devnum%%:*}" "${devnum##*:}" 2>/dev/null ||
		[ "-$kind" "$node" ]
}
