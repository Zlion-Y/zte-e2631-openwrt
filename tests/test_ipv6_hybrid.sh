#!/bin/sh
set -eu

script=$1
tmp=$(mktemp -d "${TMPDIR:-/tmp}/e2631-ipv6-config.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
export FIXTURE_CONFIG="$tmp/config" FIXTURE_DELTA="$tmp/delta"
export FIXTURE_BOARD=zte,zxhn-e2631
mkdir "$tmp/bin" "$FIXTURE_CONFIG" "$FIXTURE_DELTA"

cat >"$tmp/bin/cat" <<'EOF'
#!/bin/sh
if [ "$#" -eq 1 ] && [ "$1" = /tmp/sysinfo/board_name ]; then
    printf '%s\n' "$FIXTURE_BOARD"
else
    exec /bin/cat "$@"
fi
EOF
cat >"$tmp/bin/uci" <<'EOF'
#!/bin/sh
exec "$FIXTURE_UCI" -c "$FIXTURE_CONFIG" -P "$FIXTURE_DELTA" "$@"
EOF
chmod 755 "$tmp/bin/cat" "$tmp/bin/uci"
export PATH="$tmp/bin:$PATH"

reset_fixture() {
    cat >"$FIXTURE_CONFIG/network" <<'EOF'
config interface 'wan6'
    option proto 'dhcpv6'
    option device 'wan'
EOF
    cat >"$FIXTURE_CONFIG/dhcp" <<'EOF'
config dhcp 'lan'
    option interface 'lan'
    option ra 'server'
    option dhcpv6 'server'

config dhcp 'wan'
    option interface 'wan'
    option ignore '1'
EOF
}

assert_unchanged() {
    before=$(sha256sum "$FIXTURE_CONFIG/network" "$FIXTURE_CONFIG/dhcp")
    sh "$script"
    test "$before" = "$(sha256sum "$FIXTURE_CONFIG/network" "$FIXTURE_CONFIG/dhcp")"
}

reset_fixture
sh "$script"
test "$(uci get network.wan6.sourcefilter)" = 0
test "$(uci get dhcp.wan6.interface)" = wan6
test "$(uci get dhcp.wan6.master)" = 1
for mode in ra dhcpv6 ndp; do
    test "$(uci get "dhcp.lan.$mode")" = hybrid
    test "$(uci get "dhcp.wan6.$mode")" = hybrid
done
test "$(uci get dhcp.wan.ignore)" = 1
assert_unchanged

reset_fixture
FIXTURE_BOARD=another-router assert_unchanged
uci set dhcp.lan.ra=relay
uci commit dhcp
assert_unchanged

reset_fixture
uci set network.wan6.sourcefilter=1
uci commit network
assert_unchanged

reset_fixture
uci set dhcp.wan6=dhcp
uci set dhcp.wan6.interface=wan6
uci set dhcp.wan6.master=1
uci set dhcp.wan6.ra=relay
uci commit dhcp
assert_unchanged

echo 'PASS: default hybrid setup, repeated boot, explicit IPv6 choices and existing relay configuration'
