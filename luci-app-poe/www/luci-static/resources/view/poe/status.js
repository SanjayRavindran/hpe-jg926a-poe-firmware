'use strict';
'require view';
'require rpc';
'require dom';
'require poll';
'require ui';

var callPoeInfo = rpc.declare({
	object: 'poe',
	method: 'info'
});

var callPoeDebug = rpc.declare({
	object: 'poe',
	method: 'debug'
});

var callPoeManage = rpc.declare({
	object: 'poe',
	method: 'manage',
	params: [ 'port', 'enable' ]
});

var callPoeReload = rpc.declare({
	object: 'poe',
	method: 'reload'
});

function sortPortNames(names) {
	return names.sort(function(a, b) {
		var na = parseInt(a.replace(/\D+/g, ''), 10);
		var nb = parseInt(b.replace(/\D+/g, ''), 10);
		if (!isNaN(na) && !isNaN(nb) && na !== nb)
			return na - nb;
		return a.localeCompare(b);
	});
}

function formatPriority(val) {
	if (val === 3 || val === '3')
		return _('Critical (3)');
	if (val === 2 || val === '2')
		return _('High (2)');
	if (val === 1 || val === '1')
		return _('Normal (1)');
	if (val === 0 || val === '0')
		return _('Low (0)');
	return (val != null) ? String(val) : '—';
}

function statusBadge(status) {
	var st = status || _('Unknown');
	var style = 'display:inline-block;padding:.15em .5em;border-radius:3px;font-size:90%;font-weight:600;';

	if (st === 'Delivering power')
		style += 'background:#2e7d32;color:#fff;';
	else if (st === 'Searching')
		style += 'background:#546e7a;color:#fff;';
	else if (st === 'Requesting power')
		style += 'background:#ef6c00;color:#fff;';
	else if (st === 'Disabled')
		style += 'background:#9e9e9e;color:#fff;';
	else if (st === 'Fault' || st === 'Other fault')
		style += 'background:#c62828;color:#fff;';
	else
		style += 'background:#757575;color:#fff;';

	return E('span', { 'style': style }, _(st));
}

function progressbar(value, max) {
	var vn = parseFloat(value) || 0;
	var mn = parseFloat(max) || 0;
	var pc = mn > 0 ? Math.min(100, Math.max(0, Math.round((100 / mn) * vn))) : 0;
	var label = '%.1f W / %.1f W (%d%%)'.format(vn, mn, pc);

	return E('div', {
		'class': 'cbi-progressbar',
		'title': label
	}, E('div', { 'style': 'width:%d%%'.format(pc) }));
}

function formatPowerLimit(infoPort, debugPort) {
	if (infoPort && infoPort.status === 'Disabled')
		return '—';

	var limitType = debugPort && debugPort.power_limit_type != null ? debugPort.power_limit_type : null;
	var powerBudget = debugPort && debugPort.power_budget != null ? parseFloat(debugPort.power_budget) : 0;

	if (limitType === 2 && powerBudget > 0)
		return '%.1f W (fixed)'.format(powerBudget);

	if (limitType === 1) {
		if (infoPort && infoPort.mode === 'PoE+') {
			if (infoPort.status === 'Delivering power' && powerBudget > 0)
				return '%.1f W (auto / 30 W max)'.format(powerBudget);
			return _('Auto (up to 30.0 W)');
		}
		return _('Auto (%.1f W)').format(powerBudget > 0 ? powerBudget : 15.4);
	}

	if (infoPort && infoPort.mode === 'PoE+')
		return _('Auto (up to 30.0 W)');
	if (infoPort && (infoPort.mode === 'pre-PoE+' || infoPort.mode === 'Legacy' || infoPort.mode === 'PoE'))
		return '15.4 W';
	return '—';
}

return view.extend({
	load: function() {
		return Promise.all([
			L.resolveDefault(callPoeInfo(), {}),
			L.resolveDefault(callPoeDebug(), {})
		]);
	},

	refreshData: function(container) {
		var self = this;
		return this.load().then(function(data) {
			dom.content(container, self.renderContent(data, container));
		}).catch(function() {
			/* Keep polling on transient RPC error (e.g. during daemon restart). */
		});
	},

	handleReload: function(container, ev) {
		var self = this;
		var btn = ev.currentTarget;
		btn.disabled = true;

		return callPoeReload().then(function() {
			ui.addNotification(null, E('p', _('PoE configuration reloaded.')), 'info');
			return self.refreshData(container);
		}).catch(function(err) {
			ui.addNotification(null, E('p', _('Failed to reload PoE: %s').format(err.message || err)), 'error');
		}).finally(function() {
			btn.disabled = false;
		});
	},

	handleTogglePort: function(portName, enable, container, ev) {
		var self = this;
		var btn = ev.currentTarget;
		btn.disabled = true;

		return callPoeManage(portName, enable).then(function() {
			ui.addNotification(null, E('p', _('%s PoE on %s.').format(enable ? _('Enabled') : _('Disabled'), portName)), 'info');
			return new Promise(function(resolve) { setTimeout(resolve, 400); });
		}).then(function() {
			return self.refreshData(container);
		}).catch(function(err) {
			ui.addNotification(null, E('p', _('Failed to update %s: %s').format(portName, err.message || err)), 'error');
			btn.disabled = false;
		});
	},

	handleCyclePort: function(portName, container, ev) {
		var self = this;
		var btn = ev.currentTarget;
		btn.disabled = true;

		ui.addNotification(null, E('p', _('Power cycling PoE on %s (2 s off)...').format(portName)), 'info');

		return callPoeManage(portName, false).then(function() {
			return new Promise(function(resolve) { setTimeout(resolve, 2000); });
		}).then(function() {
			return callPoeManage(portName, true);
		}).then(function() {
			ui.addNotification(null, E('p', _('PoE restored on %s.').format(portName)), 'info');
			return new Promise(function(resolve) { setTimeout(resolve, 400); });
		}).then(function() {
			return self.refreshData(container);
		}).catch(function(err) {
			ui.addNotification(null, E('p', _('Power cycle failed on %s: %s').format(portName, err.message || err)), 'error');
			btn.disabled = false;
		});
	},

	renderContent: function(data, container) {
		var info = data && data[0] ? data[0] : {};
		var debug = data && data[1] ? data[1] : {};
		var ports = info.ports && typeof info.ports === 'object' ? info.ports : {};
		var debugPorts = debug && debug.ports && typeof debug.ports === 'object' ? debug.ports : {};
		var portNames = sortPortNames(Object.keys(ports));

		var delivering = 0, searching = 0, disabled = 0, fault = 0;
		for (var i = 0; i < portNames.length; i++) {
			var st = (ports[portNames[i]] || {}).status || '';
			if (st === 'Delivering power')
				delivering++;
			else if (st === 'Searching' || st === 'Requesting power')
				searching++;
			else if (st === 'Disabled')
				disabled++;
			else if (st)
				fault++;
		}

		var budget = parseFloat(info.budget) || 0;
		var consumption = parseFloat(info.consumption) || 0;
		var remaining = Math.max(0, budget - consumption);
		var deviceId = (debug && typeof debug.device_id === 'number')
			? '0x' + debug.device_id.toString(16).toUpperCase()
			: '—';
		var detected = (debug && debug.num_detected_ports != null)
			? String(debug.num_detected_ports)
			: String(portNames.length);
		var reportedBudget = (debug && debug.reported_budget != null)
			? '%.0f W'.format(parseFloat(debug.reported_budget))
			: '—';

		var summaryTable = E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Controller')),
				E('td', { 'class': 'td left' }, info.mcu || '—')
			]),
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Firmware / Device ID / Ports')),
				E('td', { 'class': 'td left' }, '%s · %s · %s'.format(
					info.firmware || '—',
					deviceId,
					_('%s detected').format(detected)
				))
			]),
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Power Budget')),
				E('td', { 'class': 'td left' }, [
					progressbar(consumption, budget),
					E('div', { 'style': 'font-size:90%;margin-top:.25em;opacity:.85' },
						_('%.1f W remaining · MCU reported budget: %s').format(remaining, reportedBudget))
				])
			]),
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Port States')),
				E('td', { 'class': 'td left' }, [
					E('span', { 'style': 'margin-right:1em' }, _('%d Delivering').format(delivering)),
					E('span', { 'style': 'margin-right:1em' }, _('%d Searching').format(searching)),
					E('span', { 'style': 'margin-right:1em' }, _('%d Disabled').format(disabled)),
					E('span', { 'style': fault > 0 ? 'color:#c62828;font-weight:600' : '' }, _('%d Fault').format(fault))
				])
			])
		]);

		var summarySection = E('div', { 'class': 'cbi-section' }, [
			E('div', { 'style': 'display:flex;justify-content:space-between;align-items:center;margin-bottom:.5em' }, [
				E('h3', { 'style': 'margin:0' }, _('Controller Summary')),
				E('button', {
					'class': 'btn cbi-button cbi-button-apply',
					'click': ui.createHandlerFn(this, 'handleReload', container)
				}, _('Reload PoE'))
			]),
			summaryTable
		]);

		var rows = [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Port')),
				E('th', { 'class': 'th' }, _('Status')),
				E('th', { 'class': 'th' }, _('Consumption')),
				E('th', { 'class': 'th' }, _('Power Limit')),
				E('th', { 'class': 'th' }, _('Mode')),
				E('th', { 'class': 'th' }, _('Priority')),
				E('th', { 'class': 'th right' }, _('Actions'))
			])
		];

		for (var j = 0; j < portNames.length; j++) {
			var pName = portNames[j];
			var pInfo = ports[pName] || {};
			var pDbg = debugPorts[pName] || {};
			var isEnabled = pInfo.status !== 'Disabled';

			var consumptionText = '0.0 W';
			if (!isEnabled)
				consumptionText = '—';
			else if (pInfo.consumption != null)
				consumptionText = '%.1f W'.format(parseFloat(pInfo.consumption));

			rows.push(E('tr', { 'class': 'tr cbi-rowstyle-%d'.format((j % 2) + 1) }, [
				E('td', { 'class': 'td', 'data-title': _('Port') }, E('strong', {}, pName)),
				E('td', { 'class': 'td', 'data-title': _('Status') }, statusBadge(pInfo.status)),
				E('td', { 'class': 'td', 'data-title': _('Consumption') }, consumptionText),
				E('td', { 'class': 'td', 'data-title': _('Power Limit') }, formatPowerLimit(pInfo, pDbg)),
				E('td', { 'class': 'td', 'data-title': _('Mode') }, pInfo.mode || '—'),
				E('td', { 'class': 'td', 'data-title': _('Priority') }, formatPriority(pInfo.priority)),
				E('td', { 'class': 'td right nowrap cbi-section-actions', 'data-title': _('Actions') }, [
					E('div', {}, [
						E('button', {
							'class': isEnabled ? 'btn cbi-button cbi-button-reset' : 'btn cbi-button cbi-button-apply',
							'click': ui.createHandlerFn(this, 'handleTogglePort', pName, !isEnabled, container)
						}, isEnabled ? _('Disable') : _('Enable')),
						' ',
						E('button', {
							'class': 'btn cbi-button cbi-button-action',
							'disabled': isEnabled ? null : 'disabled',
							'click': ui.createHandlerFn(this, 'handleCyclePort', pName, container)
						}, _('Power Cycle'))
					])
				])
			]));
		}

		if (portNames.length === 0) {
			rows.push(E('tr', { 'class': 'tr placeholder' }, [
				E('td', { 'class': 'td', 'colspan': '7' },
					E('div', { 'class': 'alert-message warning', 'style': 'margin:.25em 0' },
						_('realtek-poe is temporarily unavailable or restarting — retrying every 5 seconds...')))
			]));
		}

		var portsSection = E('div', { 'class': 'cbi-section' }, [
			E('h3', {}, _('Per-Port Status')),
			E('table', { 'class': 'table cbi-section-table' }, rows)
		]);

		return E([], [ summarySection, portsSection ]);
	},

	render: function(data) {
		var self = this;
		var container = E('div', {});

		dom.content(container, this.renderContent(data, container));

		poll.add(function() {
			return self.refreshData(container);
		}, 5);

		return E([], [
			E('h2', {}, _('Power over Ethernet (PoE) Status')),
			E('div', { 'class': 'cbi-map-descr' },
				_('Live status from realtek-poe over ubus (24 PoE+ copper ports lan1–lan24; SFP ports lan25–lan28 do not support PoE). Auto-refreshes every 5 seconds.')),
			container
		]);
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
