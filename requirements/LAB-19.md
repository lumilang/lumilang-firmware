# LAB-19 — The emulator tier's named capability gaps hold today, and closing one does not go unnoticed

## need

The QEMU/host emulator tier is "almost" hardware, and the distance is stated in scattered places rather than as one register claim. `plugin/targets.json` gives `esp32c3` (what QEMU boots) and `esp32` `psram_bytes: 0`: the whole automated tier has never had PSRAM, and `panel_display.c` says a real PSRAM draw-buffer bug "had never booted outside PANEL_SIM" (display-fleet#529, filed 2026-09-12). `PLUG_LINK=openeth`, the emulator's only network link, was silently broken for weeks (display-fleet#527) because nothing in CI compiles it, so a green run proved nothing about networking (display-fleet#530, unfixed). Android's OS-tier emulator swaps `ssdp`, `tcp`, `wol` and (outside `--selftest`) `https` for real POSIX implementations by `android/mkapk.py`'s docstring and never swaps `fake_cap_ws.c`, so no build can exercise a real WebSocket handshake, TLS or pairing (Android TV remote check, 2026-09-11). Each is a named, current gap, not a defect in the tier existing; the danger is a gap nobody checks being closed or widened unnoticed.

## accepts

- `plugin/targets.json` reports `psram_bytes: 0` for both `esp32c3` and
  `esp32` — checked by reading the file. A change to either value is a
  capability gain for the emulator tier and should be read as one, not
  slip in as a routine edit.
- no workflow under `.github/workflows/` builds with `PLUG_LINK=openeth`
  — checked by reading every workflow file. True today (issue #530); the
  four lab scripts that do build it are not CI and this line does not
  claim otherwise.
- `android/mkapk.py` never substitutes a real websocket capability for
  `plugin/host/fakes/fake_cap_ws.c` — checked by reading the file's own
  substitution list. True today; TLS, pairing and a real cert handshake
  stay unreachable from this tier until it changes.

## note

Raised 2026-09-12 alongside LAB-18 and LAB-20, from
the tool-suite hang audit. Status `gap` names the honest shape:
three real capability gaps, each with an owning issue (display-fleet#529 and
display-fleet#530; Android's is not yet filed as its own issue, cited instead
from the Android TV remote check), asserted here as current facts
a test checks, not fixed. Closing display-fleet#529, display-fleet#530, or
wiring a real websocket into `mkapk.py` should be read against this entry and
its `accepts` line updated to match, not left passing on stale text.

