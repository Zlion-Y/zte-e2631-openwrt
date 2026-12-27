// SPDX-License-Identifier: GPL-2.0-only
'use strict';
'require view';
'require dom';
'require ui';
'require rpc';
'require request';
'require zmesh.api as api';

function normBandKey(r) {
	if (r && r.subband === '5gh')
		return '5gh';
	var raw = String((r && r.band) || '').toLowerCase();
	if (raw === '2.4g' || raw === '2g')
		return '2g';
	if (raw === '5g')
		return '5g';
	if (raw === '6g')
		return '6g';
	return raw;
}

function bandLabel(r) {
	var b = normBandKey(r);
	return (b === '5gh') ? _('5G High') : (b === '2g' ? '2.4G' : b.toUpperCase());
}

function nz(v) {
	return v !== null && v !== undefined && v !== '';
}

/* What the radio does now; a value the node did not report is "-" */
function liveText(r) {
	if (r.disabled)
		return _('Disabled');
	if (r.starting)
		return _('Starting or waiting for the radar check');
	if (r.up === false)
		return _('Not running');
	var pwr = r.txpower_label ? _(r.txpower_label) : (nz(r.txpower) ? (r.txpower + ' dBm') : '-');
	return 'CH ' + (r.channel || '-') + ' · ' + (r.htmode || (r.bw_mhz ? (r.bw_mhz + ' MHz') : '-')) + ' · ' + pwr +
		(nz(r.chan_util_pct) ? (' · ' + _('Load') + ' ' + r.chan_util_pct + '%') : '');
}

var LEVEL_NAMES = { high: 'High', middle: 'Medium', low: 'Low' };

function levelText(lv) {
	return LEVEL_NAMES[lv] ? _(LEVEL_NAMES[lv]) : (lv + '%');
}

/* The settings stored for the radio, '' when there are none or they are in effect */
function wishText(r) {
	var q = r.requested || {};
	var parts = [];
	var width = String(q.htmode || '').match(/(\d+)$/);
	/* Without a state from the node: show what differs from the live values */
	var all = (r.cfg_state === 'pending' || r.cfg_state === 'rejected');
	if (r.cfg_state === 'applied')
		return '';
	if (q.channel && (all || (q.channel !== 'auto' && String(r.channel) !== q.channel)))
		parts.push(q.channel === 'auto' ? _('Auto Optimal (Auto)') : ('CH ' + q.channel));
	if (q.htmode && (all || !width || Number(width[1]) !== Number(r.bw_mhz)))
		parts.push(q.htmode);
	if (q.txpower && (all || Number(r.txpower) !== q.txpower))
		parts.push(q.txpower + ' dBm');
	else if (!q.txpower && q.power_level && (all || String(r.power_level || '') !== q.power_level))
		parts.push(_('Power') + ' ' + levelText(q.power_level));
	if (q.disabled && (all || !r.disabled))
		parts.push(_('Disabled'));
	var txt = parts.join(' · ');
	if (r.cfg_state === 'rejected') {
		var why = {
			channel: _('the channel is not possible on this radio'),
			mode: _('the width is not possible on this radio'),
			backhaul: _('the radio carries the wireless backhaul'),
			write: _('the node could not save it'),
			noradio: _('the node has no such radio')
		}[r.cfg_error] || _('the node refused it');
		return _('Set to: %s — not applied: %s').format(txt || '-', why);
	}
	if (!txt)
		return '';
	if (r.cfg_state === 'pending' && r.cfg_error === 'caps')
		return _('Set to: %s — not applied yet: %s').format(txt, _('the radio has not reported its channels'));
	return (r.cfg_state === 'pending' ? _('Set to: %s — not applied yet') : _('Set to: %s — not confirmed by the node')).format(txt);
}

/* Why the radios of a node cannot be set from here, '' when they can */
function radioBlockReason(node, isLocal) {
	if ((node.capabilities || {}).radio_cfg)
		return '';
	if (isLocal)
		return _('The Wi-Fi of this unit is not managed here: it is an agent, or a wired-only controller.');
	if (node.proto === 'zte-1905')
		return _('To set the radios of this slave, first switch on “allow_mf_set” (allow changes of the slave settings) on the Stock FTTR Slaves page. If it is on already, the slave firmware has no such interface.');
	if (node.proto === 'zmesh-ext')
		return _('The firmware of this node is too old to take radio settings from here. Upgrade the node first.');
	return _('This device does not take radio settings from the controller.');
}

/* Is there a block of this width with this primary channel? As chan_width_ok() in luci.zmesh */
function channelFits(band, ch, htmode) {
	var n = Number(ch), m = String(htmode || '').match(/(\d+)$/), w = m ? Number(m[1]) : 0;
	if (!n || w <= 20)
		return true;
	if (band === '2g')
		return n !== 14 && w <= 40;
	if (band === '6g')
		return (w === 40) ? n <= 229 : n <= 221;
	if (w <= 80)
		return n < 165;
	return w === 160 && (n <= 64 || (n >= 100 && n <= 128));
}

/* Power level and/or dBm of one radio, as the protocol takes it */
function powerControls(node, r, curOv, k) {
	var isTp = (node.proto === 'tplink-easymesh');
	var isStock = (node.proto === 'zte-1905');
	var cur = curOv[k + '_power_level'] || '';
	var opts = isStock ? [ '100', '80', '60', '40', '20' ] : [ 'high', 'middle', 'low' ];
	/* Stored by an older version */
	if (isStock && LEVEL_NAMES[cur])
		opts.push(cur);
	var names = {
		high: _('High (Max Coverage)'),
		middle: _('Medium (Balanced)'),
		low: _('Low (Reduce Overlap for Roaming)')
	};
	var lv = E('select', { 'class': 'zmesh-select' }, [
		E('option', { 'value': '', 'selected': !cur ? 'selected' : null },
			(isTp || isStock) ? _('Default (Device High TX Power)') : _('Not set here (keep the setting of the node)'))
	].concat(opts.map(function(o) {
		return E('option', { 'value': o, 'selected': cur === o ? 'selected' : null }, [ names[o] || (o + '%') ]);
	})));
	/* The uci of an OpenWrt node only knows dBm */
	var rows = (node.proto === 'owrt-ubus') ? [] :
		[ E('div', { 'class': 'zmesh-row' }, [ E('label', {}, _('TX Power Level')), lv ]) ];
	var dbm = null;
	if (!isTp && !isStock) {
		dbm = E('input', {
			'class': 'zmesh-input',
			'type': 'number',
			'min': '1',
			'max': '30',
			'value': curOv[k + '_txpower'] ? String(curOv[k + '_txpower']) : '',
			'placeholder': _('Optional; takes precedence if specified (1~30 dBm)')
		});
		lv.addEventListener('change', function() {
			if (lv.value)
				dbm.value = '';
		});
		dbm.addEventListener('input', function() {
			if (dbm.value)
				lv.value = '';
		});
		rows.push(E('div', { 'class': 'zmesh-row' }, [ E('label', {}, _('Custom TX Power (dBm)')), dbm ]));
	}
	return {
		rows: rows,
		fill: function(payload) {
			payload[k + '_power_level'] = lv.value;
			if (dbm)
				payload[k + '_txpower'] = dbm.value.trim();
		}
	};
}

function radioHead(r) {
	var wish = wishText(r);
	return [
		E('div', { 'style': 'display:flex;justify-content:space-between;align-items:center;gap:8px;' }, [
			E('strong', {}, [ bandLabel(r) + (' ' + _('Band')) ]),
			E('span', { 'class': 'zmesh-sub' }, [ (_('Current:') + ' ') + liveText(r) ])
		]),
		wish ? E('div', { 'class': 'zmesh-sub' }, [ wish ]) : ''
	];
}

/* Tell what really happened to saved radio settings */
function notifySaved(res) {
	if (res && res.warning) {
		ui.addTimeLimitedNotification(null, E('p', {}, [ _('Partly applied:') + ' ' + String(res.warning) ]), 10000, 'warning');
		return;
	}
	var msg = (res && res.local) ? _('Saved and applied to this unit') :
		((res && res.queued) ? ((res.online === false) ?
			_('Saved. The node is offline and takes it over when it is back') :
			_('Saved. The node takes it over with the next Wi-Fi profile')) :
			((res && res.remote_dispatched) ? _('Sent to the node') : _('Saved')));
	ui.addTimeLimitedNotification(null, E('p', {}, msg), 5000, 'notice');
}

return view.extend({
	load: function() {
		api.ensureCss();
		return api.ensureI18n().then(function() {
			return Promise.all([ api.getDashboard(), api.getConfig() ]);
		});
	},

	reloadView: function(container) {
		var self = this;
		return Promise.all([ api.getDashboard(), api.getConfig() ]).then(function(res) {
			dom.content(container, self.renderBody(res, container));
		});
	},

	openSignalPowerModal: function(node, ov, container) {
		var self = this;
		var curOv = ov || {};
		var radios = (Array.isArray(node.radios) ? node.radios : []).filter(normBandKey);
		if (!radios.length)
			return;

		var controls = [];
		var radioBlocks = radios.map(function(r) {
			var pc = powerControls(node, r, curOv, 'band_' + normBandKey(r));
			controls.push(pc);
			return E('div', { 'class': 'zmesh-node-card', 'style': 'margin-top:8px;' }, radioHead(r).concat(pc.rows));
		});

		var errEl = E('div', { 'class': 'alert-message danger', 'style': 'display:none;margin-bottom:10px;' });
		var cancelBtn = E('button', { 'type': 'button', 'class': 'btn cbi-button-neutral zmesh-btn', 'click': ui.hideModal }, _('Cancel'));
		var saveBtn = E('button', {
			'type': 'button',
			'class': 'btn zmesh-btn zmesh-btn-primary',
			'click': function() {
				errEl.style.display = 'none';
				var payload = {
					node_id: node.node_id,
					power_only: true
				};
				controls.forEach(function(pc) { pc.fill(payload); });
				cancelBtn.setAttribute('disabled', 'disabled');
				saveBtn.setAttribute('disabled', 'disabled');
				saveBtn.classList.add('spinning');
				api.saveNodeOverride(payload).then(function(res) {
					cancelBtn.removeAttribute('disabled');
					saveBtn.removeAttribute('disabled');
					saveBtn.classList.remove('spinning');
					if (res && res.ok === false) {
						errEl.textContent = res.error || _('Failed to save TX power level');
						errEl.style.display = '';
						return;
					}
					ui.hideModal();
					notifySaved(res);
					self.reloadView(container);
					window.setTimeout(function() {
						if (container && container.isConnected)
							self.reloadView(container);
					}, 2500);
				}).catch(function(err) {
					cancelBtn.removeAttribute('disabled');
					saveBtn.removeAttribute('disabled');
					saveBtn.classList.remove('spinning');
					errEl.textContent = (err && err.message) ? err.message : _('Failed to save TX power level');
					errEl.style.display = '';
				});
			}
		}, _('Apply Adjustment'));

		ui.showModal([ (_('Signal Tuning —') + ' ') + (node.alias || node.hostname || node.node_id) ], [
			E('div', { 'class': 'zmesh-modal' }, [
				errEl,
				E('div', { 'class': 'zmesh-sub', 'style': 'margin-bottom:6px;' },
					_('Adjust TX power per band for this node. Lowering power in overlapping areas can improve roaming handoff across cross-vendor nodes.')),
				E('div', {}, radioBlocks),
				E('div', { 'class': 'button-row' }, [
					cancelBtn,
					saveBtn
				])
			])
		], 'cbi-modal', 'zmesh-modal-sm');
	},

	openNodeEditor: function(node, ov, container, isLocal) {
		var self = this;
		var curOv = ov || {};
		var is1905 = (node.proto === 'zte-1905' || node.proto === 'tplink-easymesh' || node.proto === 'easymesh');
		var isExtAp = (node.proto === 'ext-ap');
		var radios = (Array.isArray(node.radios) ? node.radios : []).filter(normBandKey);
		var blocked = (isExtAp || !radios.length) ? '' : radioBlockReason(node, isLocal);
		var aliasOnly = !!(isExtAp || !radios.length || blocked);

		var aliasIn = E('input', {
			'class': 'zmesh-input',
			'maxlength': '32',
			'value': curOv.alias || node.custom_alias || '',
			'placeholder': (_('Default:') + ' ') + (node.alias || node.hostname || node.node_id) + _('(leave empty to restore default)')
		});
		var ssidOvIn = E('input', { 'class': 'zmesh-input', 'value': curOv.ssid_override || '', 'placeholder': _('Leave empty to follow mesh-wide main SSID') });
		var controls = [];

		var radioBlocks = radios.map(function(r) {
			var b = normBandKey(r);
			var k = 'band_' + b;
			var card = radioHead(r);
			if (blocked)
				return E('div', { 'class': 'zmesh-node-card', 'style': 'margin-top:8px;' }, card);

			/* This unit and ZMesh agents get the settings as a wish; others are switched directly */
			var declarative = !!(isLocal || node.proto === 'zmesh-ext');
			var storedOff = (curOv[k + '_disabled'] === '1');
			var disChk = (is1905 || r.mesh_off) ? null : E('input', { 'type': 'checkbox',
				'checked': (storedOff || (!declarative && r.disabled)) ? 'checked' : null });

			/* Taking a setting off a device that is switched directly means its default */
			var noneText = function(cur) {
				return (!declarative && cur) ? _('Default (automatic)') : _('Not set here (keep the setting of the node)');
			};
			var curCh = String(curOv[k + '_channel'] || '');
			var chans = (r.supported_channels || [ 'auto' ]).map(String);
			if (curCh && chans.indexOf(curCh) < 0)
				chans.push(curCh);
			var chSel = E('select', { 'class': 'zmesh-select' }, [
				E('option', { 'value': '', 'selected': !curCh ? 'selected' : null }, noneText(curCh))
			].concat(chans.map(function(cs) {
				return E('option', { 'value': cs, 'selected': curCh === cs ? 'selected' : null },
					[ cs === 'auto' ? _('Auto Optimal (Auto)') : ((_('Channel') + ' ') + cs) ]);
			})));

			var curHt = String(curOv[k + '_htmode'] || '');
			var modes = (r.supported_htmodes || []).filter(function(ht) { return ht && !(declarative && ht === 'auto'); });
			if (curHt && curHt !== 'auto' && modes.indexOf(curHt) < 0)
				modes.push(curHt);
			var htSel = E('select', { 'class': 'zmesh-select' });
			var fillModes = function(sel) {
				dom.content(htSel, [
					E('option', { 'value': '', 'selected': !sel ? 'selected' : null }, noneText(curHt))
				].concat(modes.filter(function(ht) {
					return channelFits(b, chSel.value, ht);
				}).map(function(ht) {
					return E('option', { 'value': ht, 'selected': sel === ht ? 'selected' : null },
						[ ht === 'auto' ? _('Auto Bandwidth (Auto)') : ht ]);
				})));
			};
			fillModes(curHt);
			chSel.addEventListener('change', function() {
				fillModes(channelFits(b, chSel.value, htSel.value) ? htSel.value : '');
			});

			var pc = powerControls(node, r, curOv, k);
			var biIn = isLocal ? E('input', { 'class': 'zmesh-input', 'type': 'number', 'min': '40', 'max': '1000', 'value': curOv[k + '_beacon_int'] ? String(curOv[k + '_beacon_int']) : '', 'placeholder': _('Leave empty to follow global (default 100 ms)') }) : null;

			controls.push({
				fill: function(payload) {
					if (disChk)
						payload[k + '_disabled'] = disChk.checked;
					payload[k + '_channel'] = chSel.value;
					payload[k + '_htmode'] = htSel.value;
					pc.fill(payload);
					if (biIn)
						payload[k + '_beacon_int'] = biIn.value.trim();
				}
			});
			return E('div', { 'class': 'zmesh-node-card', 'style': 'margin-top:8px;' }, card.concat([
				disChk ? E('div', { 'class': 'zmesh-row' }, [ E('label', {}, _('Disable Radio Band')), disChk ]) : '',
				(r.mesh_off && !is1905) ? E('div', { 'class': 'zmesh-sub' },
					_('This band is switched off for all nodes in Quick Setup.')) : '',
				(declarative && r.disabled && !storedOff && !r.mesh_off) ? E('div', { 'class': 'zmesh-sub' },
					_('This radio is switched off on the node itself; switch it on there.')) : '',
				E('div', { 'class': 'zmesh-row' }, [ E('label', {}, _('Channel')), chSel ]),
				E('div', { 'class': 'zmesh-row' }, [ E('label', {}, _('Channel Width')), htSel ])
			], pc.rows, [
				biIn ? E('div', { 'class': 'zmesh-row' }, [ E('label', {}, _('Beacon Interval (40~1000 ms)')), biIn ]) : ''
			]));
		});

		var errEl = E('div', { 'class': 'alert-message danger', 'style': 'display:none;margin-bottom:10px;' });
		var saveModalBtn = E('button', {
			'type': 'button',
			'class': 'btn zmesh-btn zmesh-btn-primary',
			'click': function() {
				errEl.style.display = 'none';
				var payload = {
					node_id: node.node_id,
					alias: aliasIn.value,
					alias_only: aliasOnly
				};
				if (!aliasOnly) {
					if (isLocal)
						payload.ssid_override = ssidOvIn.value;
					controls.forEach(function(c) { c.fill(payload); });
				}
				saveModalBtn.setAttribute('disabled', 'disabled');
				api.saveNodeOverride(payload).then(function(res) {
					saveModalBtn.removeAttribute('disabled');
					if (res && res.ok === false) {
						errEl.textContent = res.error || _('Failed to save node settings');
						errEl.style.display = '';
						return;
					}
					ui.hideModal();
					if (aliasOnly)
						ui.addTimeLimitedNotification(null, E('p', {}, _('Node room alias saved')), 3000, 'notice');
					else
						notifySaved(res);
					self.reloadView(container);
				}).catch(function(err) {
					saveModalBtn.removeAttribute('disabled');
					errEl.textContent = (err && err.message) ? err.message : _('Failed to save node settings');
					errEl.style.display = '';
				});
			}
		}, aliasOnly ? _('Save Alias') : _('Save & Dispatch'));

		var modalTitle = isExtAp ? (_('Edit Node Alias —') + ' ') : (_('Node Settings —') + ' ');

		ui.showModal([ modalTitle + (node.alias || node.hostname || node.node_id) ], [
			E('div', { 'class': 'zmesh-modal' }, [
				errEl,
				E('div', { 'class': 'zmesh-form' }, [
					E('div', { 'class': 'zmesh-row' }, [
						E('label', {}, _('Node Name / Location Alias')),
						aliasIn
					]),
					(isLocal && !aliasOnly) ? E('div', { 'class': 'zmesh-row' }, [
						E('label', {}, _('Per-Node SSID (leave empty for main SSID)')),
						ssidOvIn
					]) : ''
				]),
				isExtAp ? E('div', { 'class': 'zmesh-sub', 'style': 'margin-top:8px;' },
					_('Note: This node is connected as a third-party wired AP. Configure the same Wi-Fi SSID and passphrase in its stock Web UI to enable roaming.')) : '',
				blocked ? E('div', { 'class': 'zmesh-banner zmesh-banner-warn', 'style': 'margin-top:8px;' }, [ E('span', {}, blocked) ]) : '',
				E('div', {}, radioBlocks),
				E('div', { 'class': 'button-row' }, [
					E('button', { 'type': 'button', 'class': 'btn cbi-button-neutral zmesh-btn', 'click': ui.hideModal }, _('Cancel')),
					saveModalBtn
				])
			])
		], 'cbi-modal', 'zmesh-modal-md');
	},

	openUpgradeModal: function(node, container) {
		var self = this;
		var isTp = (node.proto === 'tplink-easymesh' || node.vendor === 'TP-Link');
		var isLocal = (node.role === 'master' || node.role === 'controller');
		var dispName = node.alias || node.hostname || node.node_id;
		var pollTimer = null;
		var busy = false;

		var stopPoll = function() {
			if (pollTimer) {
				window.clearInterval(pollTimer);
				pollTimer = null;
			}
		};

		var fileIn = E('input', {
			'type': 'file',
			'accept': '.bin,.itb,.img,.trx,.gz',
			'style': 'width:100%;'
		});
		var fileMetaEl = E('div', { 'class': 'zmesh-sub', 'style': 'margin-top:4px;' },
			isTp ? _('Select stock TP-Link upgrade firmware (.bin) for this model') : _('Select ZMesh / OpenWrt sysupgrade image (.bin / .itb) for this device'));

		fileIn.addEventListener('change', function() {
			var f = fileIn.files && fileIn.files[0];
			if (!f) {
				fileMetaEl.textContent = _('No firmware file selected');
				return;
			}
			var mb = (f.size / (1024 * 1024)).toFixed(2);
			fileMetaEl.textContent = (_('Selected:') + ' ') + f.name + ' (' + mb + ' MB)';
		});

		var pwdIn = isTp ? E('input', {
			'class': 'zmesh-input',
			'type': 'password',
			'autocomplete': 'off',
			'placeholder': _('Leave empty for auto auth (enter if the node has a custom admin password)')
		}) : null;

		var keepChk = !isTp ? E('input', { 'type': 'checkbox', 'checked': 'checked' }) : null;

		var progWrap = E('div', { 'style': 'display:none;margin-top:10px;' });
		var progText = E('div', { 'class': 'zmesh-sub', 'style': 'margin-bottom:5px;' }, _('Preparing...'));
		var progFill = E('div', {
			'style': 'height:8px;width:0%;border-radius:999px;background:var(--primary-color-high,#2563eb);transition:width .25s ease;'
		});
		var progBar = E('div', {
			'style': 'height:8px;width:100%;border-radius:999px;background:rgba(148,163,184,0.28);overflow:hidden;'
		}, [ progFill ]);
		progWrap.appendChild(progText);
		progWrap.appendChild(progBar);

		var errEl = E('div', { 'class': 'alert-message danger', 'style': 'display:none;margin-top:10px;' });
		var okEl = E('div', { 'class': 'alert-message notice', 'style': 'display:none;margin-top:10px;' });

		var closeBtn = E('button', {
			'type': 'button',
			'class': 'btn zmesh-btn',
			'click': function() {
				stopPoll();
				ui.hideModal();
			}
		}, _('Close'));

		var startBtn = E('button', {
			'type': 'button',
			'class': 'btn zmesh-btn zmesh-btn-primary'
		}, _('Upload & Upgrade'));

		var setBusy = function(flag) {
			busy = flag;
			fileIn.disabled = flag;
			if (pwdIn) pwdIn.disabled = flag;
			if (keepChk) keepChk.disabled = flag;
			startBtn.disabled = flag;
			startBtn.classList.toggle('spinning', flag);
		};

		var showErr = function(msg) {
			okEl.style.display = 'none';
			errEl.textContent = msg || _('Firmware upgrade failed');
			errEl.style.display = '';
		};

		var beginPollStatus = function() {
			stopPoll();
			pollTimer = window.setInterval(function() {
				api.upgradeStatus().then(function(st) {
					if (!st)
						return;
					if (st.node_id && String(st.node_id).toLowerCase() !== String(node.node_id).toLowerCase())
						return;
					var p = Math.max(0, Math.min(100, Number(st.progress || 0)));
					var uiPct = 50 + Math.round(p * 0.5);
					progFill.style.width = uiPct + '%';
					if (st.message)
						progText.textContent = st.message + ' (' + uiPct + '%)';
					if (!st.active) {
						stopPoll();
						setBusy(false);
						if (st.ok) {
							progFill.style.width = '100%';
							okEl.textContent = st.message || _('Firmware flashed. Node is rebooting; do not power off.');
							okEl.style.display = '';
							errEl.style.display = 'none';
							self.reloadView(container);
						} else {
							showErr(st.error || _('Node firmware upgrade failed'));
						}
					}
				}).catch(function() {});
			}, 1200);
		};

		startBtn.addEventListener('click', function() {
			if (busy)
				return;
			errEl.style.display = 'none';
			okEl.style.display = 'none';
			var file = fileIn.files && fileIn.files[0];
			if (!file) {
				showErr(_('Please select a firmware file to upload first'));
				return;
			}
			if (file.size < 65536 || file.size > 100663296) {
				showErr(_('Invalid firmware file size (expected 64 KB ~ 96 MB)'));
				return;
			}

			setBusy(true);
			progWrap.style.display = '';
			progFill.style.width = '2%';
			progText.textContent = _('Uploading firmware to controller... (0%)');

			var fd = new FormData();
			fd.append('sessionid', rpc.getSessionID());
			fd.append('filename', '/tmp/zmesh_fw_upload.bin');
			fd.append('filedata', file);

			request.post(L.env.cgi_base + '/cgi-upload', fd, {
				timeout: 0,
				progress: function(pev) {
					if (pev && pev.total > 0) {
						var upPct = Math.min(50, Math.round((pev.loaded / pev.total) * 50));
						progFill.style.width = upPct + '%';
						progText.textContent = _('Uploading firmware to controller... (') + upPct + '%)';
					}
				}
			}).then(function(res) {
				var reply = null;
				try { reply = res.json(); } catch (e) { reply = null; }
				if (!res || !res.ok || (reply && reply.failure)) {
					throw new Error((reply && reply.message) ? ((_('Upload failed:') + ' ') + reply.message) : _('Firmware upload request failed'));
				}
				progFill.style.width = '52%';
				progText.textContent = _('Upload complete; triggering node firmware verification and upgrade...');
				return api.nodeUpgrade({
					node_id: node.node_id,
					keep_cfg: keepChk ? !!keepChk.checked : true,
					password: pwdIn ? pwdIn.value : ''
				});
			}).then(function(r) {
				if (!r || r.ok === false) {
					setBusy(false);
					showErr((r && r.error) || _('Node rejected the firmware upgrade'));
					return;
				}
				if (r.active) {
					beginPollStatus();
				} else {
					setBusy(false);
					progFill.style.width = '100%';
					progText.textContent = r.message || _('Upgrade command dispatched (100%)');
					okEl.textContent = r.message || _('Firmware verified; node is flashing and rebooting. Do not power off.');
					okEl.style.display = '';
					self.reloadView(container);
				}
			}).catch(function(e) {
				stopPoll();
				setBusy(false);
				showErr((e && e.message) ? e.message : _('Firmware upload or upgrade communication failed'));
			});
		});

		ui.showModal([ (_('Node Firmware Upgrade —') + ' ') + dispName ], [
			E('div', { 'class': 'zmesh-modal' }, [
				E('div', { 'class': 'zmesh-node-card', 'style': 'margin-bottom:10px;' }, [
					E('div', { 'class': 'zmesh-sub' }, [ (_('Target Node:') + ' ') + dispName + ' (' + (node.oem_name || node.model || '-') + ')' ]),
					E('div', { 'class': 'zmesh-sub' }, [ _('Current Firmware:') + ' ' + (node.fw_ver || '-') + '  ·  ' + _('IP:') + ' ' + (node.ip || '-') ]),
					E('div', { 'class': 'zmesh-sub' }, [ (_('Upgrade Method:') + ' ') + (isTp ? _('TP-Link EasyMesh Local HTTP Flash Channel') : (isLocal ? _('Local ZMesh Sysupgrade') : _('Remote ZMesh Agent Sysupgrade'))) ])
				]),
				E('div', { 'class': 'zmesh-form' }, [
					E('div', { 'class': 'zmesh-row' }, [
						E('label', {}, _('Choose Firmware File')),
						fileIn
					]),
					fileMetaEl,
					isTp ? E('div', { 'class': 'zmesh-row' }, [
						E('label', {}, _('Node Admin Password')),
						pwdIn
					]) : E('div', { 'class': 'zmesh-row' }, [
						E('label', {}, _('Keep Current Settings')),
						keepChk
					])
				]),
				progWrap,
				errEl,
				okEl,
				E('div', { 'class': 'zmesh-sub', 'style': 'margin-top:8px;' }, _('Warning: Do not power off the node or controller during flashing. Rebooting takes about 1~3 minutes.')),
				E('div', { 'class': 'button-row' }, [
					closeBtn,
					startBtn
				])
			])
		], 'cbi-modal', 'zmesh-modal-sm');
	},

	sendNodeCmd: function(node, cmd, label, container) {
		var self = this;
		return api.meshAction({
			cmd: cmd,
			node_id: node ? node.node_id : ''
		}).then(function(r) {
			if (r && r.ok === false) {
				ui.addTimeLimitedNotification(null, E('p', {}, [ String(r.error || _('%s failed').format(label)) ]), 4000, 'danger');
				return r;
			}
			if (r && r.warning)
				ui.addTimeLimitedNotification(null, E('p', {}, [ String(r.warning) ]), 8000, 'warning');
			else
				ui.addTimeLimitedNotification(null, E('p', {}, [ (_('Executed:') + ' ') + label ]), 2500, 'notice');
			self.reloadView(container);
			return r;
		});
	},

	renderBody: function(res, container) {
		var self = this;
		var dash = res[0] || {};
		var cfg = res[1] || {};
		var overrides = cfg.overrides || {};
		var nodes = dash.nodes || [];

		var cards = nodes.map(function(n) {
			var isLocal = n.node_id === dash.local_node_id;
			var nidKey = String(n.node_id || '').toLowerCase();
			var dispName = (overrides[nidKey] && overrides[nidKey].alias) || n.alias || n.hostname || n.node_id;
			var isOem = api.isOemStockProto(n.proto);
			var isTpEasyMesh = (n.proto === 'tplink-easymesh' || n.proto === 'easymesh');
			var isExtAp = (n.proto === 'ext-ap');
			var nodeAdminUrl = !isLocal ? api.formatHostUrl(n.ip, isOem ? '/' : '/cgi-bin/luci/') : '';

			var isOnline = isLocal || (n.online !== false && !n.blocked);
			var isFttr = !!(n.fttr_merged || n.is_fttr_onu || n.backhaul_type === 'fttr');
			var bhTone = !isOnline ? 'muted' : (isFttr ? 'accent' : (n.backhaul_type === 'wired' ? 'ok' : 'purple'));
			var badges = [
				isLocal ? api.pill('accent', api.roleLabel(n.role)) : api.pill(bhTone, api.backhaulLabel(n.backhaul_type)),
				api.pill('muted', api.protoTag(n))
			];
			if (isFttr && n.onu_rx_dbm !== undefined && n.onu_rx_dbm !== null) {
				var optTone = (n.optical_health === 'weak') ? 'warn' : (isOnline ? 'ok' : 'muted');
				badges.push(api.pill(optTone, (n.optical_health === 'weak' ? _('Weak Optical') : _('Optical OK')) + ' (' + Number(n.onu_rx_dbm).toFixed(1) + 'dBm)'));
			}

			var isUbusUnreach = (n.proto === 'owrt-ubus' &&
				(n.tx_status === 'conn_refused' || n.tx_status === 'conn_failed' || n.tx_status === 'rpc_timeout'));
			var isUbusUnauth = (n.proto === 'owrt-ubus' && !n.encrypted_ready && !n.need_re_pair);
			if (n.need_re_pair) {
				badges.push(api.pill('warn', (n.tx_status === 'auth_failed') ? _('ubus Auth Required') : _('Re-pairing Sync Required')));
			} else if (isUbusUnreach) {
				badges.push(E('span', {
					'class': 'zmesh-pill warn',
					'title': _('Cannot reach node /ubus (HTTP 80): plug uplink into sub-router LAN port or allow HTTP/ubus on WAN')
				}, _('ubus Unreachable')));
			} else if (isUbusUnauth) {
				badges.push(api.pill('warn', _('ubus Auth Required')));
			} else {
				var txWarn = {
					rolled_back: _('Config Rolled Back'),
					radio_failed: _('Radio Settings Refused'),
					apply_failed: _('Settings Not Applied')
				}[n.tx_status];
				var txTone = n.blocked ? 'err' : (!isOnline ? 'muted' : (txWarn ? 'warn' : 'ok'));
				var txText = n.blocked ? _('Isolated') : (!isOnline ? _('Offline') : (txWarn || ((n.tx_status === 'applying' || n.tx_status === 'radio_pending') ? _('Syncing...') : _('Synced'))));
				badges.push(api.pill(txTone, txText));
			}

			var detailLine = '';
			if (n.role === 'master') {
				detailLine = _('Wired Controller Mode (local Wi-Fi excluded from Mesh)');
			} else if (isExtAp && (!n.radios || !n.radios.length)) {
				detailLine = _('Third-party Wired AP') +
					(n.backhaul_port ? (' (' + (n.link_port_shared ? _('via') : _('Uplink')) + ' ' + n.backhaul_port + (n.link_port_shared ? (' ' + _('Shared Port')) : '') + ')') : '');
			} else {
				detailLine = (n.radios || []).map(function(r) {
					var bKey = normBandKey(r);
					return ((bKey === '5gh') ? '5G-H' : (bKey === '2g' ? '2.4G' : (bKey.toUpperCase() || '?'))) + ': ' + liveText(r);
				}).join('  |  ') || _('Waiting for wireless radio capability report...');
			}
			var wishLines = (n.radios || []).map(function(r) {
				var w = wishText(r);
				return w ? E('div', { 'class': 'zmesh-sub' }, [ bandLabel(r) + ': ' + w ]) : null;
			}).filter(Boolean);

			var caps = n.capabilities || {};
			var canLed = (caps.led !== undefined) ? !!caps.led : (!isExtAp && !isTpEasyMesh);
			var canLocate = (caps.locate !== undefined) ? !!caps.locate : (!isOem);
			var canReboot = (caps.reboot !== undefined) ? !!caps.reboot : (!isExtAp && n.proto !== 'easymesh');
			var ledStatus = (n.light_state === 1 || n.light_state === 0 || n.led_state === 'on' || n.led_state === 'off') ?
				((' ' + _('· LED:') + ' ') + ((n.light_state === 1 || n.led_state === 'on') ? _('Always On') : _('Turned Off'))) : '';
			var fwStatus = n.fw_ver ? ((' ' + _('· Firmware:') + ' ') + n.fw_ver) : '';
			var portStrip = api.renderPortStrip(n.ports);
			var fttrMetaLine = '';
			if (isFttr && n.fttr_sn) {
				var parts = [_('FTTR Optical'), 'SN: ' + n.fttr_sn];
				if (n.onu_rx_dbm !== undefined && n.onu_rx_dbm !== null) {
					var txS = (n.onu_tx_dbm !== undefined && n.onu_tx_dbm !== null) ?
						(' / TX ' + Number(n.onu_tx_dbm).toFixed(1) + ' dBm') : '';
					parts.push('RX ' + Number(n.onu_rx_dbm).toFixed(1) + ' dBm' + txS);
				}
				if (n.distance_m !== undefined && n.distance_m !== null)
					parts.push(Number(n.distance_m).toFixed(1) + ' m');
				fttrMetaLine = parts.join(' · ');
			} else if (n.fttr_unmatched) {
				fttrMetaLine = _('FTTR Optical') + ' · ' + _('not linked to an ONU: the node did not report its serial number');
			}

			var actions = [];
			if (isExtAp) {
				actions.push(E('button', { 'type': 'button', 'class': 'zmesh-btn zmesh-btn-sm zmesh-btn-primary', 'click': function() { self.openNodeEditor(n, overrides[nidKey], container, isLocal); } }, _('Edit Alias')));
				if (nodeAdminUrl)
					actions.push(E('a', { 'class': 'zmesh-btn zmesh-btn-sm', 'href': nodeAdminUrl, 'target': '_blank', 'rel': 'noopener' }, _('Open Web UI')));
				if (!isLocal) {
					if (isFttr) {
						actions.push(E('a', {
							'class': 'zmesh-btn zmesh-btn-sm',
							'href': L.url('admin/network/zte-fttr')
						}, _('Optical Details')));
					}
					actions.push(E('button', {
						'type': 'button',
						'class': 'zmesh-btn zmesh-btn-sm zmesh-btn-danger',
						'click': function() {
							api.confirmModal(_('Remove Node'), _('Confirm removing third-party AP node [') + dispName + _(']? You can re-add it later from the Network Topology page.'), _('Delete Node'), function() {
								return self.sendNodeCmd(n, 'remove_node', (_('Delete Node') + ' ') + dispName, container);
							});
						}
					}, _('Delete Node')));
				}
			} else {
				if (n.tx_status === 'auth_failed' ||
				    (n.proto === 'owrt-ubus' && (n.need_re_pair || !n.encrypted_ready))) {
					actions.push(E('button', {
						'type': 'button',
						'class': 'zmesh-btn zmesh-btn-sm zmesh-btn-primary',
						'click': function() {
							api.openAgentlessAdoptModal({
								title: (_('Authenticate ubus —') + ' ') + dispName,
								proto: 'owrt_ubus',
								mac: n.al_mac || n.node_id,
								ip: n.ip || '',
								vendor: n.vendor || '',
								model: n.model || ''
							}, function() {
								self.reloadView(container);
							});
						}
					}, _('Authenticate ubus')));
				}
				actions.push(E('button', {
					'type': 'button',
					'class': 'zmesh-btn zmesh-btn-sm zmesh-btn-primary',
					'click': function() { self.openNodeEditor(n, overrides[nidKey], container, isLocal); }
				}, _('Node Settings')));
				if (caps.radio_cfg && Array.isArray(n.radios) && n.radios.length > 0) {
					actions.push(E('button', {
						'type': 'button',
						'class': 'zmesh-btn zmesh-btn-sm',
						'click': function() { self.openSignalPowerModal(n, overrides[nidKey], container); }
					}, _('Signal Tuning')));
				}
				if (canLed) {
					actions.push(E('button', { 'type': 'button', 'class': 'zmesh-btn zmesh-btn-sm', 'click': function() { self.sendNodeCmd(n, 'led_on', _('Turn On Panel LED (') + dispName + ')', container); } }, _('LED On')));
					actions.push(E('button', { 'type': 'button', 'class': 'zmesh-btn zmesh-btn-sm', 'click': function() { self.sendNodeCmd(n, 'led_off', _('Turn Off Panel LED (') + dispName + ')', container); } }, _('LED Off')));
				}
				if (canLocate)
					actions.push(E('button', { 'type': 'button', 'class': 'zmesh-btn zmesh-btn-sm', 'click': function() { self.sendNodeCmd(n, 'locate', _('Blink LED to Locate (') + dispName + ')', container); } }, _('Locate (Blink)')));
				if (isTpEasyMesh && n.vendor === 'TP-Link')
					actions.push(E('span', { 'class': 'zmesh-pill muted', 'title': _('Stock firmware on this model disables its standalone Web admin page once joined; settings are synced by the controller') }, _('Standalone Web UI Unavailable')));
				else if (nodeAdminUrl)
					actions.push(E('a', { 'class': 'zmesh-btn zmesh-btn-sm', 'href': nodeAdminUrl, 'target': '_blank', 'rel': 'noopener' }, _('Open Web UI')));
				if (caps.firmware_upgrade && n.online !== false) {
					actions.push(E('button', {
						'type': 'button',
						'class': 'zmesh-btn zmesh-btn-sm',
						'click': function() { self.openUpgradeModal(n, container); }
					}, _('Firmware Upgrade')));
				}
				if (!isLocal && canReboot) {
					actions.push(E('button', {
						'type': 'button',
						'class': 'zmesh-btn zmesh-btn-sm zmesh-btn-danger',
						'click': function() {
							api.confirmModal(_('Reboot Node'), _('Confirm remotely rebooting node [') + dispName + _(']? Clients connected to this node will briefly disconnect during reboot.'), _('Reboot Node'), function() {
								return self.sendNodeCmd(n, 'reboot', (_('Reboot Node') + ' ') + dispName, container);
							});
						}
					}, _('Reboot Node')));
				}
				if (!isLocal) {
					if (isFttr) {
						actions.push(E('a', {
							'class': 'zmesh-btn zmesh-btn-sm',
							'href': L.url('admin/network/zte-fttr')
						}, _('Optical Details')));
					}
					/* An ONU without an agent comes from the optical list */
					if (!n.is_fttr_onu)
						actions.push(E('button', {
							'type': 'button',
							'class': 'zmesh-btn zmesh-btn-sm zmesh-btn-danger',
							'click': function() {
								var isOn = (n.online !== false);
								var tip = isOn ?
									(_('Confirm removing node [') + dispName + _('] and its pairing and radio settings records?')) :
									(_('Confirm removing offline node [') + dispName + _('] configuration records?'));
								api.confirmModal(_('Delete Node'), tip, _('Delete Node'), function() {
									return self.sendNodeCmd(n, 'remove_node', (_('Delete Node') + ' ') + dispName, container);
								});
							}
						}, _('Delete Node')));
				}
			}

			var dotCls = 'zmesh-status-dot ' + (n.blocked ? 'is-err' : (isOnline ? 'is-online' : 'is-offline'));
			return E('div', { 'class': 'zmesh-node-card' + (isOnline ? '' : ' is-offline') }, [
				E('div', { 'style': 'display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap;' }, [
					E('div', { 'style': 'display:flex;align-items:center;gap:7px;min-width:0;' }, [
						E('span', { 'class': dotCls, 'title': n.blocked ? _('Isolated') : (isOnline ? _('Online') : _('Offline')) }),
						E('strong', { 'style': 'font-size:14.5px;' }, [ String(dispName) ])
					]),
					E('div', { 'style': 'display:flex;gap:5px;flex-wrap:wrap;' }, badges)
				]),
				E('div', { 'class': 'zmesh-sub' }, [
					(_('Model:') + ' ') + (n.oem_name || n.model || '-') +
					(' ' + _('· IP:') + ' ') + (n.ip || '-') +
					fwStatus +
					ledStatus ]),
				portStrip,
				fttrMetaLine ? E('div', { 'class': 'zmesh-sub', 'style': 'font-family:var(--zmesh-mono);' }, [ String(fttrMetaLine) ]) : '',
				E('div', { 'style': 'font-size:12.2px;font-family:var(--zmesh-mono);' }, [ String(detailLine) ]),
				E('div', {}, wishLines),
				E('div', { 'style': 'display:flex;gap:6px;flex-wrap:wrap;margin-top:4px;' }, actions)
			]);
		});

		var isEnabled = !!dash.enabled;
		var isAgentRole = (dash.role === 'agent');
		return E('div', { 'class': 'zmesh-root' }, [
			!isEnabled ? E('div', { 'class': 'zmesh-banner zmesh-banner-warn' }, [
				E('span', {}, _('Mesh is currently disabled (background daemon stopped). To manage nodes, go to Quick Setup, check “Enable Mesh”, and save.')),
				E('a', { 'class': 'zmesh-btn zmesh-btn-primary', 'href': L.url('admin/network/zmesh/quick') }, _('Go to Enable Mesh'))
			]) : '',
			E('div', { 'class': 'zmesh-card' }, [
				E('div', { 'class': 'zmesh-head' }, [
					E('div', {}, [
						E('h3', { 'class': 'zmesh-title' }, _('Nodes')),
						E('div', { 'class': 'zmesh-sub' }, _('Manage the controller and joined Mesh agents: view port status, tune per-node TX power, control panel LEDs, and reboot remotely'))
					]),
					(isEnabled && !isAgentRole) ? E('div', { 'style': 'display:flex;gap:6px;flex-wrap:wrap;' }, [
						E('button', {
							'type': 'button',
							'class': 'zmesh-btn zmesh-btn-sm zmesh-btn-primary',
							'click': function() {
								api.openAgentlessAdoptModal({}, function() {
									self.reloadView(container);
								});
							}
						}, _('Adopt Zero-Inject Node')),
						cards.length ? E('button', { 'type': 'button', 'class': 'zmesh-btn zmesh-btn-sm', 'click': function() { self.sendNodeCmd(null, 'all_leds_on', _('All Node LEDs On'), container); } }, _('All LEDs On')) : '',
						cards.length ? E('button', { 'type': 'button', 'class': 'zmesh-btn zmesh-btn-sm', 'click': function() { self.sendNodeCmd(null, 'all_leds_off', _('All Node LEDs Off'), container); } }, _('All LEDs Off')) : ''
					]) : ''
				]),
				!isEnabled ? E('div', { 'class': 'zmesh-sub', 'style': 'padding:8px 0;' }, _('Mesh service is not running; no node info available.')) :
					(cards.length ? E('div', { 'class': 'zmesh-node-grid' }, cards) :
						E('div', { 'class': 'zmesh-sub', 'style': 'padding:8px 0;' }, _('Waiting for node status reports; please refresh shortly.')))
			])
		]);
	},

	render: function(res) {
		var container = E('div');
		dom.content(container, this.renderBody(res, container));
		return container;
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
