# PLG-14 — What a plugin may spend, in flash

## need

"It fits" belongs to a whole set, which the composer enforces (PLG-4). A
plugin author's question, can I afford this, had no answer: the only budget
was a whole-image number checked after a long link. So geometry is restated
per plugin, every number from a built image.

They are PLG-1's fallback world: a plugin is linked into one image charged
against one app slot. Under PLG-12, the main line, a plugin is a downloaded
module with no budget yet, and every figure must be recomputed, the runtime's
first.

The small board decides: a 2,031,616-byte app slot less a 1,522,976-byte panel
application leaves 497 KiB for all plugins, and a set carrying the network
used 367 KiB, leaving 130 KiB. Ceilings are what is left divided by plausible
apps per panel. The WebAssembly runtime, 296 KiB, is about 58% of that budget,
so the small board takes PLG-1's path (PLG-12).

## accepts

- an app plugin's own archive is at most 32 KiB, and a capability's closure at most 256 KiB, on every target
- every plugin manifest carries a measured own_bytes and closure_bytes per target, written by the build and never typed by hand
- a plugin over its ceiling is refused with the measurement, the ceiling and the overage, before the set is linked
- the two ceilings are machine-readable in this entry, so a build reads them from the register rather than from a copy that can drift
- the base application size the budget subtracts is read from a built image, and a stale one fails the check rather than under-reporting the budget
- each figure states the target it was measured on, because a budget without a board is not a budget

## note

The measurements, so they can be re-taken. Composed esp32c3 images from
plugin-host/sets: one trivial app, 483,984 bytes; plus cap_tcp, cap_tls,
cap_https, cap_ssdp, upnp-av and sonos-remote, 851,216; adding dlna-renderer
as a second upnp-av consumer, 853,072 (a marginal 1,856, PLG-3's sharing claim
as arithmetic); adding net-agent and cap_control, 914,416; cap_wasm with a
trivial module, 780,384. `panel/build/panel.bin` is 1,522,976 bytes while
`targets.json` carries base_app_bytes 1,496,416, stale by 26,560, the failure
the fourth accepts line is about. It was left alone because correcting it
changes what the composer refuses.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
