'use strict';
/* Host harness of tests/test_radio_rpc.sh: ucode test_radio_rpc.uc <dir> */
import { cursor } from 'uci';
import { readfile, unlink, writefile } from 'fs';

const D = ARGV[0];
let fails = 0;

function check(got, want, what) {
	const ok = sprintf('%J', got) == sprintf('%J', want);
	print((ok ? 'ok    ' : 'FAIL  ') + what + (ok ? '' : `: ${sprintf('%J', got)}, want ${sprintf('%J', want)}`) + '\n');
	if (!ok) fails++;
}

/* refuse: hostapd methods that fail; like the real module, error() forgets what it returned */
let hap = {}, wst = null, fst = null, calls = [], refuse = {}, err = null;
global.__nl = {};
global.__synced = 0;
global.__reloaded = 0;
global.__hup = 0;
global.__sched = {};
global.__ubus = {
	list: () => map(keys(hap), (n) => 'hostapd.' + n),
	error: () => { const e = err; err = null; return e; },
	call: (o, m, a) => {
		push(calls, [ o, m, a ]);
		err = refuse[m];
		if (err)
			return null;
		return (o == 'network.wireless') ? wst : ((o == 'zte.fttr') ? fst : hap[substr(o, 8)]?.[m]);
	}
};
const m = loadfile(D + '/luci.zmesh')()['luci.zmesh'];

const ME = '02:00:00:00:00:01', N = '02:00:00:00:00:81', S = '02:00:00:00:00:82', C = '02:00:00:00:00:c1';
function reply(name, obj) {
	if (obj == null)
		unlink(`${D}/reply/${name}`);
	else
		writefile(`${D}/reply/${name}`, sprintf('%J', { result: obj }));
}
function conf(node, extra) {
	writefile('/etc/config/zmesh', "config zmesh 'global'\n\toption enabled '1'\n\toption role 'controller'\n\toption ssid 'Home'\n" +
		(extra || '') + (node || ''));
}
function nodesec(mac, opts) {
	let s = `config node 'node_${replace(mac, /:/g, '_')}'\n\toption node_id '${mac}'\n`;
	for (let k, v in opts)
		s += `\toption ${k} '${v}'\n`;
	return s;
}
function stored(mac, o) {
	return cursor().get('zmesh', 'node_' + replace(mac, /:/g, '_'), o);
}
function save(p) {
	writefile(D + '/ctl.args', '');
	return m.save_node_override.call({ args: { payload: p } });
}
/* What zmesh-ctl was told to do, reads left out */
function sent() {
	return filter(split(trim(readfile(D + '/ctl.args') || ''), '\n'),
		(l) => length(l) && !(l in [ 'nodes', 'dashboard' ]));
}
function action(l) {
	const f = split(l, ' ', 4);
	return [ f[1], f[2], json(f[3] || '{}') ];
}

writefile('/etc/config/wireless', '');
writefile('/etc/config/system', '');
writefile('/etc/config/network', '');
reply('dashboard', { al_mac: ME });

/* 1. a zmesh-ext node with the radio settings */
const ext_radio = {
	ruid: '02:00:00:00:00:91', bssid: '02:00:00:00:00:92', ssid: 'Home-5G', band: '5g', subband: '5gh', live: true, up: true,
	disabled: false, channel: 149, bw_mhz: 80, htmode: 'HE80', txpower: 23, chan_util_pct: 0, sta_count: 2,
	cfg_channel: 0, cfg_htmode: 'HE80', cfg_txpower: 0, cfg_state: 'pending', cfg_error: '',
	supported_channels: [ 'auto', '36', '149', '165' ], supported_htmodes: [ 'HE20', 'HE80', 'HE160' ]
};
reply('nodes', { nodes: [
	{ al_mac: N, proto_id: 'zmesh_ext', online: true, capabilities: { radio_cfg: true, radio_override: true }, radios: [ ext_radio ] },
	{ al_mac: S, proto_id: 'zte_oem', name: 'Stock', online: true, capabilities: { radio_cfg: true, radio_override: true }, radios: [
		{ band: '5g', bssid: '02:00:00:00:00:93', ssid: 'Home', channel: 48, bw_mhz: null, htmode: null, txpower: null, disabled: false } ],
	  clients: [ { mac: C, bssid: '02:00:00:00:00:93' } ] }
] });
reply('radio_cfg', { ok: true, queued: true, online: true });
conf(nodesec(N, { band_5gh_channel: '149', band_2g_channel: '6' }));
let r = save({ node_id: N, alias: 'x', band_5gh_channel: '149', band_5gh_htmode: 'HE80', band_5gh_txpower: '15', band_5gh_power_level: 'low', band_5gh_disabled: false });
check([ r.ok, r.queued, r.online, r.warning ], [ true, true, true, '' ], 'ext: saved and queued');
check(map(sent(), action), [ [ N, 'radio_cfg', { band: '5gh', replace: true, channel: 149, htmode: 'HE80', txpower: 15 } ] ],
	'ext: the complete settings of the shown band, 5gh, dBm before level, no sync');
check([ global.__hup, global.__reloaded ], [ 1, 0 ], 'ext: zmeshd.json is written again, once, by a reload only');
check(stored(N, 'band_2g_channel'), '6', 'a band that was not shown keeps its settings');
check(stored(N, 'band_5gh_disabled'), null, 'an unticked "disabled" is not stored');
r = save({ node_id: N, power_only: true, band_5gh_power_level: 'high', band_5gh_txpower: '' });
check(action(sent()[0])[2], { band: '5gh', replace: true, channel: 149, htmode: 'HE80', power_level: 'high' },
	'ext: a power change keeps channel and width');
r = save({ node_id: N, band_5gh_channel: '', band_5gh_htmode: '', band_5gh_txpower: '', band_5gh_power_level: '', band_5gh_disabled: false });
check(action(sent()[0])[2], { band: '5gh', replace: true }, 'ext: everything cleared: empty set');
global.__hup = 0;
r = save({ node_id: N, alias: 'room', alias_only: true });
check([ r.ok, sent(), stored(N, 'alias') ], [ true, [], 'room' ], 'only the alias: nothing sent');
r = save({ node_id: N, band_5gh_channel: '165', band_5gh_htmode: '' });
check([ r.ok, sent() ], [ false, [] ], 'ext: 165 with the 80 MHz the node has: refused');
r = save({ node_id: N, band_5gh_channel: '100' });
check([ r.ok, sent() ], [ false, [] ], 'ext: channel the node does not have');
r = save({ node_id: N, band_5g_channel: '36' });
check([ r.ok, sent() ], [ false, [] ], 'ext: radio the node does not have');
reply('radio_cfg', { ok: true, queued: true, online: false });
r = save({ node_id: N, band_5gh_channel: '36' });
check([ r.ok, r.online ], [ true, false ], 'ext: node offline: queued');
reply('radio_cfg', { ok: false, error: 'mode not supported' });
global.__hup = 0;
r = save({ node_id: N, band_5gh_channel: '149' });
check([ r.ok, index(r.error, 'mode') < 0 && index(r.error, '频宽') > 0, stored(N, 'band_5gh_channel') ], [ false, true, '36' ], 'ext: refused: error, old value kept');

/* 2. a stock slave: only what changed, percent levels, each error */
reply('radio_cfg', { ok: true });
reply('txpower', { ok: false, error: 'unsupported' });
conf(nodesec(S, {}));
r = save({ node_id: S, band_5g_channel: '', band_5g_htmode: 'HE80', band_5g_power_level: '60' });
check(map(sent(), action), [ [ S, 'radio_cfg', { band: '5g', htmode: 'HE80' } ], [ S, 'txpower', { band: '5g', power_level: '60' } ] ],
	'stock: only the given fields, no channel');
check([ r.ok, r.partial, index(r.warning, 'allow_mf_set') > 0 ], [ true, true, true ], 'stock: the refused part is reported');
check([ stored(S, 'band_5g_htmode'), stored(S, 'band_5g_power_level') ], [ 'HE80', null ], 'stock: only what was taken is stored');
r = save({ node_id: S, power_only: true, band_5g_power_level: '60' });
check([ r.ok, length(r.error) > 0 ], [ false, true ], 'stock: nothing taken: an error');
r = save({ node_id: S, band_5g_txpower: '15' });
check([ r.ok, sent() ], [ false, [] ], 'stock: no dBm');
r = save({ node_id: S, band_5g_channel: '', band_5g_htmode: 'HE80' });
check([ r.ok, sent() ], [ true, [] ], 'stock: unchanged settings are not sent again');
r = save({ node_id: S, band_5g_htmode: '' });
check(action(sent()[0])[2], { band: '5g', htmode: 'auto' }, 'stock: cleared width');
check(global.__hup, 0, 'refused, or a stock slave: no reload');

/* 3. no capability */
reply('nodes', { nodes: [ { al_mac: N, proto_id: 'zmesh_ext', online: true, capabilities: { radio_cfg: false }, radios: [ ext_radio ] } ] });
conf();
r = save({ node_id: N, band_5gh_channel: '36' });
check([ r.ok, sent(), stored(N, 'band_5gh_channel') ], [ false, [], null ], 'old firmware: refused, nothing stored');

/* 4. what the pages get */
function topo(raw, g) {
	const u = cursor();
	u.load('zmesh');
	return global.__topo(u, { ...u.get_all('zmesh', 'global'), ...(g || {}) }, { al_mac: ME }, raw, 'disabled', []);
}
conf(nodesec(S, { band_5g_channel: '149', band_5g_txpower: '15', band_5g_htmode: 'HE160' }));
let t = topo([
	{ al_mac: S, proto_id: 'zte_oem', online: true, radios: [
		{ band: '5g', bssid: '02:00:00:00:00:93', channel: null, bw_mhz: null, htmode: null, txpower: null, chan_util_pct: null, disabled: false, live: false, up: false } ],
	  clients: [ { mac: C, bssid: '02:00:00:00:00:93' }, { mac: '02:00:00:00:00:c2' } ] },
	{ al_mac: N, proto_id: 'zmesh_ext', online: true, radios: [], capabilities: {} },
	{ al_mac: '02:00:00:00:00:83', proto_id: 'zmesh_ext', online: true, radios: [
		{ band: '5g', channel: 149 }, { band: '5g', channel: 36 }, { ...ext_radio, subband: '6g', band: '6g' } ] }
]);
const by = {};
for (let n in t.nodes)
	by[n.node_id] = n;
let rad = by[S].radios[0];
check([ rad.channel, rad.bw_mhz, rad.htmode, rad.txpower, rad.chan_util_pct, rad.txpower_label, rad.up ], [ null, null, null, null, null, '', null ],
	'unknown stays unknown, no stored value in its place');
check([ rad.requested.channel, rad.requested.htmode, rad.requested.txpower ], [ '149', 'HE160', 0 ], 'the stored settings are separate, no dBm for a stock slave');
check(by[N].radios, [], 'no invented radios');
check(by[N].capabilities.radio_cfg, false, 'no capability reported: none');
check(map(by['02:00:00:00:00:83'].radios, (x) => x.subband), [ '5g', '5gh', '6g' ], 'subband by order, not by channel');
check(by['02:00:00:00:00:83'].radios[2].chan_util_pct, 0, 'a measured 0 % is a value');
check(map(by[S].clients, (c) => c.band), [ '5G', '' ], 'client band from the BSSID, or unknown');

/* 5. local radios: one phy with two radios, one off, one in CAC */
writefile(D + '/board.json', sprintf('%J', { wlan: { phy0: { path: 'p0', info: { bands: {
	'2G': { modes: [ 'NOHT', 'HE20', 'HE40', 'EHT40' ] }, '5G': { modes: [ 'NOHT', 'HE80', 'HE80', 'EHT160' ] } } } } } }));
global.__nl = {
	NL80211_CMD_GET_WIPHY: [ { wiphy_name: 'phy0', path: 'p0', radios: [ null, { index: 1, freq_ranges: [ { start: 5000000, end: 5350000 } ] } ],
		wiphy_bands: [ { freqs: [ { freq: 2412 }, { freq: 2467, disabled: true } ] }, { freqs: [ { freq: 5180 }, { freq: 5745 } ] } ] } ],
	NL80211_CMD_GET_INTERFACE: [ { ifname: 'phy0.0-ap0', wiphy_freq: 2412, channel_width: 1, wiphy_tx_power_level: 2600 } ]
};
function dev(n, b, o) {
	let s = `config wifi-device '${n}'\n\toption path 'p0'\n\toption band '${b}'\n`;
	for (let k, v in o)
		s += `\toption ${k} '${v}'\n`;
	return s;
}
writefile('/etc/config/wireless', dev('radio0', '2g', { radio: 0, htmode: 'HE40', channel: 'auto' }) +
	dev('radio1', '5g', { radio: 1, htmode: 'EHT160', channel: '149' }) + dev('radio2', '5g', { disabled: 1, channel: 36 }));
wst = {
	radio0: { up: true, disabled: false, interfaces: [ { ifname: 'phy0.0-ap0' } ] },
	radio1: { up: true, disabled: false, interfaces: [ {}, { ifname: 'phy0.1-ap0' } ] },
	radio2: { up: false, disabled: true, interfaces: [] }
};
hap = { 'phy0.0-ap0': {
	get_status: { freq: 2412, channel: 1, bssid: '02:00:00:00:01:01', ssid: 'Home', airtime: { utilization: 180 }, op_class: 81 },
	get_clients: { clients: { [C]: { assoc: true, signal: -50 } } }
} };
conf(nodesec(ME, { band_5g_channel: '36' }));
t = topo([]);
let rs = t.nodes[0].radios;
check(map(rs, (x) => [ x.section, x.subband, x.live, x.starting, x.disabled ]),
	[ [ 'radio0', '2g', true, false, false ], [ 'radio1', '5g', false, true, false ], [ 'radio2', '5gh', false, false, true ] ],
	'local: a row for every wifi-device');
check([ rs[0].channel, rs[0].bw_mhz, rs[0].htmode, rs[0].cfg_htmode, rs[0].txpower, rs[0].chan_util_pct, rs[0].sta_count ],
	[ 1, 20, 'HE20', 'HE40', 26, 71, 1 ], 'local: measured values');
check([ rs[1].channel, rs[1].txpower, rs[1].cfg_state ], [ null, null, 'pending' ], 'local: nothing invented while it starts');
check([ rs[0].supported_channels, rs[0].supported_htmodes, rs[1].supported_channels, rs[1].supported_htmodes ],
	[ [ 'auto', '1' ], [ 'EHT40', 'HE40', 'HE20' ], [ 'auto', '36' ], [ 'EHT160', 'HE80' ] ], 'local: what the hardware has');
check([ t.has_triband_5gh, t.nodes[0].capabilities.radio_cfg ], [ true, true ], 'local: two 5G radios, can be set');
/* The kernel gives no path: it is read from sysfs, here there is none */
delete global.__nl.NL80211_CMD_GET_WIPHY[0].path;
global.__forget();
check(topo([]).nodes[0].radios[1].supported_channels, [ 'auto', '36' ], 'local: wiphy without a path');
/* Two 5G radios of one phy: which channels are whose comes from nl80211 or board.json */
const own_ranges = global.__nl.NL80211_CMD_GET_WIPHY[0].radios;
delete global.__nl.NL80211_CMD_GET_WIPHY[0].radios;
global.__forget();
rs = topo([]).nodes[0].radios;
check([ rs[1].cfg_state, rs[1].cfg_error, index(rs[1].supported_channels, '149') >= 0 ], [ 'pending', 'caps', true ],
	'local: channels not known yet: the setting is kept, with the reason');
const board = json(readfile(D + '/board.json'));
board.wlan.phy0.info.radios = [ { index: 1, freq_ranges: [ [ 5000000, 5350000 ] ] } ];
writefile(D + '/board.json', sprintf('%J', board));
global.__forget();
rs = topo([]).nodes[0].radios;
check([ rs[1].supported_channels, rs[1].cfg_error ], [ [ 'auto', '36' ], '' ], 'local: ranges from board.json');
global.__nl.NL80211_CMD_GET_WIPHY[0].radios = own_ranges;
check(topo([], { role: 'master' }).nodes[0].capabilities.radio_cfg, false, 'local: a wired-only controller has no radio settings');

const uci = cursor();
uci.load('wireless');
global.__uci = uci;
check(map(global.__devs(uci), (d) => [ d.name, d.subband ]), map(loadfile(D + '/bands.uc')(), (d) => [ d.name, d.band ]),
	'same bands as sync-local-wifi');
const combo = loadfile(D + '/combo.uc')();
let differ = 0;
for (let b in [ '2g', '5g', '6g' ])
	for (let c = 0; c <= 240; c++)
		for (let w in [ 20, 40, 80, 160, 320 ])
			if (!!combo(b, c, w) != !!global.__combo(b, c, w))
				differ++;
check(differ, 0, 'same channel rule as sync-local-wifi');

global.__synced = 0;
r = save({ node_id: ME, band_5g_channel: '36', band_5g_beacon_int: '200', ssid_override: 'Own' });
check([ r.ok, global.__synced, sent(), stored(ME, 'band_5g_beacon_int'), stored(ME, 'ssid_override') ], [ true, 1, [], '200', 'Own' ],
	'local: stored and applied here only');
r = save({ node_id: ME, band_2g_htmode: 'HE80' });
check([ r.ok, global.__synced ], [ false, 1 ], 'local: a width the chip does not have');
conf(null, "\toption fttr_slave '1'\n");
r = save({ node_id: ME, band_5g_channel: '36' });
check([ r.ok, global.__synced ], [ false, 1 ], 'local: Wi-Fi of an agent is not set here');

/* 6. refused actions and clients */
conf();
reply('nodes', { nodes: [
	{ al_mac: S, proto_id: 'zte_oem', name: 'Stock', online: true, radios: [
		{ band: '2g', bssid: '02:00:00:00:00:a2', ssid: 'Home', channel: 6 }, { band: '5g', bssid: '02:00:00:00:00:a5', ssid: 'Home', channel: 44 } ],
	  clients: [ { mac: '02:00:00:00:00:c5', bssid: '02:00:00:00:00:a5' } ] },
	{ al_mac: N, proto_id: 'zmesh_ext', online: true, radios: [ { band: '2g', bssid: '02:00:00:00:00:b2', ssid: 'Guest', channel: 6 } ] } ] });
function mesh(p) { return m.mesh_action.call({ args: { payload: p } }); }
function client(p) {
	writefile(D + '/ctl.args', '');
	calls = [];
	return m.client_action.call({ args: { payload: p } });
}
reply('reboot', { ok: false, error: 'not authenticated' });
r = mesh({ cmd: 'reboot', node_id: S });
check([ r.ok, length(r.error) > 0 ], [ false, true ], 'reboot refused by the module is an error');
r = mesh({ cmd: 'remove_node', node_id: 'fttr-ztegxxxxxxxx' });
check([ r.ok, index(r.error, 'FTTR') > 0 ], [ false, true ], 'an ONU cannot be removed here');
reply('led_off', { ok: false, error: 'io error' });
reply('nodes', { nodes: [ { al_mac: S, name: 'Stock', online: true, capabilities: { led: true } } ] });
r = mesh({ cmd: 'all_leds_off' });
check([ r.ok, r.affected_remote, index(r.warning, 'Stock') > 0 ], [ true, 0, true ], 'all LEDs: a node that refused is named');
reply('nodes', { nodes: [
	{ al_mac: S, proto_id: 'zte_oem', name: 'Stock', online: true, radios: [
		{ band: '2g', bssid: '02:00:00:00:00:a2', ssid: 'Home', channel: 6 }, { band: '5g', bssid: '02:00:00:00:00:a5', ssid: 'Home', channel: 44 } ],
	  clients: [ { mac: '02:00:00:00:00:c5', bssid: '02:00:00:00:00:a5' } ] },
	{ al_mac: N, proto_id: 'zmesh_ext', online: true, radios: [ { band: '2g', bssid: '02:00:00:00:00:b2', ssid: 'Guest', channel: 6 } ] } ] });

reply('block', { ok: false, error: 'unsupported' });
global.__synced = 0; global.__reloaded = 0;
r = client({ mac: C, action: 'ban' });
check([ r.ok, global.__synced, global.__reloaded, r.remote_dispatched, index(r.warning, 'Stock') > 0 ], [ true, 1, 1, 0, true ],
	'block: local MAC filter, zmeshd reloaded, nodes that cannot are named');
check(index(global.__at_reload, `node-action ${S} block`) >= 0, true, 'block: the nodes are told before zmeshd is restarted');
r = client({ mac: '02:00:00:00:00:cf', action: 'kick' });
check(r.ok, false, 'kick: a client that is nowhere');
r = client({ mac: C, action: 'kick' });
check([ r.ok, r.remote, length(filter(calls, (c) => c[1] == 'del_client')) ], [ true, false, 1 ], 'kick: local client');
refuse = { del_client: 'Not found', bss_transition_request: 'Not supported' };
r = client({ mac: C, action: 'kick' });
check([ r.ok, length(r.error) > 0 ], [ false, true ], 'kick: refused by hostapd');
reply('kick', { ok: false, error: 'unsupported' });
r = client({ mac: '02:00:00:00:00:c5', action: 'kick' });
check([ r.ok, length(filter(calls, (c) => c[1] == 'del_client')) ], [ false, 0 ], 'kick: refused by the node of the client');

reply('roam', { ok: true });
r = client({ mac: C, action: 'steer', target_node_id: S });
check([ r.ok, sent() ], [ true, [ `roam ${C} 02:00:00:00:00:a2` ] ], 'steer: AP of the band of the client');
r = client({ mac: C, action: 'steer', target_node_id: N });
check([ r.ok, sent() ], [ false, [] ], 'steer: target has another Wi-Fi name only');
reply('steer', { ok: true });
r = client({ mac: '02:00:00:00:00:c5', action: 'steer', target_node_id: ME });
check([ r.ok, map(sent(), action) ], [ true, [ [ S, 'steer', { sta_mac: '02:00:00:00:00:c5', target_bssid: '02:00:00:00:01:01', channel: 1, band: '5g', src_bssid: '02:00:00:00:00:a5' } ] ] ],
	'steer: remote client, one request with the channel');
reply('roam', { ok: false, error: 'sta_not_associated' });
r = client({ mac: C, action: 'steer', target_node_id: S });
check([ r.ok, length(filter(calls, (c) => c[1] == 'bss_transition_request')) ], [ false, 1 ], 'steer: refused by hostapd');
refuse = {};
r = client({ mac: C, action: 'steer', target_node_id: S });
const btm = filter(calls, (c) => c[1] == 'bss_transition_request')[0];
check([ r.ok, btm?.[2]?.neighbors ], [ true, [ '0200000000a206082200510' + '60e' ] ], 'steer: own request with a full neighbor report');

/* 7. ONUs without a match by serial number or MAC */
const fibre = [ { al_mac: N, proto_id: 'zmesh_ext', online: true, backhaul_port: 'fttr0' } ];
function fttr_ids() {
	return map(topo(fibre).nodes, (n) => [ n.fttr_sn || '', !!n.fttr_unmatched, n.alias == 'Attic' ]);
}
conf();
r = save({ node_id: 'fttr-zteg00000001', alias: 'Attic', alias_only: true });
check([ r.ok, sent() ], [ true, [] ], 'FTTR: the alias of an ONU is stored');
fst = { running: true, onus: [ { sn: 'ZTEG00000002', state: 'ONLINE', onu_id: 2 } ] };
check(fttr_ids(), [ [ '', false, false ], [ 'ZTEG00000002', false, false ] ], 'FTTR: one ONU, one node: linked');
push(fst.onus, { sn: 'ZTEG00000001', state: 'ONLINE', onu_id: 1 });
check(fttr_ids(), [ [ '', false, false ], [ '', true, false ], [ 'ZTEG00000002', false, false ], [ 'ZTEG00000001', false, true ] ],
	'FTTR: two ONUs: not guessed; the alias of an ONU is used');

/* 8. A band off for the whole mesh: agents through zmeshd.json, others directly */
function quick(o) {
	writefile(D + '/ctl.args', '');
	return m.save_quick.call({ args: { payload: { enabled: true, role: 'controller', ssid: 'Home', key: 'pass-1234', ...o } } });
}
const glob_opt = (o) => cursor().get('zmesh', 'global', o);
const owrt = (mac, off5) => ({ al_mac: mac, proto_id: 'owrt_ubus', online: true, capabilities: { radio_cfg: true }, radios: [
	{ band: '2.4g', disabled: false }, { band: '5g', disabled: off5 } ] });
fst = null;
reply('radio_cfg', { ok: true });
reply('nodes', { nodes: [ { al_mac: N, proto_id: 'zmesh_ext', online: true, capabilities: { radio_cfg: true }, radios: [ ext_radio ] },
	owrt(S, false), owrt(C, false) ] });
conf(nodesec(C, { band_5g_disabled: '1' }));
r = quick({ band_2g_disabled: false, band_5g_disabled: true });
check([ r.ok, r.warning, glob_opt('band_5g_disabled'), glob_opt('band_2g_disabled') ], [ true, '', '1', null ], 'mesh-wide: stored');
check(map(sent(), action), [ [ S, 'radio_cfg', { band: '5g', disabled: true } ], [ C, 'radio_cfg', { band: '5g', disabled: true } ] ],
	'mesh-wide off: only the nodes that are switched directly');
check([ m.get_config.call().config?.band_5g_disabled ?? m.get_config.call().band_5g_disabled, map(topo([ owrt(S, true) ]).nodes[1]?.radios || [], (x) => x.mesh_off) ],
	[ true, [ false, true ] ], 'mesh-wide off: the pages know it');
r = quick({ band_5g_disabled: true });
check([ r.ok, sent() ], [ true, [] ], 'mesh-wide: unchanged, nothing sent');
reply('nodes', { nodes: [ owrt(S, true), owrt(C, true) ] });
r = quick({ band_5g_disabled: false });
check([ glob_opt('band_5g_disabled'), map(sent(), action) ], [ null, [ [ S, 'radio_cfg', { band: '5g', disabled: false } ] ] ],
	'mesh-wide on again: a node that has it off for itself keeps it off');
conf('', "\toption backhaul_policy 'auto'\n");
r = quick({ band_5g_disabled: true });
check([ r.ok, glob_opt('band_5g_disabled') ], [ false, null ], '5G stays on while it carries the backhaul');

/* 9. Off by schedule: the nodes that are switched directly */
reply('nodes', { nodes: [ owrt(S, false), owrt(C, false) ] });
conf(nodesec(C, { band_5g_disabled: '1' }));
global.__sched = { all: true };
const apply = () => { writefile(D + '/ctl.args', ''); m.sched_apply.call({ args: { bands: true } }); return map(sent(), (l) => action(l)[2]); };
check(length(apply()), 4, 'schedule: both bands of both nodes off');
conf(nodesec(C, { band_5g_disabled: '1' }), "\toption backhaul_policy 'auto'\n");
check(map(apply(), (a) => a.band), [ '2g', '2g', '5g' ], 'schedule: 5G stays on for the backhaul, off where set so');
global.__sched = {};

exit(fails ? 1 : 0);
