#!/bin/sh
# Preinit can run before hotplug has made the nodes in its tmpfs /dev.
e2631_create_devnode() {
	local node="$1" kind="$2" devnum
	[ -e "$node" ] && return 0
	devnum=$(cat "$3" 2>/dev/null) || return 1
	mknod "$node" "$kind" "${devnum%%:*}" "${devnum##*:}"
}
