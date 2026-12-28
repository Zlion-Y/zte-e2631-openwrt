#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Run the userdata initializer against mocked MTD, UBI and mount operations.
set -eu
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
initializer=$root/target/linux/zx279128/base-files/sbin/e2631-userdata-init

run_test() (
    mode=$1
    fixture=$(mktemp -d)
    export mode fixture
    trap 'rm -rf "$fixture"' EXIT
    mkdir -p "$fixture/sys/class/mtd/mtd9" "$fixture/sys/class/ubi" "$fixture/bin" "$fixture/dev"
    cat > "$fixture/bin/id" <<'EOF'
#!/bin/sh
echo 0
EOF
    chmod +x "$fixture/bin/id"
    export PATH="$fixture/bin:$PATH"
    printf '%s\n' userdata > "$fixture/sys/class/mtd/mtd9/name"
    printf '%s\n' 66060288 > "$fixture/sys/class/mtd/mtd9/offset"
    printf '%s\n' 49283072 > "$fixture/sys/class/mtd/mtd9/size"
    printf '%s\n' '/dev/mtdblock10 /overlay jffs2 rw 0 0' > "$fixture/mounts"
    : > "$fixture/calls"
    [ "$mode" != ram ] || : > "$fixture/mounts"
    [ "$mode" != bad-geometry ] || echo 0 > "$fixture/sys/class/mtd/mtd9/offset"
    if [ "$mode" = busy ]; then
        mkdir "$fixture/sys/class/ubi/ubi0"
        echo 5 > "$fixture/sys/class/ubi/ubi0/mtd_num"
    fi
    fixture_script="$fixture/initializer"
    {
        cat <<'EOF'
id() { echo 0; }
e2631_create_devnode() { :; }
mock_fwslot() {
    case "$mode" in
        blank|init-error) echo blank ;;
        foreign) echo other ;;
        *) echo ubi ;;
    esac
}
ubiformat() { echo format >> "$fixture/calls"; }
ubiattach() {
    echo attach >> "$fixture/calls"
    mkdir -p "$fixture/sys/class/ubi/ubi0" "$fixture/sys/class/ubi/ubi0_0"
    echo 9 > "$fixture/sys/class/ubi/ubi0/mtd_num"
    echo 2 > "$fixture/sys/class/ubi/ubi0/bad_peb_count"
    case "$mode" in
        blank|empty|init-error|rebuild|rebuild-mismatch) echo 0 > "$fixture/sys/class/ubi/ubi0/volumes_count" ;;
        *) echo 1 > "$fixture/sys/class/ubi/ubi0/volumes_count" ;;
    esac
    case "$mode" in
        wrong-volume) echo other > "$fixture/sys/class/ubi/ubi0_0/name" ;;
        *) echo userdata > "$fixture/sys/class/ubi/ubi0_0/name" ;;
    esac
}
ubidetach() { echo detach >> "$fixture/calls"; }
ubimkvol() { echo create >> "$fixture/calls"; }
mount() {
    [ "$5" = "$fixture/dev/ubi0_0" ] || return 1
    if [ "$6" = "$fixture/data" ]; then
        echo mount-data >> "$fixture/calls"
        [ "$mode" != mount-error ]
    else
        echo mount-probe >> "$fixture/calls"
        [ "$mode" != init-error ]
    fi
}
umount() { :; }
dd() { [ "$mode" = bad-superblock ] || printf '\061\030\020\006'; }
uci() { :; }
sync() { :; }
qualify() { echo qualify >> "$fixture/calls"; [ "$mode" = rebuild-mismatch ] && echo 1 || echo 2; }
EOF
        sed -e '\|^\. /lib/functions/e2631-userdata.sh|d' \
            -e "s|/sys/class/|$fixture/sys/class/|g" \
            -e "s|/proc/mounts|$fixture/mounts|g" \
            -e "s|/dev/ubi|$fixture/dev/ubi|g" \
            -e "s|/dev/mtd|$fixture/dev/mtd|g" \
            -e "s|/mnt/userdata|$fixture/data|" \
            -e "s|/tmp/e2631-userdata-init.lock|$fixture/lock|" \
            -e "s|/tmp/e2631-udfmt|$fixture/probe|" \
            -e 's/e2631-fwslot/mock_fwslot/g' \
            -e 's|/usr/libexec/e2631-userdata-qualify|qualify|' \
            -e 's/\[ -t 0 \]/true/' "$initializer"
    } > "$fixture_script"
    case "$mode" in
        blank|init-error) subcommand=--auto ;;
        rebuild|rebuild-mismatch|denied) subcommand=--rebuild ;;
        *) subcommand=--mount ;;
    esac
    answer=ERASE_USERDATA_PARTITION
    [ "$mode" != denied ] || answer=no
    actual=0
    printf '%s\n' "$answer" | sh "$fixture_script" "$subcommand" >"$fixture/log" 2>&1 || actual=$?
    calls=$(tr '\n' ' ' < "$fixture/calls")
    [ ! -e "$fixture/lock" ]
    case "$mode" in
        blank) [ "$actual" = 0 ] && [ "$calls" = 'format attach create mount-probe mount-data ' ] ;;
        valid) [ "$actual" = 0 ] && [ "$calls" = 'attach mount-data ' ] ;;
        empty|wrong-volume|bad-superblock) [ "$actual" = 1 ] && [ "$calls" = 'attach detach ' ] ;;
        mount-error) [ "$actual" = 1 ] && [ "$calls" = 'attach mount-data detach ' ] ;;
        init-error) [ "$actual" = 1 ] && [ "$calls" = 'format attach create mount-probe detach ' ] ;;
        rebuild) [ "$actual" = 0 ] && [ "$calls" = 'qualify attach create mount-probe mount-data ' ] ;;
        rebuild-mismatch) [ "$actual" = 1 ] && [ "$calls" = 'qualify attach detach ' ] ;;
        *) [ "$actual" = 1 ] && [ -z "$calls" ] ;;
    esac || { cat "$fixture/log"; printf 'FAIL %s: exit %s, actions: %s\n' "$mode" "$actual" "$calls"; exit 1; }
    printf 'PASS userdata: %s\n' "$mode"
)
for scenario in blank valid empty wrong-volume bad-superblock mount-error init-error rebuild rebuild-mismatch denied foreign bad-geometry busy ram; do
    run_test "$scenario"
done
