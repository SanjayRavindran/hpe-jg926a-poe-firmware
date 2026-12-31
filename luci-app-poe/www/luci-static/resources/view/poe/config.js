'use strict';
'require view';
'require form';
'require uci';

return view.extend({
	render: function() {
		var m, s, o;

		m = new form.Map('poe', _('PoE Configuration'),
			_('Configure global PoE power budget and per-port IEEE 802.3af/at settings. Saving and applying automatically reloads realtek-poe.'));

		s = m.section(form.TypedSection, 'global', _('Global Settings'));
		s.anonymous = true;
		s.addremove = false;

		o = s.option(form.Value, 'budget', _('Power Budget (W)'),
			_('Maximum total PoE power budget in Watts (JG926A PSU limit: 370 W).'));
		o.datatype = 'range(1,370)';
		o.placeholder = '370';
		o.rmempty = false;

		o = s.option(form.Value, 'guard', _('Guardband (W)'),
			_('Optional guardband power reserve in Watts.'));
		o.datatype = 'uinteger';
		o.placeholder = 'auto';
		o.optional = true;
		o.rmempty = true;

		s = m.section(form.TableSection, 'port', _('Port Settings'));
		s.anonymous = true;
		s.addremove = false;
		s.nodescriptions = true;

		s.cfgsections = function() {
			var sections = uci.sections('poe', 'port');
			sections.sort(function(a, b) {
				var na = parseInt((a.name || '').replace(/\D+/g, ''), 10);
				var nb = parseInt((b.name || '').replace(/\D+/g, ''), 10);
				if (!isNaN(na) && !isNaN(nb) && na !== nb)
					return na - nb;
				return String(a.name || '').localeCompare(String(b.name || ''));
			});
			return sections.map(function(sec) { return sec['.name']; });
		};

		o = s.option(form.DummyValue, 'name', _('Port'));
		o = s.option(form.DummyValue, 'id', _('MCU Port'));

		o = s.option(form.Flag, 'enable', _('Enable'));
		o.editable = true;
		o.rmempty = false;

		o = s.option(form.Flag, 'poe_plus', _('PoE+ (802.3at / 30W)'));
		o.editable = true;
		o.rmempty = false;

		o = s.option(form.ListValue, 'priority', _('Priority'));
		o.value('3', _('Critical (3)'));
		o.value('2', _('High (2)'));
		o.value('1', _('Normal (1)'));
		o.value('0', _('Low (0)'));
		o.default = '2';
		o.editable = true;
		o.rmempty = false;

		return m.render();
	}
});
