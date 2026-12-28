#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Exercise automatic userdata provisioning without opening an MTD device.
set -eu
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
firmware=$root/target/linux/zx279128/base-files
case_start() (
    local mode=$1 work result
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    printf '%s\n' '/dev/mtdblock10 /overlay jffs2 rw 0 0' > "$work/mounts"
    sed -e "s|/proc/mounts|$work/mounts|g" -e "s|/dev/kmsg|$work/kmsg|g" \
        -e 's|/sbin/e2631-userdata-init|initializer|g' "$firmware/etc/init.d/e2631-userdata" > "$work/gate"
    . "$work/gate"
    case "$mode" in resume|mount-error) : > "$work/pending" ;; esac
    e2631-fwslot() {
        case "$mode" in
            new|interrupted) echo blank ;;
            resume|legacy|mount-error) echo ubi ;;
            foreign|disabled) echo other ;;
        esac
    }
    uci() {
        case "$*" in
            "-q get e2631.storage.autoadopt") echo 1 ;;
            "-q get e2631.storage.autoadopt_pending") [ -f "$work/pending" ] && echo 1 ;;
            "-q get e2631.storage.enabled") [ "$mode" != disabled ] || echo 0 ;;
            "set e2631.storage.autoadopt_pending=1") touch "$work/pending" ;;
            "commit e2631") echo commit >> "$work/actions" ;;
            "-q delete e2631.storage.autoadopt_pending") rm -f "$work/pending" ;;
            *) return 1 ;;
        esac
    }
    sync() { echo sync >> "$work/actions"; }
    initializer() {
        case "$1" in
            --auto)
                echo init >> "$work/actions"
                [ -f "$work/pending" ] &&
                    [ "$mode" != interrupted ] && [ "$mode" != mount-error ]
                ;;
            --mount) echo mount-existing >> "$work/actions" ;;
            *) return 1 ;;
        esac
    }
    result=0
    start || result=$?
    case "$mode" in
        resume|new)
            [ "$result" = 0 ] && [ ! -f "$work/pending" ] && grep -q '^init$' "$work/actions" ;;
        legacy)
            [ "$result" = 0 ] && grep -qx mount-existing "$work/actions" && [ ! -f "$work/pending" ] ;;
        foreign|disabled)
            [ "$result" = 0 ] && [ ! -e "$work/actions" ] && [ ! -f "$work/pending" ] ;;
        interrupted|mount-error)
            [ "$result" != 0 ] && [ -f "$work/pending" ] && grep -q '^init$' "$work/actions" ;;
    esac || { printf 'FAIL boot adoption %s (exit %s)\n' "$mode" "$result"; exit 1; }
    printf 'PASS boot adoption %s\n' "$mode"
)
if [ "$#" -gt 0 ]; then
    case_start "$1"
else
    for scenario in legacy foreign disabled new interrupted resume mount-error; do case_start "$scenario"; done
fi