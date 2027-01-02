'use strict';
'require fs';
'require ui';
'require view';

'require homeproxy as hp';

const uploadPath = '/tmp/e2631-sing-box.apk';
const installer = '/usr/libexec/e2631-install-sing-box';
const statePath = '/tmp/e2631-sing-box.status';
const releaseUrl = 'https://github.com/Zlion-Y/zte-e2631-openwrt/releases/download/v1.9.4/sing-box-1.14.11-r1.apk';

async function waitForCoreInstall() {
	for (let attempt = 0; attempt < 180; attempt++) {
		await new Promise(resolve => window.setTimeout(resolve, 2000));
		const state = (await fs.read(statePath)).trim();
		if (state.startsWith('done '))
			return state.slice(5);
		if (state.startsWith('failed '))
			throw new Error(state.slice(7));
	}
	throw new Error(_('The router is still writing the core. Refresh this page shortly.'));
}

return view.extend({
	handleSaveApply: null,
	handleSave: null,
	handleReset: null,

	load() {
		return hp.getBuiltinFeatures();
	},

	render(features) {
		const installed = features.version && features.version !== 'unknown';
		const status = E('p', installed
			? _('Installed sing-box version: %s').format(features.version)
			: _('sing-box is not installed.'));
		const upload = E('button', {
			type: 'button',
			class: 'cbi-button cbi-button-action',
			disabled: !L.hasViewPermission() || null,
			click: ui.createHandlerFn(this, async function() {
				try {
					await ui.uploadFile(uploadPath);
				} catch (error) {
					if (error.message !== _('Upload has been cancelled'))
						ui.addNotification(null, E('p', error.message), 'danger');
					return;
				}

				status.textContent = _('Installing sing-box on userdata…');
				try {
					const output = await fs.exec_direct(installer, ['start'], 'text', false, true);
					if (output.trim() !== 'started')
						throw new Error(output.trim());
					const version = await waitForCoreInstall();
					status.textContent = _('Installed sing-box version: %s').format(version);
				} catch (error) {
					status.textContent = _('Core installation failed.');
					const messages = {
						userdata_unavailable: _('The 47 MiB userdata volume is not mounted read-write.'),
						wrong_package: _('Select an APK provided for this E2631 firmware.'),
						busy: _('Another core installation is in progress.'),
						write_failed: _('Cannot write the core. Check the available space on userdata.')
					};
					const message = Object.keys(messages).find(key => error.message.includes(key));
					ui.addNotification(null, E('p', message ? messages[message] : error.message), 'danger');
				}
			})
		}, _('Upload and install'));

		return E('div', { class: 'cbi-map' }, [
			E('h2', _('Install Core')),
			status,
			E('p', _('Upload %s to install the core on the 47 MiB userdata volume.')
				.format('sing-box-e2631-lite-1.14.11-r2.apk')),
			E('p', E('a', { href: releaseUrl, target: '_blank', rel: 'noopener' }, _('Download the optional full core'))),
			upload
		]);
	}
});
