#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# The init scripts with and without the optional package zmesh-backhaul, and
# the clients bound to a node or band
set -e
FILES=$(cd "$(dirname "$0")/../files" && pwd)
T=$(mktemp -d)
clean() {
	rm -f "${T:?}/helper" "${T:?}/log" "${T:?}/procd" "${T:?}/mark" "${T:?}/zmeshd" "${T:?}/backhaul" \
		"${T:?}/run/zmeshd.json"
	rmdir "${T:?}/run" "${T:?}" 2>/dev/null || true
}
trap clean EXIT
fail() { echo "FAIL: $*"; cat "$T/log"; exit 1; }

for i in zmeshd zmesh-backhaul; do
	sed "s#/usr/libexec/zmesh-backhaul#$T/helper#; s#/var/run/zmesh-backhaul.controller#$T/mark#;
	     s#=/var/run/zmesh#=$T/run#; s#sleep 1#:#" "$FILES/$i.init" > "$T/${i#zmesh-}"
done

policy=wired
clients=
config_load() { :; }
config_foreach() { [ "$2" != client ] || for i in $clients; do "$1" "$i"; done; }
config_list_foreach() { :; }
config_get() {
	case "$2.$3" in
	c?.mac) eval "$1=02:00:00:00:00:0${2#c}"; return ;;
	c1.pinned_node|c4.pinned_node) eval "$1=02:00:00:00:00:A1"; return ;;
	c2.pinned_band|c4.pinned_band) eval "$1=5g"; return ;;
	esac
	case "$3" in
	backhaul_policy) eval "$1=\$policy" ;;
	mesh_key) eval "$1=0123456789" ;;
	*) eval "$1=\${4:-}" ;;
	esac
}
config_get_bool() { config_get "$@"; }
uci() { return 1; }
logger() { echo "$*" >> "$T/log"; }
procd_open_instance() { echo start >> "$T/procd"; }
procd_set_param() { :; }
procd_close_instance() { :; }

given() { # policy: what zmeshd gets
	policy=$1
	: > "$T/log"
	(. "$T/zmeshd"; generate_json_config)
	grep -o '"backhaul_policy": "[a-z]*"' "$T/run/zmeshd.json" | cut -d'"' -f4
}
watcher() {
	policy=$1
	: > "$T/log"; : > "$T/procd"
	(. "$T/backhaul"; start_service; service_started)
	grep -c start "$T/procd" || true
}

# Not installed: wired only, and the log says why
[ "$(given wired)" = wired ] && [ ! -s "$T/log" ] || fail "wired"
[ "$(given auto)" = wired ] || fail "auto without the package"
grep -q 'needs the package zmesh-backhaul' "$T/log" || fail "no message of zmeshd"
[ "$(watcher auto)" = 0 ] && grep -q 'zmesh-backhaul is not installed' "$T/log" || fail "watcher without the package"
[ ! -e "$T/mark" ] || fail "mark"
[ "$(watcher wired)" = 0 ] && [ ! -s "$T/log" ] || fail "message for wired"
# Removed while it was in use
: > "$T/mark"
watcher wired > /dev/null && [ ! -e "$T/mark" ] || fail "stop without the package"

printf '#!/bin/sh\n' > "$T/helper"
chmod +x "$T/helper"
[ "$(given auto)" = auto ] && [ "$(given wireless)" = wireless ] && [ ! -s "$T/log" ] || fail "with the package"
[ "$(watcher auto)" = 1 ] && [ -e "$T/mark" ] && [ ! -s "$T/log" ] || fail "watcher"

# Clients: bound to a node, to a band, not bound, to both
pins() { grep -o '"client_pins": .*' "$T/run/zmeshd.json"; }
given wired > /dev/null
[ "$(pins)" = '"client_pins": []' ] || fail "no clients: $(pins)"
clients="c1 c2 c3 c4"
given wired > /dev/null
[ "$(pins)" = '"client_pins": [{"mac": "02:00:00:00:00:01", "node": "02:00:00:00:00:A1", "band": ""}, {"mac": "02:00:00:00:00:02", "node": "", "band": "5g"}, {"mac": "02:00:00:00:00:04", "node": "02:00:00:00:00:A1", "band": "5g"}]' ] ||
	fail "clients: $(pins)"
echo "test_backhaul_init: OK"
