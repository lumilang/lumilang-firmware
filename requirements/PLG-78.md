# PLG-78 — plugin-manager shows what this board actually holds, and can ask for or drop one plugin

## need

`plugin_manager.c` is a browser for whole images: it lists the published sets
this chip could run, and a tap calls `cap_store_follow()`. A board can now
also hold plugin bytes its image was never built with (PLG-46), report them
(PLG-49), run them (PLG-50), drop them (PLG-48) and ask for one (PLG-77), and
none of that is visible from the one screen whose subject is plugins. A person
cannot see that this board runs a pushed `clock-face` rather than the one in
its image, cannot see a pushed module the image has no plugin for, and cannot
remove either.

The gap is worst where it is quietest: "installed" means two things on the
same board, linked into the running image and present on storage, and nothing
says which. A row that collapses them tells somebody a comfortable thing the
panel does not know.

## accepts

- the screen names four states, distinctly, each from what already knows it: **in this image** (`plug_find()` resolves it, `plug_origin()` says linked-in); **pushed, running** (`plug_origin()` says the override is live, PLG-41); **on storage, not in this image** (PluginFS holds it, the image does not); **asked for, waiting** (a request is outstanding, with real byte counts while the push streams)
- a row for a plugin this board has bytes for offers **remove**; a row for one it does not offers **ask for it**. A state with no honest action offers no button, rather than a button that cannot work — the rule `plugin_manager.c` already applies to an unpublished set
- removing the plugin that is currently the open app, or one whose pushed bytes are a live override, asks first. Removing anything else does not: a confirmation on every action is a confirmation nobody reads
- an unanswered request says so on the screen when PLG-77's wait runs out, in the same sentence-per-cause voice `trouble()` already uses for the store — not a spinner that never stops
- nothing on this screen invents progress. Where the receiver has real byte counts they are shown; where it has none the screen says what it is waiting for in words
- every tappable element meets `lumilang/TOUCH.md` rule 1 on the narrowest panel this plugin claims (its manifest says `min: [240, 240]`), and destructive actions meet rule 1's 10 mm/3 mm clearance
- the set-following path is untouched: the catalogue fetch, the published-set rows and `cap_store_follow()` behave exactly as before, and a board with no plugin-push receiver in its image (no `PANEL_MQTT_PLUG`) sees exactly today's screen rather than a section of dead controls
- the plugin reaches all of the above through capabilities its manifest declares — `plugin/test/test_boundaries.py` passes unchanged

## note

Booted 2026-09-13 (`plugin/test/test_qemu.py plugreq`, esp32c3 under QEMU with
a real broker, 120 s): `espsim click pm_ask_wasm-host` published the request,
the note read `waiting` while true, an ordinary `dn/plug/` push answered it,
and the row became removable on its own. Buttons are named for the plugin
(`pm_ask_<id>`), not the row, since a row index changes with the board's
contents. Host tier: 81 checks (`harness.py test plugin-manager`) over the row
states, the ask, pushes, a refusal, removal with confirmation, and touch
geometry. Cost: `s_view` 3072 to 4096 (an overflowing document silently loses
trailing rows) plus 160 B of row table, on a real esp32c3 link, with state as
an enum and one shared phrase buffer. Not covered: a catalogue that offers an
id the board has never heard of (PLG-79).

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
