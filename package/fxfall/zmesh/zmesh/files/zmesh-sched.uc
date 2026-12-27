#!/usr/bin/env ucode
// SPDX-License-Identifier: GPL-2.0-only
'use strict';

/*
 * Schedule rules (zmesh "timer" sections), guest auto-off and the stored LED
 * switch. /etc/init.d/zmesh-sched starts it once a minute; every start works
 * out what should be off now, does what changed and ends.
 *
 * What is off by schedule is only in <run dir>/sched.json: sync-local-wifi
 * and zmeshd.init read it there. After a reboot everything is on until the
 * clock is right and a rule applies.
 *
 *   --clear   nothing is scheduled any more: undo what is off
 *
 * Exit code 3: nothing left to watch.
 */
import { access, mkdir, open, readfile, rename, unlink, writefile } from 'fs';
import { cursor } from 'uci';

const RUN = getenv('ZMESH_SCHED_RUN') || '/var/run/zmesh';
const STATE = `${RUN}/sched.json`;
/* Set by /etc/hotplug.d/ntp/50-zmesh-sched after a time server answered */
const TIME_OK = `${RUN}/time-valid`;
/* Uptime at which the guest Wi-Fi goes off, while the time is not known */
const GUEST_END = `${RUN}/guest-end`;
const REBOOT_DIR = getenv('ZMESH_SCHED_ETC') || '/etc/zmesh';
const REBOOT_STAMP = `${REBOOT_DIR}/sched-reboot`;
const REBOOT_WINDOW = 5;	/* minutes after the start time */
const REBOOT_MIN_UPTIME = 600;
const TEST_LOG = getenv('ZMESH_SCHED_LOG');

const confdir = getenv('ZMESH_UCI_CONFDIR');
const uci = confdir ? cursor(confdir) : cursor();
const now = +(getenv('ZMESH_SCHED_NOW') || time());
const uptime = +(getenv('ZMESH_SCHED_UPTIME') || split(readfile('/proc/uptime') || '0', ' ')[0]);

function run(cmd) {
	if (!TEST_LOG)
		return system(`${cmd} >/dev/null 2>&1`) == 0;
	const f = open(TEST_LOG, 'a');
	f.write(`${cmd}\n`);
	f.close();
	return !access(`${TEST_LOG}.fail`);
}

function log(msg) {
	run(`logger -t zmesh-sched '${msg}'`);
}

function minutes(s) {
	const m = match('' + (s ?? ''), /^([0-9]{1,2}):([0-9]{2})$/);
	return (m && +m[1] < 24 && +m[2] < 60) ? +m[1] * 60 + +m[2] : null;
}

/* Is @min of weekday @wday in the rule? The day of a rule is the one it starts on */
function rule_active(r, wday, min) {
	const from = minutes(r.start), to = minutes(r.end);
	if (from == null || to == null || from == to)
		return false;
	if (from < to)
		return r.days[wday] && min >= from && min < to;
	return (r.days[wday] && min >= from) || (r.days[(wday + 6) % 7] && min < to);
}

uci.load('zmesh');
const g = uci.get_all('zmesh', 'global') || {};
const controller = g.enabled == '1' && g.fttr_slave != '1' && !(g.role in [ 'agent', 'slave' ]);
const rules = [];
if (controller && !('--clear' in ARGV))
	uci.foreach('zmesh', 'timer', (s) => {
		const days = {};
		for (let d in split('' + (s.days || '0,1,2,3,4,5,6'), ','))
			days[trim(d)] = true;
		if (s.enabled != '0')
			push(rules, { scope: s.scope || 'all', start: s.start, end: s.end, days });
	});

mkdir(RUN, 0700);
let st = {};
try { st = json(readfile(STATE)); } catch (e) {}
if (type(st) != 'object')
	st = {};
/* What the units were told last: a step that failed is done again */
const done = (type(st.done) == 'object') ? st.done : {};

const time_ok = !!access(TIME_OK);
const lt = localtime(now);
const min = lt.hour * 60 + lt.min;
const wday = lt.wday % 7;
const want = { all: false, guest: false, led: false };
let reboot_key = null;
if (time_ok)
	for (let r in rules) {
		if (r.scope != 'reboot') {
			if (r.scope in want && rule_active(r, wday, min))
				want[r.scope] = true;
			continue;
		}
		const from = minutes(r.start);
		if (from != null && r.days[wday] && min >= from && min < from + REBOOT_WINDOW)
			reboot_key = sprintf('%04d-%02d-%02d %s', lt.year, lt.mon, lt.mday, r.start);
	}

/* Guest Wi-Fi: off after guest_duration_hours. The end is stored as a date
 * once the time is known, so a reboot does not start it again. */
let guest_left = 0, guest_expired = false;
const dur = +(g.guest_duration_hours || 0) * 3600;
if (controller && !('--clear' in ARGV) && g.guest_enabled == '1' && dur > 0) {
	const mono = +(readfile(GUEST_END) || 0);
	if (time_ok) {
		let until = +(g.guest_until || 0);
		if (!until || until > now + dur) {
			until = now + ((!until && mono) ? int(mono - uptime) : dur);
			uci.set('zmesh', 'global', 'guest_until', '' + int(until));
			uci.commit('zmesh');
		}
		unlink(GUEST_END);
		guest_left = until - now;
	} else {
		if (!mono)
			writefile(GUEST_END, `${int(uptime + dur)}\n`);
		guest_left = (mono || uptime + dur) - uptime;
	}
	if (guest_left <= 0) {
		guest_left = 0;
		guest_expired = true;
		unlink(GUEST_END);
		uci.set('zmesh', 'global', 'guest_enabled', '0');
		uci.delete('zmesh', 'global', 'guest_until');
		uci.commit('zmesh');
		log('guest Wi-Fi switched off, its time is over');
	}
}

function save_state() {
	writefile(`${STATE}.tmp`, sprintf('%J\n', { ...want, guest_left: int(guest_left), done }));
	rename(`${STATE}.tmp`, STATE);
}
save_state();

/* The stored LED switch is applied by nothing else after a reboot */
const led_off = want.led || (g.led_enabled == '0' && !('--clear' in ARGV));
const rpc = (o) => run(sprintf("ubus -t 60 call luci.zmesh sched_apply '%J'", o));

if (want.all != !!done.all) {
	log(want.all ? 'Wi-Fi off by schedule' : 'Wi-Fi on again');
	/* This unit, then the settings zmeshd sends to the agents */
	run('/etc/init.d/zmeshd reload');
	rpc({ bands: true });
	done.all = want.all;
	done.guest = want.guest;
} else if (guest_expired) {
	run('/etc/init.d/zmeshd reload');
	done.guest = want.guest;
} else if (want.guest != !!done.guest) {
	log(want.guest ? 'guest Wi-Fi off by schedule' : 'guest Wi-Fi on again');
	run('/usr/libexec/zmesh/sync-local-wifi');
	done.guest = want.guest;
}
const led_nodes = g.led_enabled != '0' && want.led != !!done.led_all;
if ((led_off == !!done.led && !led_nodes) || rpc({ led: !led_off, nodes: led_nodes })) {
	done.led = led_off;
	done.led_all = want.led;
}
save_state();

if (reboot_key && uptime >= REBOOT_MIN_UPTIME && trim(readfile(REBOOT_STAMP) || '') != reboot_key) {
	/* Never without the mark on the flash: it is what prevents a second reboot */
	mkdir(REBOOT_DIR, 0700);
	const f = open(`${REBOOT_STAMP}.tmp`, 'w', 0600);
	const ok = f && f.write(`${reboot_key}\n`) && f.flush();
	f?.close();
	if (ok && rename(`${REBOOT_STAMP}.tmp`, REBOOT_STAMP) && run('sync') &&
	    trim(readfile(REBOOT_STAMP) || '') == reboot_key) {
		log('reboot by schedule');
		run('reboot');
	} else {
		log('no reboot: the time of the last one cannot be stored');
	}
}

exit((length(rules) || guest_left > 0 || led_off != !!done.led) ? 0 : 3);
