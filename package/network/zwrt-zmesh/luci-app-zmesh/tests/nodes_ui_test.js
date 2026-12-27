// The radio parts of view/zmesh/nodes.js: live values and stored settings, the
// reason when a node cannot be set, what the two dialogs send, what is told.
// Run: node package/fxfall/zmesh/luci-app-zmesh/tests/nodes_ui_test.js
const fs = require('fs');
const path = require('path');
const src = fs.readFileSync(path.join(__dirname, '..', 'htdocs', 'luci-static', 'resources', 'view', 'zmesh', 'nodes.js'), 'utf8');
let fails = 0;
const check = (got, want, w) => {
	const ok = JSON.stringify(got) === JSON.stringify(want);
	console.log((ok ? 'PASS ' : 'FAIL ') + w + (ok ? '' : ': ' + JSON.stringify(got)));
	if (!ok) fails++;
};
String.prototype.format = function(...a) { return this.replace(/%[sd]/g, () => a.shift()); };
const kidsOf = k => (Array.isArray(k) ? k.flat(9) : [ k ]).filter(x => x !== '' && x != null);
const E = (tag, attr, kids) => {
	const n = { tag, attr: attr || {}, kids: kidsOf(kids), style: {}, on: {}, checked: !!(attr && attr.checked),
		classList: { add() {}, remove() {} }, setAttribute() {}, removeAttribute() {},
		addEventListener(e, f) { this.on[e] = f; } };
	if (tag === 'select') n.value = (n.kids.find(o => o.attr.selected) || { attr: { value: '' } }).attr.value;
	else n.value = n.attr.value || '';
	return n;
};
const dom = { content(n, kids) { n.kids = kidsOf(kids); if (n.tag === 'select') n.value = (n.kids.find(o => o.attr.selected) || n.kids[0]).attr.value; } };
const walk = (n, f) => { if (n && n.tag) { f(n); n.kids.forEach(k => walk(k, f)); } };
const text = n => { let t = []; walk(n, x => t.push(...x.kids.filter(k => typeof k === 'string'))); return t.join('|'); };
let modal = null, sent = null, reply = { ok: true }, note = null;
const ui = { showModal(t, k) { modal = E('div', {}, k); }, hideModal() {}, addTimeLimitedNotification(t, n, ms, cls) { note = [ text(n), cls ]; } };
const api = new Proxy({ saveNodeOverride(p) { sent = p; return Promise.resolve(reply); }, isOemStockProto: () => false },
	{ get: (o, k) => o[k] || (() => '') });
const view = new Function('view', 'dom', 'ui', 'rpc', 'request', 'api', 'L', 'E', '_', 'window', src)(
	{ extend: o => o }, dom, ui, {}, {}, api, { url: s => s }, E, s => s, { setTimeout() {} });
view.reloadView = () => {};
const find = (tag, i) => { const r = []; walk(modal, n => { if (n.tag === tag) r.push(n); }); return r[i]; };
const press = async label => { let b; walk(modal, n => { if (n.tag === 'button' && n.kids[0] === label) b = n; }); sent = note = null; await b.attr.click(); await 0; await 0; };

const radio = o => Object.assign({ band: '5g', subband: '5g', live: true, up: true, channel: 36, bw_mhz: 80, htmode: 'HE80', txpower: 23,
	chan_util_pct: 12, cfg_state: '', requested: {}, supported_channels: [ 'auto', '36', '165' ], supported_htmodes: [ 'HE160', 'HE80', 'HE20' ] }, o);
const node = o => Object.assign({ node_id: '02:00:00:00:00:81', role: 'agent', proto: 'zmesh-ext', capabilities: { radio_cfg: true }, radios: [ radio() ] }, o);
const page = (n, local) => text(view.renderBody([ { enabled: true, local_node_id: local ? n.node_id : '', nodes: [ n ] }, {} ], null));

(async () => {
	check(page(node()).includes('5G: CH 36 · HE80 · 23 dBm · Load 12%'), true, 'live values');
	check(page(node({ radios: [ radio({ channel: null, bw_mhz: null, htmode: null, txpower: null, chan_util_pct: null }) ] })).includes('5G: CH - · - · -'), true, 'unknown is "-"');
	check(page(node({ radios: [] })).includes('Waiting for wireless radio capability report'), true, 'no radios: waiting');
	check(page(node({ radios: [ radio({ requested: { channel: '149' }, cfg_state: 'pending' }) ] })).includes('5G: Set to: CH 149 — not applied yet'), true, 'pending setting');
	check(page(node({ radios: [ radio({ requested: { channel: '149' }, cfg_state: 'pending', cfg_error: 'caps' }) ] })).includes('CH 149 — not applied yet: the radio has not reported its channels'), true, 'held back setting');
	check(page(node({ radios: [ radio({ requested: { channel: '149' }, cfg_state: 'rejected', cfg_error: 'channel' }) ] })).includes('not applied: the channel is not possible'), true, 'rejected setting');
	check(page(node({ radios: [ radio({ requested: { channel: '149' }, cfg_state: 'applied' }) ] })).includes('Set to'), false, 'applied setting');
	check(page(node({ capabilities: {} })).includes('Signal Tuning'), false, 'no Signal Tuning without the capability');

	view.openNodeEditor(node({ capabilities: {}, proto: 'zte-1905' }), {}, null, false);
	check([ text(modal).includes('allow_mf_set'), !!find('select', 0) ], [ true, false ], 'stock slave, switch off: the reason, no controls');
	view.openNodeEditor(node({ capabilities: {} }), {}, null, false);
	check(text(modal).includes('too old'), true, 'agent without the capability');

	view.openNodeEditor(node(), { band_5g_channel: '36' }, null, false);
	check(text(modal).includes('Per-Node SSID') || text(modal).includes('Beacon'), false, 'remote node: no SSID, no beacon');
	let ch = find('select', 0), ht = find('select', 1);
	ht.value = 'HE160'; ch.value = '165'; ch.on.change();
	check([ ht.value, ht.kids.map(o => o.attr.value) ], [ '', [ '', 'HE20' ] ], 'channel 165 leaves 20 MHz only');
	reply = { ok: true, queued: true, online: true };
	await press('Save & Dispatch');
	check(sent, { node_id: '02:00:00:00:00:81', alias: '', alias_only: false, band_5g_disabled: false, band_5g_channel: '165', band_5g_htmode: '',
		band_5g_power_level: '', band_5g_txpower: '' }, 'agent: payload');
	check(note, [ 'Saved. The node takes it over with the next Wi-Fi profile', 'notice' ], 'agent: what is told');

	view.openNodeEditor(node({ radios: [ radio({ disabled: true, mesh_off: true }) ] }), {}, null, false);
	check([ text(modal).includes('for all nodes in Quick Setup'), text(modal).includes('on the node itself'), text(modal).includes('Disable Radio Band') ],
		[ true, false, false ], 'band off for the whole mesh: said so, no switch');
	await press('Save & Dispatch');
	check('band_5g_disabled' in sent, false, 'band off for the whole mesh: not stored for the node');

	view.openSignalPowerModal(node({ proto: 'zte-1905' }), { band_5g_power_level: '60' }, null);
	check([ find('select', 0).value, find('input', 0) ], [ '60', undefined ], 'stock slave: percent, no dBm');
	reply = { ok: true, warning: '5G: x' };
	await press('Apply Adjustment');
	check(sent, { node_id: '02:00:00:00:00:81', power_only: true, band_5g_power_level: '60' }, 'stock slave: payload');
	check(note, [ 'Partly applied: 5G: x', 'warning' ], 'a warning is shown');

	view.openNodeEditor(node({ proto: 'controller', role: 'controller' }), {}, null, true);
	check([ text(modal).includes('Per-Node SSID'), text(modal).includes('Beacon Interval') ], [ true, true ], 'this unit: SSID and beacon');
	process.exit(fails ? 1 : 0);
})();
