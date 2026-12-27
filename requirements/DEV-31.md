# DEV-31 — A panel whose first address cannot be reached tries the next one it was given, and never because it was refused

## need

A path can carry HTTP and not WebSocket (a proxy that drops Upgrade), or a panel can be moved to a network
where Home Assistant's address is gone. The panel keeps two addresses, `uri` and `uri2`, and falls to the
second on transport failure only: a refusal by the credentials means Home Assistant said no, and trying a
broker that might say yes would turn a revoked panel into a leaking one.

## accepts

- after three consecutive transport failures on `uri`, none of them a refused CONNECT, the panel dials `uri2`, and goes back to `uri` once an hour or at boot; a refused CONNECT on either never moves to the other (host test)
- `t` in `up/health` and the console line names the address in use, and `tried` the one that failed and why (host test; QEMU with a stub that answers HTTP 400 to Upgrade)
- `uri2` is a keep key written by the same serial door as `uri`, in the door's field table, and a line without it leaves it alone (WEB-16 contract; `tools/test_page.js`)
- no address is tried that the install link or the typed flow did not write: nothing in the image names a host (SEC-1)

## note

The ladder is `uri` then `uri2`, nothing between: no long-poll or server-sent-events tier (settled
2026-10-08), and so no custom esp-mqtt transport.
