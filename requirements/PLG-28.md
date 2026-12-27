# PLG-28 — By default every plugin runs in one sandbox, and the choice is made when the set is composed

## need

Under PLG-12 a module the host opens is an instance with its own stack and
memory; that cost, not code size, bounds how many plugins stay resident (the
calculator asks WAMR for 64 KiB), and only one plugin runs at a time. So the
default puts a set's plugins in one module with one linear memory and the host
opens one instance.

`plugc bundle` links each plugin under its own id
(`calculator-wasm:plug_init`) beside a `bundle:manifest` export listing
plugins and entry points. The composer chooses standalone or bundled per
plugin.

Sharing memory has two consequences: a trap restarts the whole bundle, and
only what was kept through `keep` (PLG-25) survives; and capability
enforcement between bundled plugins is soft (hardware does not stop reaching a
neighbour's data). The import list still bounds the bundle (PLG-12); a plugin
holding a credential argues for its own standalone module.

## accepts

- plugc bundle takes N module plugins and links one bundle.wasm, and a single plugin makes a valid bundle
- every export a plugin's standalone module has, the bundle has under `<id>:`, and no plain contract name survives in the export section
- the bundle exports bundle:manifest, returned the way a document is, naming the set and each plugin's entry points
- a plugin whose entry point does not match the contract's signature is refused at link time
- a check that needs no device reads the bundle's export and data sections back and fails on a leaked name or an overlapping segment
- the host tracks the active plugin from the export it called, refuses capabilities on that plugin's manifest, and restarts the whole bundle after a trap with keep-held state intact

## note

The composer half is done and checked - plugin/plugc.py and
plugin/test/test_wasm_bundle.py. The host half is the last acceptance
above and is `next`: cap_wasm opens a bundle, resolves `<id>:plug_*`,
keys `keep` namespaces and capability refusal on the active plugin, and
restarts the instance after a trap. It waits on the runtime work under
way in cap_wasm rather than being written twice.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
