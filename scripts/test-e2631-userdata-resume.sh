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
    case "$mode" in resume|activation-error) : > "$work/pending" ;; esac
    e2631-fwslot() {
        case "$mode" in
            new|interrupted) echo blank ;;
            resume|legacy|activation-error) echo ubi ;;
            foreign) echo other ;;
        esac
    }
    uci() {
        case "$*" in
            "-q get e2631.storage.autoadopt") echo 1 ;;
            "-q get e2631.storage.autoadopt_pending") [ -f "$work/pending" ] && echo 1 ;;
            "-q get fstab.e2631_extroot.enabled") return 1 ;;
            "set e2631.storage.autoadopt_pending=1") touch "$work/pending" ;;
            "commit e2631") echo commit >> "$work/actions" ;;
            "-q delete e2631.storage.autoadopt_pending") rm -f "$work/pending" ;;
            *) return 1 ;;
        esac
    }
    sync() { echo sync >> "$work/actions"; }
    initializer() {
        echo init >> "$work/actions"
        [ -f "$work/pending" ] && [ "$mode" != interrupted ]
    }
    activate() {
        echo activate >> "$work/actions"
        [ "$mode" != activation-error ]
    }
    ubidetach() { echo detach >> "$work/actions"; }
    result=0
    start || result=$?
    case "$mode" in
        resume|new)
            [ "$result" = 0 ] && [ ! -f "$work/pending" ] && grep -q '^activate$' "$work/actions" ;;
        legacy|foreign)
            [ "$result" = 0 ] && [ ! -e "$work/actions" ] && [ ! -f "$work/pending" ] ;;
        interrupted|activation-error)
            [ "$result" != 0 ] && [ -f "$work/pending" ] && grep -q '^init$' "$work/actions" ;;
    esac || { printf 'FAIL boot adoption %s (exit %s)\n' "$mode" "$result"; exit 1; }
    printf 'PASS boot adoption %s\n' "$mode"
)
if [ "$#" -gt 0 ]; then
    case_start "$1"
else
    for scenario in legacy foreign new interrupted resume activation-error; do case_start "$scenario"; done
fi