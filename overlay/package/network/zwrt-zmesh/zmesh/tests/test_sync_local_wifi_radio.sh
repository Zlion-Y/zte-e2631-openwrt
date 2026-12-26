#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Host test for the radio settings of the controller's own radios in
# sync-local-wifi: applied from the node section, put back when cleared,
# power levels, refused impossible values, node sections of older versions.
#
#   UCODE=/path/to/ucode [UCODE_LIB=/path/to/lib] sh tests/test_sync_local_wifi_radio.sh

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$HERE/../files/sync-local-wifi.uc"
UCODE="${UCODE:-ucode}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
fails=0
W="$T/c/wireless"

check() {
	if [ "$2" = "$3" ]; then
		echo "ok   $1: $2"
	else
		echo "FAIL $1: '$2', want '$3'"
		fails=$((fails + 1))
	fi
}

# opt <file> <section> <option>
opt() {
	awk -v s="$2" -v o="$3" '
		$1 == "config" { gsub(/\047/, "", $3); cur = $3 }
		cur == s && $1 == "option" && $2 == o { v = $3; gsub(/\047/, "", v); print v; f = 1; exit }
		END { if (!f) print "<unset>" }' "$1"
}

# radio <name> <band> <options...>
radio() {
	printf "config wifi-device '%s'\n\toption band '%s'\n\toption path '%s'\n" "$1" "$2" "p-$2"
	shift 2
	for o in "$@"; do printf "\toption %s '%s'\n" "${o%%=*}" "${o#*=}"; done
	echo
}

# sync <node options...>: new node section, the wireless file is kept
sync_ov() {
	{
		printf "config zmesh 'global'\n\toption enabled '1'\n\toption role 'controller'\n"
		printf "\toption onboard_state 'configured'\n\toption roam_11r '0'\n\toption ssid 'Home'\n"
		printf "\toption passphrase 'pass-2g-1234'\n\toption beacon_interval '%s'\n" "${BI:-100}"
		printf "${OFF:+\toption band_${OFF}_disabled '1'\n}\n"
		if [ $# -gt 0 ]; then
			printf "config node 'node_me'\n\toption node_id '02:00:00:00:00:01'\n"
			for o in "$@"; do printf "\toption %s '%s'\n" "${o%%=*}" "${o#*=}"; done
		fi
	} > "$T/c/zmesh"
	ZMESH_UCI_CONFDIR="$T/c" ZMESH_DRY_RUN=1 ZMESH_LOCAL_MAC="${MAC-02:00:00:00:00:01}" \
	ZMESH_WIPHY_JSON="$T/wiphy.json" ZMESH_BOARD_JSON="$T/board.json" \
	ZMESH_WIFI_WAIT_FILE="$T/run/wait" \
	ZMESH_FT_RUNTIME_JSON="$T/none" ZMESH_CLUSTER_STATE_JSON="$T/none" \
		LD_LIBRARY_PATH="${UCODE_LIB:-}" "$UCODE" "$SCRIPT" 2>"$T/err" ||
		{ echo "FAIL script exit $?"; fails=$((fails + 1)); }
}

start() {
	rm -rf "$T/c"; mkdir -p "$T/c"
	{ radio radio0 2g channel=6 htmode=HE20; radio radio1 5g channel=149 htmode=HE80 "$@"; } > "$W"
}

cat > "$T/board.json" <<'EOS'
{ "wlan": {
  "phy0": { "path": "p-2g", "info": { "bands": { "2G": { "modes": [ "NOHT", "HT20", "HE20", "HE40" ] } } } },
  "phy1": { "path": "p-5g", "info": { "bands": { "5G": { "modes": [ "NOHT", "HE20", "HE40", "HE80", "HE160" ] } } } } } }
EOS
cat > "$T/wiphy.json" <<'EOS'
{ "phys": [
  { "wiphy": 0, "wiphy_name": "phy0", "path": "p-2g", "wiphy_bands": [ { "freqs": [ { "freq": 2412, "max_tx_power": 2000 }, { "freq": 2437, "max_tx_power": 2000 }, { "freq": 2484, "disabled": true } ] } ] },
  { "wiphy": 1, "wiphy_name": "phy1", "path": "p-5g", "wiphy_bands": [ null, { "freqs": [ { "freq": 5180, "max_tx_power": 2300 }, { "freq": 5200, "max_tx_power": 0 }, { "freq": 5500, "max_tx_power": 1000, "disabled": true }, { "freq": 5745, "max_tx_power": 2800 }, { "freq": 5825, "max_tx_power": 2800 } ] } ] } ],
  "ifaces": [ { "ifname": "phy1-ap0", "wiphy": 1, "wiphy_freq": 5745 } ] }
EOS

start
sync_ov band_5g_channel=36 band_5g_htmode=HE160 band_5g_txpower=10 band_2g_disabled=1
check "set: channel" "$(opt "$W" radio1 channel)" 36
check "set: htmode" "$(opt "$W" radio1 htmode)" HE160
check "set: txpower" "$(opt "$W" radio1 txpower)" 10
check "set: 2.4G off" "$(opt "$W" radio0 disabled)" 1
sync_ov alias=x
check "cleared: channel is back" "$(opt "$W" radio1 channel)" 149
check "cleared: htmode is back" "$(opt "$W" radio1 htmode)" HE80
check "cleared: txpower is gone" "$(opt "$W" radio1 txpower)" "<unset>"
check "cleared: 2.4G on again" "$(opt "$W" radio0 disabled)" "<unset>"
check "cleared: no markers left" "$(grep -c zmesh_ "$W" || true)" 0

start
sync_ov band_5g_channel=36
sync_ov
check "node section removed: channel is back" "$(opt "$W" radio1 channel)" 149

start
sync_ov band_5g_channel=36
MAC='' sync_ov
check "own MAC not known: nothing put back" "$(opt "$W" radio1 channel)" 36

# The user changes the option later: his value stays when ours is removed
sed -i "s/option channel '36'/option channel '157'/" "$W"
sync_ov alias=x
check "user's later channel stays" "$(opt "$W" radio1 channel)" 157
check "user's later channel: no markers" "$(grep -c zmesh_ "$W" || true)" 0

start
sync_ov band_5g_channel=36 band_5g_power_level=middle
check "middle: 6 dB below the limit of channel 36" "$(opt "$W" radio1 txpower)" 17
sync_ov band_5g_channel=36 band_5g_power_level=low
check "low: 12 dB below" "$(opt "$W" radio1 txpower)" 11
sync_ov band_5g_channel=auto band_5g_power_level=middle
check "auto: lowest limit of the usable channels, not of the running one" "$(opt "$W" radio1 txpower)" 17
sync_ov band_5g_channel=149 band_5g_power_level=middle
check "middle: limit of channel 149" "$(opt "$W" radio1 txpower)" 22
start txpower=5
sync_ov band_5g_power_level=high
check "high: driver maximum" "$(opt "$W" radio1 txpower)" "<unset>"
sync_ov alias=x
check "high cleared: the user's 5 dBm are back" "$(opt "$W" radio1 txpower)" 5

start
sync_ov band_5g_htmode=EHT160 band_5g_txpower=10
check "mode the chip does not have" "$(opt "$W" radio1 htmode)" HE80
check "the rest is still applied" "$(opt "$W" radio1 txpower)" 10
sync_ov band_5g_channel=100
check "disabled channel" "$(opt "$W" radio1 channel)" 149
sync_ov band_5g_channel=165
check "165 with 80 MHz" "$(opt "$W" radio1 channel)" 149
sync_ov band_5g_channel=165 band_5g_htmode=HE20
check "165 with 20 MHz" "$(opt "$W" radio1 channel)" 165

# Not known yet what a radio can do (its driver is not there): nothing is written
# that depends on it, the other radio and options are not held up, and the
# setting is made as soon as the tables are there
mv "$T/wiphy.json" "$T/wiphy.all"; mv "$T/board.json" "$T/board.all"
echo '{}' > "$T/board.json"
sed '/phy1.*wiphy_bands/s/"wiphy_bands".*/"wiphy_bands": [] } ],/' "$T/wiphy.all" > "$T/wiphy.json"
start
printf "config wifi-iface 'ap5'\n\toption device 'radio1'\n\toption mode 'ap'\n\toption ssid 'x'\n\n" >> "$W"
sync_ov band_5g_channel=36 band_5g_htmode=HE160 band_5g_txpower=10 band_2g_channel=1
check "no tables: channel stays" "$(opt "$W" radio1 channel)" 149
check "no tables: htmode stays" "$(opt "$W" radio1 htmode)" HE80
check "no tables: no marker of it" "$(grep -c 'zmesh_.*_\(channel\|htmode\)' "$W" || true)" 2
check "no tables: power is set" "$(opt "$W" radio1 txpower)" 10
check "no tables: the other radio is set" "$(opt "$W" radio0 channel)" 1
check "no tables: Wi-Fi name is set" "$(opt "$W" ap5 ssid)" Home
check "no tables: waits" "$([ -e "$T/run/wait" ] && echo yes)" yes
mv "$T/wiphy.all" "$T/wiphy.json"
sync_ov band_5g_channel=36 band_5g_htmode=HE160 band_5g_txpower=10 band_2g_channel=1
check "channels but no modes: still waits" "$(opt "$W" radio1 channel) $(opt "$W" radio1 htmode)" "149 HE80"
mv "$T/board.all" "$T/board.json"
sync_ov band_5g_channel=36 band_5g_htmode=HE160 band_5g_txpower=10 band_2g_channel=1
check "tables there: applied" "$(opt "$W" radio1 channel) $(opt "$W" radio1 htmode)" "36 HE160"
check "tables there: waits no more" "$([ -e "$T/run/wait" ] || echo no)" no
# Gone again (driver reload): what was set stays, also what is cleared meanwhile
cp "$T/wiphy.json" "$T/wiphy.all"; echo '{}' > "$T/wiphy.json"
sync_ov band_5g_channel=44 band_2g_channel=1
check "tables gone: the last setting stays" "$(opt "$W" radio1 channel) $(opt "$W" radio1 htmode)" "36 HE160"
sync_ov
check "tables gone: cleared needs none" "$(opt "$W" radio1 channel) $(opt "$W" radio1 htmode)" "149 HE80"
mv "$T/wiphy.all" "$T/wiphy.json"

# Two 5G radios of one phy: each has only the channels of its own range
cp "$T/wiphy.json" "$T/wiphy.all"; cp "$T/board.json" "$T/board.all"
two() {
	rm -rf "$T/c"; mkdir -p "$T/c"
	{ radio radio0 5g radio=0 channel=149 htmode=HE80; radio radio1 5g radio=1 channel=36 htmode=HE80; } > "$W"
}
cat > "$T/wiphy.json" <<'EOS'
{ "phys": [ { "wiphy": 0, "wiphy_name": "phy0", "path": "p-5g", "wiphy_bands": [ null, { "freqs": [
  { "freq": 5180 }, { "freq": 5200 }, { "freq": 5745 }, { "freq": 5765 } ] } ] } ] }
EOS
two
sync_ov band_5g_channel=153 band_5gh_channel=40
check "two 5G, no ranges: whose channel it is is not known" "$(opt "$W" radio0 channel) $(opt "$W" radio1 channel)" "149 36"
check "two 5G, no ranges: waits" "$([ -e "$T/run/wait" ] && echo yes)" yes
cat > "$T/board.json" <<'EOS'
{ "wlan": { "phy0": { "path": "p-5g", "info": { "bands": { "5G": { "modes": [ "HE20", "HE80" ] } }, "radios": [
  { "index": 0, "freq_ranges": [ [ 5490000, 5835000 ] ] }, { "index": 1, "freq_ranges": [ [ 5170000, 5330000 ] ] } ] } } } }
EOS
sync_ov band_5g_channel=153 band_5gh_channel=40
check "two 5G: each its own" "$(opt "$W" radio0 channel) $(opt "$W" radio1 channel)" "153 40"
sync_ov band_5g_channel=40 band_5gh_channel=153
check "two 5G: not that of the other" "$(opt "$W" radio0 channel) $(opt "$W" radio1 channel)" "149 36"
mv "$T/wiphy.all" "$T/wiphy.json"; mv "$T/board.all" "$T/board.json"

# '0' of older versions must not switch on a radio the user switched off
start disabled=1
sync_ov band_5g_disabled=0
check "old disabled 0" "$(opt "$W" radio1 disabled)" 1
check "old disabled 0 is removed" "$(opt "$T/c/zmesh" node_me band_5g_disabled)" "<unset>"

# Taken over by a version without zmesh_set_*: only the marker goes, unless the
# setting is still stored
start disabled=0 zmesh_orig_disabled=1 zmesh_orig_channel=36
sync_ov band_5g_disabled=0
check "old marker: the present channel stays" "$(opt "$W" radio1 channel)" 149
check "old marker: the radio stays on" "$(opt "$W" radio1 disabled)" 0
check "old marker: removed" "$(grep -c zmesh_ "$W" || true)" 0
start zmesh_orig_channel=36
sync_ov band_5g_channel=149
sync_ov
check "old marker, setting still stored: put back later" "$(opt "$W" radio1 channel)" 36

# Saved for a radio that is not there, never applied: must not come into effect
start
cp "$W" "$T/before"
sync_ov band_5gh_channel=36 band_5gh_disabled=1
check "single 5G saved as 5gh: nothing changes" "$(cmp "$W" "$T/before" && echo same)" same
check "single 5G saved as 5gh: keys dropped" "$(grep -c band_5g "$T/c/zmesh" || true)" 0
start; radio radio2 5g path=p-5g+1 channel=100 htmode=HE80 >> "$W"
sync_ov band_5gh_channel=149
check "two 5G radios: 5gh is the second" "$(opt "$W" radio2 channel)" 149

start
sync_ov
check "beacon 100 is the default" "$(opt "$W" radio0 beacon_int)" "<unset>"
BI=200 sync_ov band_5g_beacon_int=300
check "beacon of the profile" "$(opt "$W" radio0 beacon_int)" 200
check "beacon of the node" "$(opt "$W" radio1 beacon_int)" 300

# A band off for the whole mesh: both 5G radios, the other band stays
start; radio radio2 5g path=p-5g+1 channel=100 htmode=HE80 >> "$W"
OFF=5g sync_ov band_5g_channel=36
check "5G off everywhere" "$(opt "$W" radio0 disabled) $(opt "$W" radio1 disabled) $(opt "$W" radio2 disabled)" "<unset> 1 1"
check "5G off everywhere: own settings stay" "$(opt "$W" radio1 channel)" 36
sync_ov band_5g_disabled=1
check "on again, one stays off for this unit" "$(opt "$W" radio1 disabled) $(opt "$W" radio2 disabled)" "1 <unset>"

start
# Mesh off puts everything back
sync_ov band_5g_channel=36
ZMESH_UCI_CONFDIR="$T/c" ZMESH_DRY_RUN=1 LD_LIBRARY_PATH="${UCODE_LIB:-}" "$UCODE" "$SCRIPT" --restore
check "restore: channel" "$(opt "$W" radio1 channel)" 149
check "restore: no markers" "$(grep -c zmesh_ "$W" || true)" 0

# ... but not over what the user has set since
start
sync_ov band_5g_channel=36 band_5g_htmode=HE160 band_5g_txpower=10 band_2g_disabled=1
check "restore: there were markers" "$(grep -c 'zmesh_set_\|zmesh_orig_' "$W")" 8
sed -i "/config wifi-device .*radio1/,/^\$/s/option channel .*/option channel '44'/" "$W"
ZMESH_UCI_CONFDIR="$T/c" ZMESH_DRY_RUN=1 LD_LIBRARY_PATH="${UCODE_LIB:-}" "$UCODE" "$SCRIPT" --restore
check "restore: channel of the user stays" "$(opt "$W" radio1 channel)" 44
check "restore: htmode" "$(opt "$W" radio1 htmode)" HE80
check "restore: txpower was not set" "$(opt "$W" radio1 txpower)" "<unset>"
check "restore: 2.4G was on" "$(opt "$W" radio0 disabled)" "<unset>"
check "restore: no markers left" "$(grep -c zmesh_ "$W" || true)" 0

[ "$fails" -eq 0 ] || { echo "$fails check(s) FAILED"; exit 1; }
echo "all sync-local-wifi radio checks passed"
