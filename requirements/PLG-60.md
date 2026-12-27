# PLG-60 — A plugin's delivery mode is stated, verified per mode, and a capability is designed for both from the start

## need

Flash and RAM measurements have assumed plugins ship composed into `panel/` at
build time. The owner corrected that on 2026-09-11: most plugins will be
WAMR-native, most should ship in both modes, and one that must ship composed
needs verifying again, so the correction runs both ways. The two paths differ:
a composed plugin is a link-time delta plus static DRAM; a hosted one is a
`.wasm` module in PluginFS (PLG-42's partition) with WAMR's per-module RAM
figure. A `panel.bin` size answers only the first, and three measurements in
one session never said so.

It is also a design requirement: the generic WASM host publishes only
`plug_refresh` and `plug_home`, so `cap_https` (and display-fleet#466's layer
on it) has no WASM-facing shim to benchmark; PLG-38 built the mechanism, and
`time` and `websocket` are wired since. Nothing shipping is grandfathered, and
neither mode skips a real check because the other was verified more recently.

## accepts

- a flash or RAM figure for a plugin or capability states which delivery mode it was taken under, compose-time link delta or WASM-hosted (module size against PLG-42's partition plus WAMR's per-module RAM), and a report on one is not read as covering the other (MEA-1's premise rule applied to this boundary)
- a capability's design note states, for each entry point it adds,
  whether a WASM-hosted module can reach it and how (which of
  `cap_wasm_host_kind_t`'s five shapes, or the async bridge for an
  unbounded call) — not merely that native plugins can call it directly
- a plugin's own requirement or manifest states which mode(s) it ships
  in today, native, WASM-hosted, or both, and a claim that it "works"
  names which mode was actually verified; a plugin ported to a second
  mode gets its own real verification for that mode, never inherited
  from the first
- this applies to every plugin already composed into a shipped set, not
  only to new ones — a full pass checking each currently-shipped
  plugin's mode(s) and verification status is real, separate follow-up
  work (filed as an issue, not built inside this entry) rather than an
  unactioned implication of this line
- a capability added after this entry states, at the point it is
  designed, whether it is reachable from a WASM-hosted module and, if
  not yet, names that as a stated gap rather than leaving it silently
  undiscoverable the way `cap_https` was until this entry

## note

Written 2026-09-11 after three flash and RAM comparisons
(the JSON streaming evaluation,
the JSON library consolidation analysis, display-fleet#466's
measurements) used native link deltas without stating that boundary. Both
source reports were amended with a scope note, not redone: their native
numbers stand for that mode, and the WASM-hosted cost of `https_json` and
`json-stream` is unmeasurable until a WASM-facing call path exists. This sits
beside PLG-38 (the mechanism) and PLG-57 (a capability's input-size
assumptions) without duplicating either; it is a process constraint of the
same shape as REG-1, MEA-1 and PLG-57. Reopen when a WASM-facing `cap_https`
shim exists.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
