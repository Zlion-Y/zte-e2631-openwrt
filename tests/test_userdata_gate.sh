#!/bin/bash
# Tests for the userdata extroot activation gate
# (overlay/.../etc/init.d/e2631-userdata).
#
#   bash tests/test_userdata_gate.sh
#
# Checks the activation policy and exercises the preinit hook with mocked
# MTD geometry, mounts and UCI values.
set -u
GATE="$(dirname "$0")/../overlay/target/linux/sanechips/base-files/etc/init.d/e2631-userdata"
FAIL=0
ok() { printf 'PASS %s\n' "$1"; }
bad() { printf 'FAIL %s\n' "$1"; FAIL=1; }

# ---- layer 1: static -----------------------------------------------------
[ -f "$GATE" ] || { echo "gate missing: $GATE"; exit 1; }
sh -n "$GATE" && ok "sh -n (syntax)" || bad "sh -n (syntax)"

grep -q '/sbin/e2631-userdata-init --auto' "$GATE" &&
	ok "auto-adopt goes through the guarded initializer" ||
	bad "auto-adopt bypasses the guarded initializer"

grep -qx 'START=96' "$GATE" && ok "migration runs after S95done persists the overlay" ||
	bad "migration may run while the first boot still uses tmpfs"

grep -q '570471baa3a367a44fa9baef107a7216' "$GATE" &&
	ok "UBIFS magic md5 is the little-endian constant (570471ba)" ||
	bad "UBIFS magic md5 regressed to a wrong constant"

CONFIG="$(dirname "$GATE")/../config/e2631"
grep -q "option autoadopt '1'" "$CONFIG" &&
	ok "blank userdata is automatically initialized by default" ||
	bad "automatic userdata initialization is disabled by default"

for value in 0 1 invalid missing; do
	if ( . "$GATE"; uci() { [ "$value" != missing ] && printf '%s\n' "$value"; }; autoadopt ); then
		[ "$value" = 1 ] && ok "explicit opt-in permits automatic formatting" ||
			bad "autoadopt accepted $value"
	else
		[ "$value" != 1 ] && ok "autoadopt rejects $value" || bad "autoadopt rejected explicit opt-in"
	fi
done

grep -q 'tar -C /overlay' "$GATE" &&
	ok "configuration migration copies /overlay" ||
	bad "no configuration migration"

# the guarded init itself keeps its own hard checks (double lock)
INIT="$(dirname "$0")/../overlay/target/linux/sanechips/base-files/sbin/e2631-userdata-init"
grep -q '0x3f00000' "$INIT" && ok "init still validates the 0x3f00000 window" ||
	bad "init lost the window check"
grep -q 'already attached to mtd' "$INIT" && ok "init still refuses an attached UBI" ||
	bad "init lost the attached-UBI refusal"

run_initializer() (
	mode=$1
	fixture=$(mktemp -d)
	trap 'rm -rf "$fixture"' EXIT
	mkdir -p "$fixture/sys/class/mtd/mtd10" "$fixture/sys/class/ubi" "$fixture/dev"
	printf '%s\n' userdata > "$fixture/sys/class/mtd/mtd10/name"
	printf '%s\n' 66060288 > "$fixture/sys/class/mtd/mtd10/offset"
	printf '%s\n' 49283072 > "$fixture/sys/class/mtd/mtd10/size"
	printf '%s\n' '/dev/root /rom squashfs ro 0 0' > "$fixture/mounts"
	touch "$fixture/dev/mtd10"
	case "$mode" in
		wrong-offset) echo 0 > "$fixture/sys/class/mtd/mtd10/offset" ;;
		busy) mkdir "$fixture/sys/class/ubi/ubi0"; echo 10 > "$fixture/sys/class/ubi/ubi0/mtd_num" ;;
		mounted) echo "$fixture/dev/mtdblock10 /mnt jffs2 rw 0 0" >> "$fixture/mounts" ;;
	esac
	{
		cat <<'EOF'
id() { echo 0; }
mock_fwslot() {
	case "$mode" in
		blank|qualify-error|format-error) echo blank ;;
		unknown|no-good-blocks) echo "$mode" ;;
		interrupted) echo other ;;
		apply*) return 1 ;;
		*) echo ubi ;;
	esac
}
mock_audit() {
	if [ "$1" = --repair ]; then
		echo "repair-$2" >> "$fixture/calls"
		case "$mode:$2" in
			apply-mismatch:*) return 2 ;;
			apply-reclaim:0x04040000) return 3 ;;
		esac
		return 0
	fi
	[ "$1" = --qualify ] || exit 8
	echo "test-$2" >> "$fixture/calls"
	[ "$mode" != qualify-error ]
}
ubiformat() { echo format >> "$fixture/calls"; [ "$mode" != format-error ]; }
ubiattach() {
	echo attach >> "$fixture/calls"
	mkdir -p "$fixture/sys/class/ubi/ubi0"
	echo 10 > "$fixture/sys/class/ubi/ubi0/mtd_num"
	case "$mode" in
		verified|foreign|unformatted)
			echo 1 > "$fixture/sys/class/ubi/ubi0/volumes_count"
			mkdir -p "$fixture/sys/class/ubi/ubi0_0"
			if [ "$mode" = foreign ]; then name=other; else name=userdata; fi
			echo "$name" > "$fixture/sys/class/ubi/ubi0_0/name" ;;
		*) echo 0 > "$fixture/sys/class/ubi/ubi0/volumes_count" ;;
	esac
}
ubimkvol() { echo create >> "$fixture/calls"; }
ubidetach() { echo detach >> "$fixture/calls"; }
mount() {
	echo mount >> "$fixture/calls"
	[ "$mode" != mount-error ]
}
umount() { :; }
dd() { [ "$mode" = unformatted ] || printf '\061\030\020\006'; }
EOF
		sed -e "s|/sys/class/|$fixture/sys/class/|g" \
			-e "s|/proc/mounts|$fixture/mounts|g" \
			-e "s|/dev/mtd|$fixture/dev/mtd|g" \
			-e 's/e2631-fwslot/mock_fwslot/g' \
			-e 's/e2631-nand-audit/mock_audit/g' \
			-e "s|/tmp/e2631-userdata-init.lock|$fixture/lock|g" \
			-e "s|/tmp/e2631-udfmt|$fixture/mount|g" "$INIT"
	} > "$fixture/init"
	export fixture mode
	case "$mode" in
		apply*) arg=--apply ;;
		*) arg=--auto ;;
	esac
	answer=ERASE_USERDATA_PARTITION
	[ "$mode" != apply-denied ] || answer=no
	export E2631_CONFIRM=ERASE_USERDATA_PARTITION
	[ "$mode" != apply-env ] || unset E2631_CONFIRM
	set -- "$arg"
	case "$mode" in
		apply-reclaim|apply-mismatch|auto-reclaim)
			touch "$fixture/0x04040000.raw" "$fixture/0x04060000.raw"
			set -- "$arg" --reclaim "$fixture/0x04040000.raw" "$fixture/0x04060000.raw" ;;
	esac
	printf '%s\n' "$answer" | sh "$fixture/init" "$@" > "$fixture/log" 2>&1
	status=$?
	[ ! -d "$fixture/lock" ] || exit 1
	calls=""
	[ ! -f "$fixture/calls" ] || calls=$(tr '\n' ' ' < "$fixture/calls")
	case "$mode" in
		blank) [ "$status" = 0 ] && [ "$calls" = 'test-blank format attach create mount ' ] ;;
		apply) [ "$status" = 0 ] && [ "$calls" = 'test-ERASE_USERDATA_PARTITION format attach create mount ' ] ;;
		apply-reclaim) [ "$status" = 0 ] && [ "$calls" = 'repair-0x04040000 repair-0x04060000 test-ERASE_USERDATA_PARTITION format attach create mount ' ] ;;
		apply-mismatch) [ "$status" = 1 ] && [ "$calls" = 'repair-0x04040000 ' ] ;;
		qualify-error) [ "$status" = 1 ] && [ "$calls" = 'test-blank ' ] ;;
		format-error) [ "$status" = 1 ] && [ "$calls" = 'test-blank format ' ] ;;
		empty) [ "$status" = 0 ] && [ "$calls" = 'attach create mount ' ] ;;
		verified) [ "$status" = 0 ] && [ "$calls" = 'attach ' ] ;;
		foreign|unformatted) [ "$status" = 1 ] && [ "$calls" = 'attach detach ' ] ;;
		mount-error) [ "$status" = 1 ] && [ "$calls" = 'attach create mount detach ' ] ;;
		*) [ "$status" = 1 ] && [ -z "$calls" ] ;;
	esac || { cat "$fixture/log"; printf 'status=%s, calls=%s\n' "$status" "$calls"; exit 1; }
)

for layout in blank empty verified foreign unformatted mount-error unknown interrupted \
	apply apply-denied apply-env apply-reclaim apply-mismatch auto-reclaim \
	qualify-error format-error wrong-offset busy mounted no-good-blocks; do
	run_initializer "$layout" && ok "initializer: $layout" || bad "initializer: $layout"
done

# ---- layer 2: run start() with isolated mounts, paths and UCI ------------
run_gate() (
	local mode=$1 fixture rc
	fixture=$(mktemp -d)
	trap 'rm -rf "$fixture"' EXIT
	mkdir -p "$fixture/overlay/upper"
	echo config > "$fixture/overlay/upper/settings"
	echo "/dev/mtdblock8 /overlay jffs2 rw,relatime 0 0" > "$fixture/mounts"
	case "$mode" in
		active|readonly)
			opts=rw
			[ "$mode" != readonly ] || opts=ro
			echo "/dev/ubi0_0 /overlay ubifs $opts,relatime 0 0" > "$fixture/mounts" ;;
	esac
	sed -e "s|/proc/mounts|$fixture/mounts|g" -e "s|/dev/kmsg|$fixture/kmsg|g" \
	    -e "s|/tmp/e2631-adopt|$fixture/mount|g" \
	    -e "s|/overlay/upper|$fixture/overlay/upper|g" \
	    -e "s|-C /overlay |-C $fixture/overlay |g" \
	    -e 's|/sbin/e2631-userdata-init|mock_init|g' "$GATE" > "$fixture/gate"
	. "$fixture/gate"
	vol_device() { echo /dev/ubi0_0; }
	ubifs_formatted() { [ "$mode" != fallback ]; }
	mock_init() { touch "$fixture/unexpected"; return 1; }
	uci() {
		case "$1" in
			-q) [ "$mode" = fallback ] && echo 1 || echo 0 ;;
			set|commit) echo "$*" >> "$fixture/uci" ;;
		esac
	}
	mount() { echo "$*" >> "$fixture/calls"; }
	umount() { :; }
	tar() {
		if [ "$mode" = corrupt ] && [ "$3" = -cf ] && [ "$2" != "$fixture/overlay" ]; then
			return 1
		fi
		command tar "$@"
	}
	start 2>"$fixture/err"
	rc=$?
	[ ! -f "$fixture/unexpected" ] || exit 1
	case "$mode" in
		active) [ "$rc" = 0 ] && [ ! -f "$fixture/calls" ] ;;
		readonly|fallback) [ "$rc" = 1 ] && [ ! -f "$fixture/calls" ] ;;
		corrupt) [ "$rc" = 1 ] && grep -q 'ro,chk_data_crc' "$fixture/calls" && [ ! -f "$fixture/uci" ] ;;
		migrate) [ "$rc" = 0 ] && grep -q 'ro,chk_data_crc' "$fixture/calls" &&
			grep -q 'enabled=1' "$fixture/uci" &&
			grep -q 'commit fstab' "$fixture/uci" ;;
	esac
)
for gate_case in active readonly fallback corrupt migrate; do
	run_gate "$gate_case" && ok "activation: $gate_case" || bad "activation: $gate_case"
done

PREINIT="$(dirname "$GATE")/../../lib/preinit/79_e2631_userdata"
run_preinit() (
	local_case=$1
	fixture=$(mktemp -d)
	trap 'rm -rf "$fixture"' EXIT
	boot_hook_add() { :; }
	. "$PREINIT"
	e2631_mtd_index() {
		case "$1" in userdata) echo 10 ;; rootfs_data) echo 8 ;; *) return 1 ;; esac
	}
	cat() {
		case "$1" in
		/sys/class/mtd/mtd10/offset) echo 66060288 ;;
		/sys/class/mtd/mtd10/size) echo 49283072 ;;
		/sys/class/block/mtdblock8/dev) echo 31:8 ;;
		*) command cat "$@" ;;
		esac
	}
	mknod() { [ "$*" = '/dev/mtdblock8 b 31 8' ]; }
	mktemp() { mkdir "$fixture/mount" && echo "$fixture/mount"; }
	mount() {
		[ "$*" = "-t jffs2 -o ro,noatime /dev/mtdblock8 $fixture/mount" ] || return 1
		[ "$local_case" != mount_failure ] || return 1
		case "$local_case" in
		missing) return 0 ;;
		legacy) config="$fixture/mount/etc/config" ;;
		*) config="$fixture/mount/upper/etc/config" ;;
		esac
		mkdir -p "$config" && touch "$config/fstab"
	}
	umount() { rm -rf "$1/upper" "$1/etc"; }
	uci() {
		[ "$1" = -c ] && [ -r "$2/fstab" ] || return 1
		case "$5" in
		fstab.e2631_extroot.enabled) [ "$local_case" = disabled ] && echo 0 || echo 1 ;;
		fstab.e2631_extroot.device) [ "$local_case" = other_device ] && echo /dev/ubi1_0 || echo /dev/ubi0_0 ;;
		fstab.e2631_extroot.target) echo /overlay ;;
		esac
	}
	ubiattach() { printf '%s\n' "$*" >> "$fixture/attach"; return 1; }
	e2631_userdata_preinit
	case "$local_case" in
	enabled|legacy) [ "$(cat "$fixture/attach" 2>/dev/null)" = '-d 0 /dev/ubi_ctrl -m 10' ] ;;
	*) [ ! -e "$fixture/attach" ] ;;
	esac
)

for preinit_case in enabled legacy missing disabled other_device mount_failure; do
	run_preinit "$preinit_case" && ok "preinit userdata policy: $preinit_case" ||
		bad "preinit userdata policy: $preinit_case"
done

[ "$FAIL" = 0 ] && echo "verdict: ALL-PASS" || echo "verdict: FAIL"
exit $FAIL
