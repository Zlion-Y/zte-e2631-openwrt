#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Host test for node_radio_cfg in zmeshd.json (files/zmeshd.init): only the
# options that are set go in, bad values and sections without a MAC do not.
#
#   sh tests/test_node_radio_init.sh

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"

# config_* of /lib/functions.sh on variables c_<section>_<option>
SECTIONS=""
config_foreach() { for _s in $SECTIONS; do "$1" "$_s"; done; }
config_get() { eval "$1=\${c_$2_$3:-}"; }

# shellcheck disable=SC1090,SC1091
. "$HERE/../files/zmeshd.init"

SECTIONS="n1 n2 n3 n4"
c_n1_al_mac='02:00:00:00:00:01'
c_n1_band_2g_power_level='low'
c_n1_band_5g_channel='auto'
c_n1_band_5g_htmode='HE80'
c_n1_band_5g_disabled='1'
c_n2_node_id='02:00:00:00:00:02'
c_n2_band_5gh_channel='149'
c_n2_band_5gh_txpower='17'
c_n2_band_2g_channel='6"'
c_n2_band_2g_htmode='auto'
c_n2_band_2g_txpower='200'
c_n2_band_2g_disabled='0'
c_n3_node_id='fttr-0'
c_n3_band_5g_channel='36'
c_n4_al_mac='02:00:00:00:00:04'

want='{"al_mac": "02:00:00:00:00:01", "band": "2g", "power_level": "low"}'
want="$want, "'{"al_mac": "02:00:00:00:00:01", "band": "5g", "channel": "0", "htmode": "HE80", "disabled": true}'
want="$want, "'{"al_mac": "02:00:00:00:00:02", "band": "5gh", "channel": "149", "txpower": "17"}'
got="$(node_radio_cfg_json)"
[ "$got" = "$want" ] || { echo "FAIL: $got"; exit 1; }

SECTIONS=""
[ -z "$(node_radio_cfg_json)" ] || { echo "FAIL: not empty without nodes"; exit 1; }

# A band switched off for the whole mesh
c_global_band_5g_disabled='1'
[ "$(node_radio_cfg_json)" = '{"al_mac": "*", "band": "5g", "disabled": true}' ] ||
	{ echo "FAIL: band off for all: $(node_radio_cfg_json)"; exit 1; }
c_global_band_5g_disabled=''

# Off by schedule: all bands, only 2.4G while 5G may carry the backhaul
jsonfilter() { echo true; }
bands() { node_radio_cfg_json | grep -o '"[256]g"' | tr -d '"\n'; }
[ "$(bands)" = 2g5g6g ] || { echo "FAIL: schedule: $(node_radio_cfg_json)"; exit 1; }
c_global_backhaul_policy='auto'
[ "$(bands)" = 2g ] || { echo "FAIL: schedule, wireless backhaul: $(node_radio_cfg_json)"; exit 1; }
echo "test_node_radio_init: OK"
