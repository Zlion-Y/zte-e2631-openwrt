#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Host test for the radio part of luci.zmesh: what a node reports and what was
# stored for it, the local radios, save_node_override per protocol, refused
# actions, block/kick/steer. zmesh-ctl, ubus and nl80211 are replaced.
#
#   UCODE=/path/to/ucode [UCODE_LIB=/path/to/lib] sh tests/test_radio_rpc.sh
#
# Needs a host ucode with the uci and fs modules, and unshare -rm (a scratch
# /etc is bound over /etc).

set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
RPC="${RPC:-$HERE/../root/usr/share/rpcd/ucode/luci.zmesh}"
SYNC="$HERE/../../zmesh/files/sync-local-wifi.uc"
export UCODE="${UCODE:-ucode}" UCODE_LIB="${UCODE_LIB:-}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/etc/config" "$T/reply"
: > "$T/sock"
cat > "$T/zmesh-ctl" <<EOS
#!/bin/sh
shift 2
echo "\$*" >> "$T/ctl.args"
case "\$1" in
	node-action) f="$T/reply/\$3"; [ -f "\$f" ] || f="$T/reply/action";;
	*) f="$T/reply/\$1";;
esac
[ -f "\$f" ] && cat "\$f" || echo '{"result":{"ok":true}}'
EOS
chmod +x "$T/zmesh-ctl"
sed -e "s|^import { connect } from 'ubus';|const connect = () => global.__ubus;|" \
    -e "s|^const CTL_BIN = .*|const CTL_BIN = '$T/zmesh-ctl';|" \
    -e "s|^const SOCK_PATH = .*|const SOCK_PATH = '$T/sock';|" \
    -e "s|^const BOARD_FILE = .*|const BOARD_FILE = '$T/board.json';|" \
    -e "s|^function nl80211_dump(what) {|&\n\treturn global.__nl[what] \|\| [];|" \
    -e "s|^function sync_local_wifi(force) {|&\n\tglobal.__synced++; return;|" \
    -e "s|^function ensure_zmeshd(want_en, wait_ready, sync_ssid) {|&\n\tglobal.__reloaded++; global.__at_reload = readfile('$T/ctl.args'); return true;|" \
    -e "s|^function sched_state() {|&\n\treturn global.__sched;|" \
    -e "s|^function reload_zmeshd_conf() {|&\n\tglobal.__hup++; return;|" \
    -e "s|^return { 'luci.zmesh': methods };|global.__topo = build_topology_nodes; global.__combo = chan_width_ok; global.__devs = local_wifi_devices; global.__forget = () => { _wifi_hw = null; };\n&|" \
    "$RPC" > "$T/luci.zmesh"
# The band and channel rules of sync-local-wifi.uc, to compare with
sed -n -e '/^function chan_width_ok(/,/^}/p' "$SYNC" > "$T/combo.uc"
echo 'return chan_width_ok;' >> "$T/combo.uc"
{ echo 'let uci = global.__uci;'; sed -n -e '/^const radios = \[\];/,/^});/p' "$SYNC"; echo 'return radios;'; } > "$T/bands.uc"
unshare -rm sh -c 'mount --bind "$1/etc" /etc && LD_LIBRARY_PATH="$UCODE_LIB" "$UCODE" "$2/test_radio_rpc.uc" "$1"' sh "$T" "$HERE"
