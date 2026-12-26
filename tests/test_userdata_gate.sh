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
	ok "automatic userdata initialization is enabled by default" ||
	bad "userdata is not enabled by default"

for value in 0 1 invalid missing; do
	if ( . "$GATE"; uci() { [ "$value" != missing ] && printf '%s\n' "$value"; }; autoadopt ); then
		[ "$value" = 1 ] && ok "explicit opt-in permits automatic formatting" ||
			bad "autoadopt accepted $value"
	else
		[ "$value" != 1 ] && ok "autoadopt rejects $value" || bad "autoadopt rejected explicit opt-in"
	fi
done

grep -q 'tar-gnu --xattrs.*-C /overlay' "$GATE" &&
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
	case "$mode" in
		rebuild-ubifs) echo '/dev/ubi0_0 /overlay ubifs rw 0 0' >> "$fixture/mounts" ;;
		rebuild*) echo '/dev/mtdblock8 /overlay jffs2 rw,noatime 0 0' >> "$fixture/mounts" ;;
	esac
	if [ "$mode" = rebuild-attached ] || [ "$mode" = rebuild-detach-error ]; then
		mkdir "$fixture/sys/class/ubi/ubi0"
		echo 10 > "$fixture/sys/class/ubi/ubi0/mtd_num"
	fi
	{
		cat <<'EOF'
id() { echo 0; }
e2631_create_devnode() { :; }
mock_fwslot() {
	case "$mode" in
		blank|format-error) echo blank ;;
		unknown|no-good-blocks) echo "$mode" ;;
		interrupted) echo other ;;
		rebuild*) return 1 ;;
		*) echo ubi ;;
	esac
}
ubiformat() { echo format >> "$fixture/calls"; [ "$mode" != format-error ]; }
ubiattach() {
	echo attach >> "$fixture/calls"
	mkdir -p "$fixture/sys/class/ubi/ubi0"
	echo 10 > "$fixture/sys/class/ubi/ubi0/mtd_num"
	echo 3 > "$fixture/sys/class/ubi/ubi0/bad_peb_count"
	[ "$mode" != rebuild-count-mismatch ] || echo 4 > "$fixture/sys/class/ubi/ubi0/bad_peb_count"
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
ubidetach() { echo detach >> "$fixture/calls"; [ "$mode" != rebuild-detach-error ]; }
mount() {
	echo mount >> "$fixture/calls"
	[ "$mode" != mount-error ]
}
umount() { :; }
dd() { [ "$mode" = unformatted ] || printf '\061\030\020\006'; }
uci() { echo "uci $*" >> "$fixture/calls"; }
qualify() {
	echo qualify >> "$fixture/calls"
	[ "$mode" != rebuild-qualification-error ] || return 2
	echo 3
}
activate() { echo activate >> "$fixture/calls"; [ "$mode" != rebuild-activation-error ]; }
EOF
		sed -e "s|/sys/class/|$fixture/sys/class/|g" \
			-e '\|^\. /lib/functions/e2631-userdata.sh|d' \
			-e "s|/proc/mounts|$fixture/mounts|g" \
			-e "s|/dev/mtd|$fixture/dev/mtd|g" \
			-e 's/e2631-fwslot/mock_fwslot/g' \
			-e 's|/usr/libexec/e2631-userdata-qualify|qualify|' \
			-e 's|/etc/init.d/e2631-userdata activate|activate|' \
			-e 's/\[ -t 0 \]/[ "$mode" != rebuild-no-tty ]/' \
			-e "s|/tmp/e2631-userdata-init.lock|$fixture/lock|g" \
			-e "s|/tmp/e2631-udfmt|$fixture/mount|g" "$INIT"
	} > "$fixture/init"
	export fixture mode
	case "$mode" in
		rebuild*) arg=--rebuild ;;
		*) arg=--auto ;;
	esac
	answer=ERASE_USERDATA_PARTITION
	[ "$mode" != rebuild-denied ] || answer=no
	printf '%s\n' "$answer" | sh "$fixture/init" "$arg" > "$fixture/log" 2>&1
	status=$?
	[ ! -d "$fixture/lock" ] || exit 1
	calls=""
	[ ! -f "$fixture/calls" ] || calls=$(tr '\n' ' ' < "$fixture/calls")
	policy='uci set e2631.storage.autoadopt=0 uci commit e2631 uci set fstab.e2631_extroot.enabled=0 uci commit fstab '
	case "$mode" in
		blank) [ "$status" = 0 ] && [ "$calls" = 'format attach create mount ' ] ;;
		rebuild) [ "$status" = 0 ] && [ "$calls" = "${policy}qualify attach create mount activate " ] ;;
		rebuild-attached) [ "$status" = 0 ] && [ "$calls" = "detach ${policy}qualify attach create mount activate " ] ;;
		rebuild-detach-error) [ "$status" = 1 ] && [ "$calls" = 'detach ' ] ;;
		rebuild-qualification-error) [ "$status" = 1 ] && [ "$calls" = "${policy}qualify " ] ;;
		rebuild-count-mismatch) [ "$status" = 1 ] && [ "$calls" = "${policy}qualify attach create mount detach " ] ;;
		rebuild-activation-error) [ "$status" = 1 ] && [ "$calls" = "${policy}qualify attach create mount activate detach " ] ;;
		format-error) [ "$status" = 1 ] && [ "$calls" = 'format ' ] ;;
		empty) [ "$status" = 0 ] && [ "$calls" = 'attach create mount ' ] ;;
		verified) [ "$status" = 0 ] && [ "$calls" = 'attach ' ] ;;
		foreign|unformatted) [ "$status" = 1 ] && [ "$calls" = 'attach detach ' ] ;;
		mount-error) [ "$status" = 1 ] && [ "$calls" = 'attach create mount detach ' ] ;;
		*) [ "$status" = 1 ] && [ -z "$calls" ] ;;
	esac || { cat "$fixture/log"; printf 'status=%s, calls=%s\n' "$status" "$calls"; exit 1; }
)

for layout in blank empty verified foreign unformatted mount-error unknown interrupted \
	format-error wrong-offset busy mounted no-good-blocks \
	rebuild rebuild-denied rebuild-no-tty rebuild-ubifs rebuild-attached rebuild-detach-error \
	rebuild-qualification-error rebuild-count-mismatch rebuild-activation-error; do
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
		attempted) touch "$fixture/attempted" ;;
	esac
	sed -e "s|/proc/mounts|$fixture/mounts|g" -e "s|/dev/kmsg|$fixture/kmsg|g" \
	    -e "s|/tmp/e2631-userdata-attempted|$fixture/attempted|g" \
	    -e "s|/tmp/e2631-adopt|$fixture/mount|g" \
	    -e "s|/tmp/e2631-userdata-init.lock|$fixture/lock|g" \
	    -e "s|/overlay/upper|$fixture/overlay/upper|g" \
	    -e "s|-C /overlay |-C $fixture/overlay |g" \
	    -e 's|/usr/libexec/tar-gnu|tar|g' \
	    -e 's|/sbin/e2631-userdata-init|mock_init|g' "$GATE" > "$fixture/gate"
	. "$fixture/gate"
	vol_device() { echo /dev/ubi0_0; }
	ubifs_formatted() { [ "$mode" != fallback ]; }
	mock_init() { touch "$fixture/unexpected"; return 1; }
	uci() {
		case "$1" in
			-q)
				case "$3:$mode" in
					fstab.e2631_extroot.enabled:fallback|e2631.storage.autoadopt:attempted) echo 1 ;;
					*) echo 0 ;;
				esac ;;
			set|commit) echo "$*" >> "$fixture/uci" ;;
		esac
	}
	mount() {
		echo "$*" >> "$fixture/calls"
		[ ! -d "$fixture/volume-upper" ] || { mv "$fixture/volume-upper" "${@: -1}/upper" || return 1; }
	}
	umount() {
		[ ! -d "$1/upper" ] || { mv "$1/upper" "$fixture/volume-upper" || return 1; }
	}
	tar() {
		if [ "$mode" = corrupt ] && [ "$1" = -C ] && [ "$3" = -cf ]; then
			return 1
		fi
		command tar "$@"
	}
	case "$mode" in
		corrupt|migrate) activate 2>"$fixture/err" ;;
		*) start 2>"$fixture/err" ;;
	esac
	rc=$?
	[ ! -d "$fixture/lock" ] || exit 1
	[ ! -f "$fixture/unexpected" ] || exit 1
	case "$mode" in
		active|disabled|attempted) [ "$rc" = 0 ] && [ ! -f "$fixture/calls" ] ;;
		readonly|fallback) [ "$rc" = 1 ] && [ ! -f "$fixture/calls" ] ;;
		corrupt) [ "$rc" = 1 ] && grep -q 'ro,chk_data_crc' "$fixture/calls" && [ ! -f "$fixture/uci" ] ;;
		migrate) [ "$rc" = 0 ] && [ "$(cat "$fixture/volume-upper/settings")" = config ] &&
			grep -q 'ro,chk_data_crc' "$fixture/calls" &&
			grep -q 'enabled=1' "$fixture/uci" &&
			grep -q 'commit fstab' "$fixture/uci" ;;
	esac
)
for gate_case in active readonly fallback disabled attempted corrupt migrate; do
	run_gate "$gate_case" && ok "activation: $gate_case" || bad "activation: $gate_case"
done

PREINIT="$(dirname "$GATE")/../../lib/preinit/79_e2631_userdata"
run_preinit() (
	local_case=$1
	fixture=$(mktemp -d)
	trap 'rm -rf "$fixture"' EXIT
	boot_hook_add() { :; }
	printf '%s\n' '/dev/root / squashfs ro 0 0' > "$fixture/boot-mounts"
	[ "$local_case" != ramboot ] || : > "$fixture/boot-mounts"
	unset E2631_EXTROOT_CONFIG
	sed -e '\|^\. /lib/functions/e2631-userdata.sh|d' \
	    -e "s|/proc/mounts|$fixture/boot-mounts|g" -e "s|/dev/kmsg|$fixture/kmsg|g" \
	    -e "s|/tmp/e2631-userdata-attempted|$fixture/attempted|g" \
	    -e 's|/sbin/e2631-userdata-init|mock_init|g' "$PREINIT" > "$fixture/preinit"
	. "$fixture/preinit"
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
	e2631_create_devnode() { :; }
	mktemp() {
		local name="${2##*/}"
		mkdir "$fixture/$name" && echo "$fixture/$name"
	}
	mount() {
		if [ "$2" = ubifs ]; then
			[ "$4" = ro,chk_data_crc ] && [ "$5" = /dev/ubi0_0 ] || return 1
			echo verify >> "$fixture/calls"
			case "$local_case" in
				verify_error) return 1 ;;
				corrupt_volume) mkdir "$6/upper" ;;
			esac
			return 0
		fi
		[ "$*" = "-t jffs2 -o ro,noatime /dev/mtdblock8 $fixture/e2631-extroot.XXXXXX" ] || return 1
		[ "$local_case" != mount_failure ] || return 1
		case "$local_case" in
			fresh|reused|init_error|verify_error|corrupt_volume|config_error|fstools_error|opt_out) return 0 ;;
			populated) mkdir -p "$6/upper" && touch "$6/upper/settings"; return $? ;;
			legacy) config="$6/etc/config" ;;
			*) config="$6/upper/etc/config" ;;
		esac
		mkdir -p "$config" && touch "$config/fstab"
	}
	umount() { rm -rf "$1/upper" "$1/etc"; }
	uci() {
		if [ "$*" = '-q get e2631.storage.autoadopt' ]; then
			[ "$local_case" != opt_out ] && echo 1 || echo 0
			return 0
		fi
		[ "$1" = -c ] && [ -r "$2/fstab" ] || return 1
		case "$5" in
		fstab.e2631_extroot.enabled) [ "$local_case" = disabled ] && echo 0 || echo 1 ;;
		fstab.e2631_extroot.device) [ "$local_case" = other_device ] && echo /dev/ubi1_0 || echo /dev/ubi0_0 ;;
		fstab.e2631_extroot.target) echo /overlay ;;
		esac
	}
	tar() { [ "$local_case" != corrupt_volume ] || return 1; command tar "$@"; }
	ubiattach() { printf '%s\n' "$*" >> "$fixture/attach"; return 1; }
	ubidetach() { echo detach >> "$fixture/calls"; }
	mock_init() { echo init >> "$fixture/calls"; [ "$*" = --auto ] && [ "$local_case" != init_error ]; }
	e2631_prepare_extroot_config() {
		echo config >> "$fixture/calls"
		[ "$local_case" != config_error ]
	}
	e2631_userdata_preinit
	case "$local_case" in
	enabled|legacy) [ "$(cat "$fixture/attach" 2>/dev/null)" = '-d 0 /dev/ubi_ctrl -m 10' ] ;;
		fresh|reused|fstools_error)
			[ -d "$E2631_EXTROOT_CONFIG" ] && [ -e "$fixture/attempted" ] || exit 1
			[ "$local_case" = fstools_error ] || echo '/dev/ubi0_0 /overlay ubifs rw,relatime 0 0' >> "$fixture/boot-mounts"
			e2631_userdata_after_mount_root
			[ ! -d "$fixture/e2631-fstab.XXXXXX" ] && [ -z "${E2631_EXTROOT_CONFIG:-}" ] || exit 1
			calls='init verify config '
			[ "$local_case" != fstools_error ] || calls='init verify config detach '
			[ "$(tr '\n' ' ' < "$fixture/calls")" = "$calls" ] ;;
		init_error|verify_error|corrupt_volume|config_error)
			[ -z "${E2631_EXTROOT_CONFIG:-}" ] && [ -e "$fixture/attempted" ] || exit 1
			e2631_userdata_after_mount_root
			grep -q 'first-boot setup failed' "$fixture/kmsg" || exit 1
			case "$local_case" in
				init_error) calls='init ' ;;
				config_error) calls='init verify config detach ' ;;
				*) calls='init verify detach ' ;;
			esac
			[ "$(tr '\n' ' ' < "$fixture/calls")" = "$calls" ] ;;
		*) [ ! -e "$fixture/attach" ] && [ ! -e "$fixture/calls" ] ;;
	esac
)

for preinit_case in enabled legacy disabled other_device mount_failure ramboot opt_out populated \
	fresh reused init_error verify_error corrupt_volume config_error fstools_error; do
	run_preinit "$preinit_case" && ok "preinit userdata policy: $preinit_case" ||
		bad "preinit userdata policy: $preinit_case"
done

[ "$FAIL" = 0 ] && echo "verdict: ALL-PASS" || echo "verdict: FAIL"
exit $FAIL
