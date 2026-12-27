# PWR-7 — A woken panel stays awake only for a stated reason, bounds every connection step and never uses a remembered address beyond its lease

## need

Radio time and long leases cost a battery panel more than any refresh: one 10-minute awake window costs about as much as a hundred timer wakes. A wake must end on its own events (screen drawn, broker answered, transfer done) and sleep within a short bound after them; long awake time needs a reason someone can name. A wake that cannot connect must give up and sleep with the existing backoff, and a faster reconnect from a remembered address must never trade away a valid lease.

## accepts

- a first wake (power-on, restart, crash) holds a 45 s startup lease that ends when its work is done (screen in, picture still); a key, a moving transfer or a hold keeps it awake, an unconfirmed image up to 10 minutes (PWR-5) (host test of the rule; board: `t_ms.total`, `lease`, unread)
- a wake awake over 60 s names the leases still held in `up/power` `lease` and in one log line, and reports `boot_ms` (host test of the names and the report; values on a board)
- a wake that never reaches the retained screen is forced to sleep at the 90 s awake budget with the existing backoff and a `fail` count in `up/power`, a frame in flight excepted (host test of the rule; the quiet rule of `panel_display.c` and the broker-off wake on a board, unread)
- Wi-Fi association, DHCP, MQTT connect, subscription and the wait for the retained screen each give up after a stated bound (unmet: only the whole-wake budget exists)
- a key wake, and a first wake with stored credentials, draws nothing until the retained screen is in or 20 s have passed; the key that woke the panel does not end the wait; a timer wake has no deadline (host test of the rule; the glass unseen)
- `hypothesis:` a remembered DHCP address is tried again only while the elapsed time since it was obtained is known and below its lease: a DHCPREQUEST (INIT-REBOOT) counts on the server acknowledgement only, conflict detection stays on, and a refusal, silence or an unknown elapsed time (power loss) takes a full DHCP (host test; the exchange on a board)

## note

2026-10-19: the maintainer decided that no panel stays awake about 10 minutes on its own, that every connection step is bounded and that a remembered address never outlives its lease. S0 adds the stamps that can prove it (DEV-38 `draws`, `boot_ms`, `lease`) and changes no behaviour; the audit is reports/epaper-battery/s0-lease-audit.md. S1 builds the startup release, the reachable forced sleep and the gate; the record across restarts, the step bounds and the 120 s image bound wait.
