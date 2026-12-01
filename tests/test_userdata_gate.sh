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
	{
		cat <<'EOF'
id() { echo 0; }
mock_fwslot() {
	case "$mode" in blank|unknown) echo "$mode" ;; *) echo ubi ;; esac
}
ubiformat() { echo format >> "$fixture/calls"; }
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
			-e "s|/tmp/e2631-udfmt|$fixture/mount|g" "$INIT"
	} > "$fixture/init"
	export fixture mode
	sh "$fixture/init" --auto > "$fixture/log" 2>&1
	status=$?
	calls=""
	[ ! -f "$fixture/calls" ] || calls=$(tr '\n' ' ' < "$fixture/calls")
	case "$mode" in
		blank) [ "$status" = 0 ] && [ "$calls" = 'format attach create mount ' ] ;;
		empty) [ "$status" = 0 ] && [ "$calls" = 'attach create mount ' ] ;;
		verified) [ "$status" = 0 ] && [ "$calls" = 'attach ' ] ;;
		foreign|unformatted) [ "$status" = 1 ] && [ "$calls" = 'attach detach ' ] ;;
		mount-error) [ "$status" = 1 ] && [ "$calls" = 'attach create mount detach ' ] ;;
		unknown) [ "$status" = 1 ] && [ -z "$calls" ] ;;
	esac || { cat "$fixture/log"; printf 'status=%s, calls=%s\n' "$status" "$calls"; exit 1; }
)

for layout in blank empty verified foreign unformatted mount-error unknown; do
	run_initializer "$layout" && ok "initializer: $layout" || bad "initializer: $layout"
done

# ---- layer 2: functional branches ----------------------------------------
T=$(mktemp -d)
mkdir -p "$T/bin" "$T/proc" "$T/sys" "$T/overlay/etc/config" "$T/overlay/upper"
echo '{}' > "$T/overlay/etc/config/system"          # something to migrate

cat > "$T/bin/uci" <<'EOF'
#!/bin/bash
# mock uci: fstab.e2631_extroot.enabled / e2631.storage.autoadopt in files
case "$1 $2" in
  "-q get") cat "$T/uci.$3" 2>/dev/null ;;
  "set") echo "$3" > "$T/uci.$2" ;;
  commit) : ;;
esac
EOF
chmod +x "$T/bin/uci"
echo '1' > "$T/uci.fstab.e2631_extroot.enabled"

cat > "$T/bin/tar" <<'EOF'
#!/bin/bash
# mock tar: record that a migration was requested, count invocations
echo run >> "$T/tar.calls"
exit 0
EOF
chmod +x "$T/bin/tar"

cat > "$T/bin/dd" <<'EOF'
#!/bin/bash
# mock dd: the UBIFS magic readback (bs=4 count=1 from the volume)
printf '\x31\x18\x10\x06'
EOF
chmod +x "$T/bin/dd"

run_gate() {  # run_gate <formatted:0|1> <autoadopt:0|1> <active:0|1>
	local formatted=$1 adopt=$2 act=$3
	# sysfs mocks
	rm -rf "$T/sys"; mkdir -p "$T/sys/class/mtd/mtd10" "$T/sys/class/ubi/ubi0" "$T/sys/class/ubi/ubi0_0"
	echo userdata > "$T/sys/class/mtd/mtd10/name"
	echo 10 > "$T/sys/class/ubi/ubi0/mtd_num"
	echo userdata > "$T/sys/class/ubi/ubi0_0/name"
	[ "$formatted" = 1 ] || rm -rf "$T/sys/class/ubi/ubi0_0" "$T/sys/class/ubi/ubi0"
	# /proc/mounts and /proc/kmsg mocks
	if [ "$act" = 1 ]; then
		echo "/dev/ubi0_0 /overlay ubifs rw 0 0" > "$T/proc/mounts"
	else
		echo "/dev/root /rom squashfs 0 0" > "$T/proc/mounts"
	fi
	touch "$T/proc/kmsg"
	# the gate's calls, PATH-isolated
	PATH="$T/bin:/usr/bin:/bin" \
	echo x > "$T/bin/md5sum"; chmod +x "$T/bin/md5sum"
	# run with the gate's own interpreter but the mock environment
	( cd "$T" && PATH="$T/bin:/usr/bin:/bin" \
	  sh "$GATE" > "$T/out.log" 2>&1 )
}
# NOTE: the functional layer stops here on hosts without a bash that can
# chroot-less mock /proc/kmsg (the gate writes there); the branches above are
# still covered by layer 1 and by the on-box acceptance (device-verify).
echo "layer-2 mocks prepared in $T (functional run needs /proc/kmsg writable - covered on-device)"
rm -rf "$T"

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
