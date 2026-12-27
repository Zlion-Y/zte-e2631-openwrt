'use strict';
'require view';
'require rpc';
'require ui';
'require dom';

const getStatus = rpc.declare({ object: 'e2631-stock', method: 'status', expect: { '': {} } });
const switchStock = rpc.declare({ object: 'e2631-stock', method: 'switch', params: [ 'confirm' ], expect: { '': {} } });

return view.extend({
	load: getStatus,
	handleSaveApply: null,
	handleSave: null,
	handleReset: null,

	render(status) {
		const messages = {
			ram: _('Factory return is available from an installed system.'),
			unavailable: _('An intact factory slot could not be verified.'),
			ready: _('The verified factory slot can be selected for the next boot.')
		};
		const title = _('Return to Factory Firmware');
		const message = E('p', {}, messages[status.status] || messages.unavailable);
		const switchButton = E('button', {
			class: 'btn cbi-button cbi-button-negative',
			disabled: status.ok ? null : 'disabled',
			click: () => ui.showModal(title, [
				E('p', {}, _('Switch to the factory slot and reboot the router?')),
				E('div', { class: 'right' }, [
					E('button', { class: 'btn', click: ui.hideModal }, _('Cancel')),
					' ',
					E('button', {
						class: 'btn cbi-button-negative',
						click: ui.createHandlerFn(this, async () => {
							const result = await switchStock(true);
							ui.hideModal();
							dom.content(message, result.ok
								? _('Factory slot selected. Rebooting…')
								: _('Factory slot switch failed.'));
							if (result.ok)
								switchButton.disabled = true;
						})
					}, _('Switch and reboot'))
				])
			])
		}, title);
		return E('div', {}, [ E('h2', {}, title), message, switchButton ]);
	}
});
