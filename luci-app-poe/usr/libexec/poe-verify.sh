#!/bin/sh
# One-shot boot-time PoE metadata verifier for HPE JG926A (realtek-poe).
# Checks that every UCI-enabled PoE port has populated mode and power-limit
# metadata in ubus poe.{info,debug}. If a startup UART burst slip left any
# port incomplete, triggers ubus call poe reload (up to 3 attempts) without
# restarting realtek-poe or interrupting active PoE devices.

BOOT_DELAY=0
if [ "$1" = "--boot-delay" ] && [ -n "$2" ]; then
	BOOT_DELAY="$2"
fi

if [ "$BOOT_DELAY" -gt 0 ] 2>/dev/null; then
	sleep "$BOOT_DELAY"
fi

# Wait up to 30 s for ubus object 'poe' to appear
waited=0
while ! ubus list poe >/dev/null 2>&1; do
	waited=$((waited + 2))
	if [ "$waited" -ge 30 ]; then
		logger -t poe-verify "ubus object 'poe' not available after 30s; exiting"
		exit 1
	fi
	sleep 2
done

check_ports() {
	ucode -e '
		let uci = require("uci").cursor();
		let ubus = require("ubus").connect();
		if (!ubus) {
			print("error=ubus_connect_failed\n");
			exit(2);
		}
		let info = ubus.call("poe", "info") || {};
		let dbg = ubus.call("poe", "debug") || {};
		let ip = info.ports || {};
		let dp = dbg.ports || {};

		let enabled = [];
		uci.foreach("poe", "port", (s) => {
			if (s.enable == "1" && s.name)
				push(enabled, s.name);
		});

		let ok = 0;
		let missing = [];
		for (let name in enabled) {
			let pi = ip[name] || {};
			let pd = dp[name] || {};
			let has_mode = (type(pi.mode) == "string" && length(pi.mode) > 0);
			let has_limit = (pd.power_limit_type != null && pd.power_limit_type > 0 && pd.power_budget != null && pd.power_budget > 0);
			if (has_mode && has_limit)
				ok++;
			else
				push(missing, name);
		}

		sort(missing, (a, b) => {
			let na = int(replace(a, /\D+/g, "")) || 0;
			let nb = int(replace(b, /\D+/g, "")) || 0;
			return na - nb;
		});

		print(sprintf("ok=%d/%d missing=%s\n", ok, length(enabled), length(missing) ? join(",", missing) : "none"));
		exit(length(missing) > 0 ? 1 : 0);
	'
}

MAX_ATTEMPTS=3
attempt=1
while [ "$attempt" -le "$MAX_ATTEMPTS" ]; do
	summary=$(check_ports)
	rc=$?
	if [ "$rc" -eq 0 ]; then
		ok_part=$(echo "$summary" | awk '{print $1}')
		logger -t poe-verify "All PoE ports verified OK ($ok_part)"
		echo "$summary"
		exit 0
	fi
	if [ "$rc" -eq 2 ]; then
		logger -t poe-verify "Check failed: $summary"
		echo "$summary"
		exit 1
	fi

	missing_part=$(echo "$summary" | sed -n 's/.*missing=//p')
	logger -t poe-verify "Attempt $attempt/$MAX_ATTEMPTS: missing port config ($missing_part), calling ubus poe reload"
	echo "Attempt $attempt/$MAX_ATTEMPTS: $summary -> reloading poe"
	ubus call poe reload >/dev/null 2>&1 || true
	sleep 12
	attempt=$((attempt + 1))
done

# Final check after last reload
summary=$(check_ports)
rc=$?
if [ "$rc" -eq 0 ]; then
	ok_part=$(echo "$summary" | awk '{print $1}')
	logger -t poe-verify "All PoE ports verified OK after reload ($ok_part)"
	echo "$summary"
	exit 0
fi

logger -t poe-verify "WARNING: incomplete PoE port config after $MAX_ATTEMPTS attempts ($summary)"
echo "$summary"
exit 1
