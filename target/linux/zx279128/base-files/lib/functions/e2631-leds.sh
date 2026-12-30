#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

. /lib/functions/leds.sh

E2631_LED_UPGRADE=/tmp/e2631-led-upgrade
E2631_LED_MESH_PAIR=/var/run/zmesh/pair-until
E2631_LED_MESH_STATUS=/tmp/zmesh-agent/status.json

e2631_led_init() {
	red="$(get_dt_led boot)"
	green="$(get_dt_led running)"
	blue="$(get_dt_led upgrade)"
}

e2631_led_set() {
	case "$1" in
		boot) led_off "$green"; led_off "$blue"; led_timer "$red" 100 100 ;;
		failsafe) led_off "$green"; led_off "$blue"; led_timer "$red" 50 50 ;;
		offline) led_off "$green"; led_off "$blue"; led_on "$red" ;;
		online) led_off "$red"; led_off "$blue"; led_on "$green" ;;
		pairing) led_off "$red"; led_off "$blue"; led_timer "$green" 500 500 ;;
		weak) led_off "$red"; led_off "$green"; led_on "$blue" ;;
		upgrade)
			led_timer "$red" 500 500
			led_timer "$green" 500 500
			led_timer "$blue" 500 500
			;;
	esac
}

e2631_led_pairing() {
	local uptime until obj

	if [ -S /var/run/zmesh/zmeshd.sock ] &&
	   read -r until 2>/dev/null < "$E2631_LED_MESH_PAIR" &&
	   read -r uptime _ < /proc/uptime; then
		case "$until" in
			''|*[!0-9]*) ;;
			*) [ "$until" -gt "${uptime%%.*}" ] && return 0 ;;
		esac
	fi

	for obj in $(ubus -t 1 list 'hostapd.*' 2>/dev/null); do
		[ "$(ubus -t 1 call "$obj" wps_status 2>/dev/null |
			jsonfilter -e '@.pbc_status')" = Active ] && return 0
	done
	return 1
}

e2631_led_backhaul() {
	local controller port peer signal threshold

	[ -s "$E2631_LED_MESH_STATUS" ] && pidof zmesh-agent >/dev/null || return 1
	[ "$(jsonfilter -i "$E2631_LED_MESH_STATUS" -e '@.configured')" = true ] || return 1
	[ "$(jsonfilter -i "$E2631_LED_MESH_STATUS" -e '@.controller_pinned')" = true ] || return 1
	controller="$(jsonfilter -i "$E2631_LED_MESH_STATUS" -e '@.controller_mac')"
	case "$controller" in
		''|00:00:00:00:00:00) return 1 ;;
	esac

	# Only use a learned upstream port. Local/permanent FDB entries cannot
	# establish that the controller is reachable.
	port="$(bridge fdb show br br-lan 2>/dev/null |
		awk -v mac="$controller" 'tolower($1) == mac && $2 == "dev" && $0 !~ /(permanent|self|static)/ { print $3; exit }')"
	[ -n "$port" ] || return 1
	[ "$port" = mesh0 ] || { echo online; return 0; }

	peer="$(iw dev mesh0 mpath get "$controller" 2>/dev/null |
		awk -v mac="$controller" 'tolower($1) == mac { print $2; exit }')"
	signal="$(iw dev mesh0 station get "${peer:-$controller}" 2>/dev/null |
		awk '$1 == "signal" && $2 == "avg:" { avg = $3 } $1 == "signal:" { last = $2 }
			END { print (avg != "" ? avg : last) }')"
	case "$signal" in
		-*) case "${signal#-}" in ''|*[!0-9]*) return 1 ;; esac ;;
		*) return 1 ;;
	esac
	threshold="$(uci -q get zmesh.global.roam_rssi_5g)"
	case "$threshold" in
		-*) case "${threshold#-}" in ''|*[!0-9]*) threshold=-74 ;; esac ;;
		*) threshold=-74 ;;
	esac
	if [ "$signal" -le "$threshold" ]; then
		echo weak
	else
		echo online
	fi
}

e2631_led_network_state() {
	local backhaul

	if e2631_led_pairing; then
		echo pairing
	elif backhaul="$(e2631_led_backhaul)"; then
		echo "$backhaul"
	# Match a usable default route for either address family, including
	# point-to-point WANs that do not report a next-hop address.
	elif ip -4 route show default type unicast | grep -q '^default ' ||
	     ip -6 route show default type unicast | grep -q '^default '; then
		echo online
	else
		echo offline
	fi
}
