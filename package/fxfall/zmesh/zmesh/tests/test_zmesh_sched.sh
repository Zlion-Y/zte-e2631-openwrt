#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Host test for zmesh-sched: rules over midnight and per weekday, nothing
# before the time is known, the reboot rule runs once, guest auto-off, the
# stored LED switch.
#
#   UCODE=/path/to/ucode [UCODE_LIB=/path/to/lib] sh tests/test_zmesh_sched.sh

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$HERE/../files/zmesh-sched.uc"
UCODE="${UCODE:-ucode}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
fails=0
R="$T/run"

check() {
	if [ "$2" = "$3" ]; then
		echo "ok   $1: $2"
	else
		echo "FAIL $1: '$2', want '$3'"
		fails=$((fails + 1))
	fi
}

# conf <global options...>: rules come on stdin as "scope start end days"
conf() {
	mkdir -p "$T/c"
	{
		printf "config zmesh 'global'\n\toption enabled '1'\n\toption role 'controller'\n"
		for o in "$@"; do printf "\toption %s '%s'\n" "${o%%=*}" "${o#*=}"; done
		n=0
		while read -r sc st en days; do
			n=$((n + 1))
			printf "config timer 'timer_%s'\n\toption enabled '1'\n\toption scope '%s'\n\toption start '%s'\n\toption end '%s'\n\toption days '%s'\n" \
				$n "$sc" "$st" "$en" "$days"
		done
	} > "$T/c/zmesh"
}

fresh() { rm -rf "$R" "$T/etc"; mkdir -p "$R"; [ "${1:-}" = notime ] || touch "$R/time-valid"; }

# at <"YYYY-MM-DD HH:MM"> [uptime] [args]: one run; $rc, $did (what it started)
at() {
	now=$(date -u -d "$1" +%s); up=${2:-100000}
	shift; [ $# -eq 0 ] || shift
	: > "$T/log"
	rc=0
	TZ=UTC ZMESH_UCI_CONFDIR="$T/c" ZMESH_SCHED_RUN="$R" ZMESH_SCHED_ETC="$T/etc" \
	ZMESH_SCHED_LOG="$T/log" ZMESH_SCHED_NOW="$now" ZMESH_SCHED_UPTIME="$up" \
		LD_LIBRARY_PATH="${UCODE_LIB:-}" "$UCODE" "$SCRIPT" "$@" 2>"$T/err" || rc=$?
	[ ! -s "$T/err" ] || { cat "$T/err"; fails=$((fails + 1)); }
	did=$(grep -v '^logger\|^sync$' "$T/log" | sed -e 's/^ubus.*sched_apply //' -e 's/ *$//' | tr '\n' ';')
}
now_off() { sed -e 's/, "guest_left.*//' "$R/sched.json" | grep -o '"[a-z]*": true' | tr -d '":' | sed 's/ true//' | tr '\n' ' '; }
zopt() { sed -n "s/^[[:space:]]*option $1 '\(.*\)'/\1/p" "$T/c/zmesh"; }

# 2026-12-25 is a Friday (5)
echo "all 23:30 06:30 5" | conf; fresh
at "2026-12-25 23:29"; check "before the rule" "$did/$rc" "/0"
at "2026-12-25 23:30"; check "Wi-Fi off" "$did" "/etc/init.d/zmeshd reload;'{ \"bands\": true }';"
check "Wi-Fi off: state" "$(now_off)" "all "
at "2026-12-25 23:31"; check "only once" "$did" ""
at "2026-12-26 06:29"; check "still off on Saturday morning" "$did$(now_off)" "all "
at "2026-12-26 06:30"; check "on again" "$did$(now_off)" "/etc/init.d/zmeshd reload;'{ \"bands\": true }';"
at "2026-12-26 23:45"; check "not on Saturday night" "$did$(now_off)" ""
at "2026-12-25 05:00"; check "not on Friday morning" "$did$(now_off)" ""

echo "all 12:00 13:00 0" | conf; fresh
at "2026-12-27 12:30"; check "0 is Sunday" "$(now_off)" "all "
echo "" > "$T/none"; conf < /dev/null
at "2026-12-27 12:31" 100000 --clear; check "rule removed: on again" "$did$(now_off)" "/etc/init.d/zmeshd reload;'{ \"bands\": true }';"

fresh notime; echo "all 00:00 23:59 0,1,2,3,4,5,6" | conf
at "2026-12-25 12:00"; check "time not known: nothing" "$did$(now_off)/$rc" "/0"

# Reboot
echo "reboot 04:00 04:00 0,1,2,3,4,5,6" | conf; fresh
at "2026-12-25 03:59"; check "reboot: too early" "$did" ""
at "2026-12-25 04:00" 300; check "reboot: just started" "$did" ""
at "2026-12-25 04:01"; check "reboot" "$did" "reboot;"
at "2026-12-25 04:02"; check "reboot: once" "$did" ""
rm -rf "$R"; mkdir -p "$R"; touch "$R/time-valid"
at "2026-12-25 04:04" 5000; check "reboot: the mark survives it" "$did" ""
at "2026-12-25 04:06"; check "reboot: too late" "$did" ""
at "2026-12-26 04:00"; check "reboot: next day" "$did" "reboot;"
fresh; echo x > "$T/etc"
at "2026-12-25 04:00"; check "reboot: no mark, no reboot" "$did" ""
rm -f "$T/etc"

# Guest rule and guest auto-off
echo "guest 10:00 11:00 5" | conf guest_enabled=1; fresh
at "2026-12-25 10:00"; check "guest off" "$did$(now_off)" "/usr/libexec/zmesh/sync-local-wifi;guest "
at "2026-12-25 11:00"; check "guest on" "$did$(now_off)" "/usr/libexec/zmesh/sync-local-wifi;"
conf guest_enabled=1 guest_duration_hours=2 < /dev/null; fresh
at "2026-12-25 10:00"; check "auto-off: end stored" "$(zopt guest_until)" "$((now + 7200))"
grep -q '"guest_left": 7200' "$R/sched.json" && r=ok || r=no; check "auto-off: time left" "$r" ok
rm -rf "$R"; mkdir -p "$R"
at "2026-12-20 00:00" 30; check "auto-off: reboot, no time yet" "$(zopt guest_enabled)" 1
touch "$R/time-valid"
at "2026-12-25 11:59"; check "auto-off: not yet" "$(zopt guest_enabled)/$rc" "1/0"
at "2026-12-25 12:00"; check "auto-off" "$(zopt guest_enabled)$(zopt guest_until) $did" "0 /etc/init.d/zmeshd reload;"
conf guest_enabled=1 guest_duration_hours=2 < /dev/null; fresh notime
at "2026-12-20 00:00" 1000
at "2026-12-20 00:00" 8199; check "auto-off without time: not yet" "$(zopt guest_enabled)" 1
at "2026-12-20 00:00" 8200; check "auto-off without time" "$(zopt guest_enabled)" 0
conf guest_enabled=1 guest_duration_hours=2 < /dev/null; fresh notime
at "2026-12-20 00:00" 1000; touch "$R/time-valid"
at "2026-12-25 10:00" 4600; check "auto-off: time comes later" "$(zopt guest_until)" "$((now + 3600))"

# LEDs
echo "led 22:00 07:00 0,1,2,3,4,5,6" | conf; fresh
at "2026-12-25 22:00"; check "LEDs off" "$did" "'{ \"led\": false, \"nodes\": true }';"
at "2026-12-26 07:00"; check "LEDs on" "$did" "'{ \"led\": true, \"nodes\": true }';"
conf led_enabled=0 < /dev/null; fresh notime
touch "$T/log.fail"
at "2026-12-25 12:00" 40; check "stored switch: again while rpcd is not up" "$did/$rc" "'{ \"led\": false, \"nodes\": false }';/0"
rm "$T/log.fail"
at "2026-12-25 12:01" 100; check "stored switch: LEDs of this unit off, done" "$did/$rc" "'{ \"led\": false, \"nodes\": false }';/3"
echo "led 22:00 07:00 0,1,2,3,4,5,6" | conf led_enabled=0; fresh
at "2026-12-25 22:00"
at "2026-12-26 07:00"; check "LEDs stay off after the rule" "$did" ""

# An agent has no rules
echo "all 00:00 23:59 0,1,2,3,4,5,6" | conf; sed -i "s/'controller'/'agent'/" "$T/c/zmesh"; fresh
at "2026-12-25 12:00"; check "agent" "$did/$rc" "/3"

if [ "$fails" -ne 0 ]; then
	echo "$fails check(s) FAILED"
	exit 1
fi
echo "all zmesh-sched checks passed"
