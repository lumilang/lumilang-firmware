# PLG-68 — A WASM-hosted plugin reaches a composed, CI-built, OTA-publishable image

## need

`.github/workflows/build.yml`'s `PANEL_SET` and `plugin/store/store.json`'s `"shipped"` set both named six plugins and none WASM-hosted, unchanged since samsung-tv joined 2026-09-08. PLG-12 built the hosting mechanism, PLG-16 proved a module boots and answers under QEMU, and display-fleet#477 composed `calculator-wasm` alone, but nothing composed a WASM-hosted plugin alongside the other five real members, built it for the real `esp32s3`, or wired CI to publish it. The mechanism existed and the path to a board did not.

`calculator-wasm` is the vehicle: it requires only `{cap: wasm}`, its LumiLang document is generated from native `calculator`'s, and it is conformance-tested against native `calculator`'s twenty-check suite, so a build composing it composes the same screen and arithmetic as the plugin it stands in for. Two separate proofs are needed: the real `esp32s3` target links, and the same plugin list boots and renders under QEMU (built for `esp32c3`, since no lower tier sees pixels).

## accepts

- `.github/workflows/build.yml`'s `PANEL_SET` and `plugin/store/store.json`'s `"shipped"` set both name `calculator-wasm` in place of `calculator`, kept identical to each other the same way the rest of that six-plugin list already is (issue #379's drift precedent)
- `python3 plugin/plugc.py --target esp32s3 build $PANEL_SET` links clean - the exact composition CI's `panel app (esp32s3)` job builds - with room left in the app partition (measured 2026-09-12 on the six plugins then shipped, samsung-tv included: 1,907,552 of 3,145,728 bytes, 39% free)
- the same plugin list, composed for `plugc.py`'s default `esp32c3` target, boots in the QEMU lab: `launcher` opens as home with `open_calculator-wasm` on its tile row and tapping it opens `calculator-wasm`'s screen (`@@WASMOPEN`)
- `calc_readout` answers taps as native `calculator`'s own widget does: `k2` then `k3` reads back `"23"`, the digit accumulation `test_calculator.c`'s `sum` case exercises for native
- a committed `test_qemu.py` case (`shipwasm`) re-checks this composition and this tap sequence on every future run rather than resting on this session's transcript
- the "two WASM-hosted plugins in one image" limitation `PLG-62` records (`cap_wasm_host()` replaces rather than composes the import table) does not arise here: this six-plugin set carries exactly one WASM-hosted plugin

## note

What this does not claim: that tapping an operator, `=` or `C` key on either delivery mode of the calculator produces a correct answer. It does not: `@@VERB` never fires for `kadd`, `ksub`, `kmul`, `kdiv`, `keq` or `kclear` on native `calculator` either, confirmed against the plain `calculator` set. Filed as display-fleet#555 rather than fixed here: it is a pre-existing shared-renderer defect (by first reading `lumilang_action.inc`'s `action_verb()` and `name_of()` arena) well outside a CI-composition change's file scope. Real hardware is out of scope (`disp/admin` unflashable, noted 2026-09-12); the remaining manual step once a board is available is `panel/CLAUDE.md`'s PROD-BLOCKER approval: publish the board's id to `disp/<id>/dn/ota/approve`, then watch the OTA and reboot over MQTT (`.claude/skills/board-mqtt/SKILL.md`, `tools/otaflash.py --watch`).

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
