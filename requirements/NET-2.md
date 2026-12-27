# NET-2 — Authorized, transparent, scope-bound operation

## need

The tool operates on a customer's network, so it must be inspectable and
consent-bound, never covert. Every action requires an explicit scope and
is refused before a packet is sent if the target is outside it; there is
no default and no wildcard. Every action lands in an append-only audit
log the customer could read. Nothing exists whose only purpose is to
evade detection or defeat access controls — a firewall block is the
correct outcome, not something to route around.

## accepts

- an action with no scope is refused
- a target outside scope is refused before any packet is sent, and logged
- every action is recorded in an append-only audit log
- no capability is aimed at evasion or access-control bypass
