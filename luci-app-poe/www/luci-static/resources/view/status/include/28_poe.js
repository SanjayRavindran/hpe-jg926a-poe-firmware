'use strict';
'require baseclass';
'require rpc';

var callPoeInfo = rpc.declare({
	object: 'poe',
	method: 'info'
});

var callPoeDebug = rpc.declare({
	object: 'poe',
	method: 'debug'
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

return baseclass.extend({
	title: _('Power over Ethernet (PoE)'),

	load: function() {
		return Promise.all([
			L.resolveDefault(callPoeInfo(), {}),
			L.resolveDefault(callPoeDebug(), {})
		]);
	},

	render: function(data) {
		var info = data && data[0] ? data[0] : {};
		var debug = data && data[1] ? data[1] : {};

		if (!info || (!info.firmware && !info.ports)) {
			return E('table', { 'class': 'table' }, [
				E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td left', 'width': '33%' }, _('Controller')),
					E('td', { 'class': 'td left' }, [
						E('em', {}, _('realtek-poe temporarily unavailable — retrying automatically... ')),
						E('a', { 'href': L.url('admin/network/poe/status') }, _('Manage PoE ports'))
					])
				])
			]);
		}

		var ports = info.ports && typeof info.ports === 'object' ? info.ports : {};
		var portNames = sortPortNames(Object.keys(ports));
		var delivering = 0, searching = 0, disabled = 0, fault = 0;
		var activeBadges = [];

		for (var i = 0; i < portNames.length; i++) {
			var name = portNames[i];
			var p = ports[name] || {};
			var st = p.status || '';

			if (st === 'Delivering power') {
				delivering++;
				var pw = (p.consumption != null) ? '%.1f W'.format(parseFloat(p.consumption)) : '';
				activeBadges.push(E('span', {
					'class': 'label',
					'style': 'margin-right:.35em;margin-bottom:.25em;display:inline-block;background:#2e7d32;color:#fff'
				}, pw ? '%s: %s'.format(name, pw) : name));
			} else if (st === 'Searching' || st === 'Requesting power') {
				searching++;
			} else if (st === 'Disabled') {
				disabled++;
			} else if (st) {
				fault++;
			}
		}

		var budget = parseFloat(info.budget) || 0;
		var consumption = parseFloat(info.consumption) || 0;
		var remaining = Math.max(0, budget - consumption);

		var ctrlParts = [];
		if (info.mcu)
			ctrlParts.push(info.mcu);
		if (info.firmware)
			ctrlParts.push(_('Firmware %s').format(info.firmware));
		if (debug && typeof debug.device_id === 'number')
			ctrlParts.push('ID 0x%s'.format(debug.device_id.toString(16).toUpperCase()));

		var budgetNote = _('%.1f W remaining').format(remaining);
		if (debug && debug.reported_budget != null)
			budgetNote += ' · ' + _('MCU reported budget: %.0f W').format(parseFloat(debug.reported_budget));

		var summaryParts = [
			_('%d Delivering').format(delivering),
			_('%d Searching').format(searching),
			_('%d Disabled').format(disabled)
		];
		if (fault > 0)
			summaryParts.push(_('%d Fault').format(fault));
		summaryParts.push(_('(%d total)').format(portNames.length));

		var portsCell = [
			E('div', {}, [
				summaryParts.join(' · '),
				' ',
				E('a', { 'href': L.url('admin/network/poe/status') }, _('Manage PoE ports'))
			])
		];
		if (activeBadges.length > 0)
			portsCell.push(E('div', { 'style': 'margin-top:.35em' }, activeBadges));

		var table = E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Controller')),
				E('td', { 'class': 'td left' }, ctrlParts.join(' · ') || '—')
			]),
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Power Consumption')),
				E('td', { 'class': 'td left' }, [
					progressbar(consumption, budget),
					E('div', { 'style': 'font-size:90%;margin-top:.25em;opacity:.85' }, budgetNote)
				])
			]),
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Ports')),
				E('td', { 'class': 'td left' }, portsCell)
			])
		]);

		return table;
	}
});
