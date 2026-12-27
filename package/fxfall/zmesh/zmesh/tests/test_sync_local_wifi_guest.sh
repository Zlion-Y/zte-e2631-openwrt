#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Host test for the guest network in sync-local-wifi: own bridge, DHCP pool and
# firewall zone on a router, no guest AP on a unit that does not route, an old
# guest AP on the LAN is moved, switching off leaves nothing behind and
# networks of the user are not touched.
#
#   UCODE=/path/to/ucode [UCODE_LIB=/path/to/lib] sh tests/test_sync_local_wifi_guest.sh

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$HERE/../files/sync-local-wifi.uc"
UCODE="${UCODE:-ucode}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
fails=0
C="$T/c"

check() {
	if [ "$2" = "$3" ]; then
		echo "ok   $1: $2"
	else
		echo "FAIL $1: '$2', want '$3'"
		fails=$((fails + 1))
	fi
}

# opt <file> <section> <option>: option or list items
opt() {
	awk -v s="$2" -v o="$3" '
		$1 == "config" { gsub(/\047/, "", $3); cur = $3 }
		cur == s && ($1 == "option" || $1 == "list") && $2 == o {
			v = $0; sub(/^[ \t]*(option|list)[ \t]+[^ \t]+[ \t]+/, "", v); gsub(/\047/, "", v)
			r = r (f ? " " : "") v; f = 1
		}
		END { print f ? r : "<unset>" }' "$C/$1"
}

run() {
	rc=0
	ZMESH_UCI_CONFDIR="$C" ZMESH_DRY_RUN=1 ZMESH_SCHED_JSON="$T/sched.json" \
	ZMESH_LOCAL_MAC=02:00:00:00:00:01 ZMESH_WIFI_WAIT_FILE="$T/wait" \
	ZMESH_FT_RUNTIME_JSON="$T/none" ZMESH_CLUSTER_STATE_JSON="$T/none" \
		LD_LIBRARY_PATH="${UCODE_LIB:-}" "$UCODE" "$SCRIPT" "$@" 2>"$T/err" || rc=$?
}

# zmesh <guest_enabled> [options...]
zmesh() {
	en="$1"; shift
	{
		printf "config zmesh 'global'\n\toption enabled '1'\n\toption role 'controller'\n"
		printf "\toption onboard_state 'configured'\n\toption roam_11r '0'\n\toption ssid 'Home'\n"
		printf "\toption passphrase 'pass-2g-1234'\n\toption guest_enabled '%s'\n" "$en"
		printf "\toption guest_ssid 'Visitors'\n\toption guest_key 'visitor-key'\n"
		for o in "$@"; do printf "\toption %s '%s'\n" "${o%%=*}" "${o#*=}"; done
	} > "$C/zmesh"
}

router() {
	rm -rf "$C"; mkdir -p "$C"
	for r in 0:2g 1:5g; do
		printf "config wifi-device 'radio%s'\n\toption band '%s'\n\n" "${r%:*}" "${r#*:}"
		printf "config wifi-iface 'default_radio%s'\n\toption device 'radio%s'\n\toption network 'lan'\n\toption mode 'ap'\n\toption ssid 'User'\n\toption encryption 'psk2'\n\toption key 'userkey99'\n\n" "${r%:*}" "${r%:*}"
	done > "$C/wireless"
	cat > "$C/network" <<'EOS'
config interface 'lan'
	option device 'br-lan'
	option proto 'static'
	option ipaddr '192.168.1.1'
	option netmask '255.255.255.0'

config interface 'wan'
	option device 'eth1'
	option proto 'pppoe'

config device 'cam_dev'
	option type 'bridge'
	option name 'br-other'

config interface 'other'
	option device 'br-other'
	option proto 'static'
	list ipaddr '192.168.60.1/23'
EOS
	cat > "$C/dhcp" <<'EOS'
config dhcp 'lan'
	option interface 'lan'
	option start '100'
EOS
	cat > "$C/firewall" <<'EOS'
config defaults
	option input 'REJECT'

config zone
	option name 'lan'
	list network 'lan'
	option input 'ACCEPT'

config zone
	option name 'wan'
	list network 'wan'
	list network 'wan6'
	option masq '1'

config forwarding
	option src 'lan'
	option dest 'wan'
EOS
}

traces() { cat "$C/network" "$C/dhcp" "$C/firewall" "$C/wireless" | grep -ciE 'zmesh_guest|zmguest|ZMesh-Guest' || true; }

# A router: own network, reachable services, the way out
router
cp -r "$C" "$T/orig"
zmesh 1
run
check "exit" "$rc" 0
check "2.4G AP network" "$(opt wireless zmesh_guest_radio0 network)" zmesh_guest
check "5G AP network" "$(opt wireless zmesh_guest_radio1 network)" zmesh_guest
check "AP key" "$(opt wireless zmesh_guest_radio1 key)" visitor-key
check "bridge" "$(opt network zmesh_guest_dev type) $(opt network zmesh_guest_dev name)" "bridge br-zmguest"
check "interface device" "$(opt network zmesh_guest device)" br-zmguest
check "free range (60 and 61 are in use)" "$(opt network zmesh_guest ipaddr)" 192.168.62.1
check "DHCP" "$(opt dhcp zmesh_guest interface)" zmesh_guest
check "zone" "$(opt firewall zmesh_guest_zone input) $(opt firewall zmesh_guest_zone forward)" "REJECT REJECT"
check "zone knows the bridge" "$(opt firewall zmesh_guest_zone device)" br-zmguest
check "way out" "$(opt firewall zmesh_guest_wan src) $(opt firewall zmesh_guest_wan dest)" "zmguest wan"
check "only one way out" "$(grep -c "src 'zmguest'" "$C/firewall")" 5
check "open ports" "$(opt firewall zmesh_guest_dhcp dest_port) $(opt firewall zmesh_guest_dns dest_port) $(opt firewall zmesh_guest_dhcpv6 dest_port)" "67 53 547"

# Idempotent
sum=$(cat "$C"/[dfnw]* | md5sum)
run
check "second run changes nothing" "$(cat "$C"/[dfnw]* | md5sum)" "$sum"

# Off by schedule: the AP waits, the network stays
echo '{ "guest": true }' > "$T/sched.json"
run
check "schedule" "$(opt wireless zmesh_guest_radio0 disabled) $(opt network zmesh_guest device)" "1 br-zmguest"
rm "$T/sched.json"
run
check "schedule over" "$(cat "$C"/[dfnw]* | md5sum)" "$sum"

# The LAN takes the range: the guest network moves
sed -i "s/192.168.1.1/192.168.62.1/" "$C/network"
run
check "range taken by the LAN" "$(opt network zmesh_guest ipaddr)" 192.168.63.1

# Off: nothing is left, everything of the user is as before
zmesh 0
sed -i "s/192.168.62.1/192.168.1.1/" "$C/network"
run
check "off: no trace" "$(traces)" 0
for f in network dhcp firewall; do
	check "off: $f as before" "$(grep -v '^$' "$C/$f" | md5sum)" "$(grep -v '^$' "$T/orig/$f" | md5sum)"
done

# A guest AP of an older version, still in the LAN
zmesh 1
printf "\nconfig wifi-iface 'zmesh_guest_radio0'\n\toption device 'radio0'\n\toption network 'lan'\n\toption mode 'ap'\n\toption ssid 'Visitors'\n\toption encryption 'none'\n\toption isolate '1'\n" >> "$C/wireless"
run
check "old AP is moved" "$(opt wireless zmesh_guest_radio0 network) $(opt wireless zmesh_guest_radio0 encryption)" "zmesh_guest psk2"

# A key hostapd would refuse: no AP, never an open one
sed -i "s/'visitor-key'/'short'/" "$C/zmesh"
run
check "bad key: no trace" "$(traces)" 0

# Mesh off
zmesh 1
run
run --restore
check "restore: no trace" "$(traces)" 0

# This unit becomes an agent
zmesh 1
run
sed -i "s/'controller'/'agent'/" "$C/zmesh"
run
check "agent: no trace" "$(traces)" 0
check "agent: user AP stays" "$(opt wireless default_radio0 device)" radio0

# Units that do not route: no guest AP, an old one goes away
no_guest() {
	zmesh 1
	printf "\nconfig wifi-iface 'zmesh_guest_radio0'\n\toption device 'radio0'\n\toption network 'lan'\n" >> "$C/wireless"
	run --guest-check
	check "$1: check says no" "$rc" 1
	run
	check "$1: no guest" "$(traces)" 0
	check "$1: main AP is there" "$(opt wireless default_radio0 ssid)" Home
}
router; run --guest-check
check "router: check says yes" "$rc" 0
router; sed -i "/config interface 'lan'/,/^$/s/'static'/'dhcp'/" "$C/network"; no_guest "LAN by DHCP"
router; sed -i "/config interface 'lan'/a\\	option gateway '192.168.1.254'" "$C/network"; no_guest "LAN with gateway"
router; sed -i "/config interface 'wan'/,/^$/d" "$C/network"; no_guest "no WAN"
router; sed -i "/config forwarding/,\$d" "$C/firewall"; no_guest "LAN not routed to the WAN"
# Zones that lead to other units or into a tunnel are no way out for guests
other_zone() {
	sed -i "/config interface 'wan'/,/^$/d" "$C/network"
	printf "\nconfig interface '%s'\n\toption proto '%s'\n" "$1" "$2" >> "$C/network"
	printf "\nconfig zone\n\toption name '%s'\n\tlist network '%s'\n\toption masq '1'\n\nconfig forwarding\n\toption src 'lan'\n\toption dest '%s'\n" "$1" "$1" "$1" >> "$C/firewall"
}
router; other_zone fttr_mgmtdn static; no_guest "only the FTTR management zone"
router; other_zone wg0 wireguard; no_guest "only a WireGuard zone"
router; other_zone isp dhcp; run --guest-check; check "WAN zone with another name: check says yes" "$rc" 0
router; rm "$C/firewall"; : > "$C/firewall"; no_guest "no firewall"

if [ "$fails" -ne 0 ]; then
	echo "$fails check(s) FAILED"
	exit 1
fi
echo "all sync-local-wifi guest checks passed"
