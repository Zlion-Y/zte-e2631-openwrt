#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Host test: guest Wi-Fi, auto-off time, schedule and LED methods of
# luci.zmesh against a fake zmesh-ctl.
#
#   UCODE=/path/to/ucode [UCODE_LIB=/path/to/lib] sh tests/test_quick_rpc.sh
#
# Needs a host ucode with the fs and uci modules; the ubus import is dropped,
# uci works on a scratch dir.

set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
RPC="${RPC:-$HERE/../root/usr/share/rpcd/ucode/luci.zmesh}"
UCODE="${UCODE:-ucode}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/etc" "$T/save"
: > "$T/sock"
: > "$T/etc/wireless"
cat > "$T/zmesh-ctl" <<EOS
#!/bin/sh
shift 2
echo "\$*" >> "$T/ctl.args"
[ "\$1" = nodes ] && exec cat "$T/nodes"
echo '{"jsonrpc":"2.0","result":{"ok":true}}'
EOS
chmod +x "$T/zmesh-ctl"
sed -e "s|^import { connect } from 'ubus';|const connect = () => null;|" \
    -e "s|^const CTL_BIN = .*|const CTL_BIN = '$T/zmesh-ctl';|" \
    -e "s|^const SOCK_PATH = .*|const SOCK_PATH = '$T/sock';|" \
    -e "s|\([^_a-z]\)cursor()|\1cursor('$T/etc', '$T/save')|g" \
    -e "s|^function sync_local_wifi(force) {|&\n\tglobal.__sync++; return;|" \
    -e "s|^function ensure_zmeshd(want_en, wait_ready, sync_ssid) {|&\n\treturn true;|" \
    -e "s|^function guest_possible() {|&\n\treturn global.__router;|" \
    -e "s|^function sched_state() {|&\n\treturn global.__sched;|" \
    -e "s|^function sched_reload() {|&\n\tglobal.__sched_reload++; return;|" \
    -e "s|^function set_local_panel_leds(enable, persist_uci, uci_opt) {|&\n\tpush(global.__leds, [ enable, persist_uci ]); return true;|" \
    "$RPC" > "$T/luci.zmesh"
LD_LIBRARY_PATH="${UCODE_LIB:-}" "$UCODE" "$HERE/test_quick_rpc.uc" "$T/luci.zmesh" "$T"
