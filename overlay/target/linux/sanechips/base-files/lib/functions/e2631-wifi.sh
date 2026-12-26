#!/bin/sh

. /lib/functions/system.sh

# Some boards ship the same SDK MAC in both radios' EEPROM data.
# Use the per-unit tag MAC for the two default APs and keep explicit overrides.
e2631_wifi_seed_bssids() {
	local base radio section offset bssid changed=0
	[ "$(board_name)" = zte,zxhn-e2631 ] || return 0
	base=$(mtd_get_mac_binary tag 0x1e) || return 1
	case "$base" in
		00:00:00:00:00:00) return 1 ;;
		[0-9a-f][02468ace]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]) ;;
		*) return 1 ;;
	esac

	for radio in 0 1; do
		section="wireless.default_radio$radio"
		[ "$(uci -q get "$section.mode")" = ap ] || continue
		[ "$(uci -q get "$section.device")" = "radio$radio" ] || continue
		[ -z "$(uci -q get "$section.macaddr")" ] || continue
		offset=$((radio + 2))
		bssid=$(macaddr_setbit_la "$(macaddr_add "$base" "$offset")") || return 1
		uci set "$section.macaddr=$bssid" || return 1
		changed=1
	done
	[ "$changed" = 0 ] || uci commit wireless
}
