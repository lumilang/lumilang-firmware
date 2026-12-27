# WEB-10 — A live LVGL session survives between frames, driven by real touch/scroll input

## need

Every frame this site drew was a cold boot: the display opened, the clock
reset and the tree rebuilt thirty times a second, so two things were
impossible. A motion role's animation is a real LVGL animation that needs
later frames to run, so ambient motion could only be resampled at a new tick,
and a state transition had nothing to ease from (display-fleet#691). And a
scroll-snap carousel, proven on firmware against a real drag, could not be
shown, since LVGL's scroll state needs a live input device and scroll object
that a rebuild destroys.

The docs page now resumes the kept tree and clock for every call after an
instance's first; a new instance or changed geometry still gets the cold-boot
frame. Scrolling also needs pointer input: one touch sample per call, a drag
being several calls, as on the OS tier.

## accepts

- a render call after an instance's first `--resume`s by default; only a fresh instance or a geometry change draws a cold-boot frame
- a second geometry in one process, a `--size` list or a resident call at a new size, draws byte for byte the frame a fresh process draws at that size, for every example in `lumilang/examples/` with its `use` inlined (`tools/websim/test_resident.js`, no known-issue exceptions)
- a document with a `motion` role continues animating between resumed frames with nothing dragging it, as real `lv_anim_t`s and not a resample at a new tick (`tools/websim/test_persistent.js`: espresso's and energy-flow's frames 0 and 299 of 300 differ)
- a document with no `motion`, `flow` or `scroll` renders pixel-identical to the pre-WEB-10 cold-boot model at the same tick (no regression to a literal document's own determinism)
- `--touch X,Y,DOWN` on a resumed `lumilang_frame()` call is one pointer sample for LVGL's own indev, generalised (not carousel-specific): any document with a scrolling container can be dragged through it
- a drag past the scroll-vs-tap threshold and short of a snap container's child pitch settles the container exactly one pitch, not a drag-proportional amount; one under half that pitch settles back where it started, as `carousel/NOTES.md` proved on booted firmware, reproduced through `render.wasm` (`tools/websim/test_drag.js` and a headless-browser Pointer Events drag on the built page)
- a switch away from and back to gesture handling (a tap-only document, an unattended scrolling one) needs no distance heuristic in JavaScript: the renderer's tree reflects the real scroll, so the existing press/release node-identity check tells a tap from a drag
- a resumed frame of the document an instance already shows re-reads nothing: the state goes to `lumilang_patch_state` against the kept tree, as a board patches after one parse, and the docs page writes the document only when it changes
- `node tools/websim/test_persistent.js` sees espresso's heap peak over 40 resumed frames with a changing state stay below the same frames re-reading the document, and its live heap above zero
- switching a resumed instance's document (an edit in the editor) does not trap or corrupt the session, exercised for a sustained run because the screen-replacement lifecycle has had a real past bug (`tools/websim/test_persistent.js`)
- a press and its release that both fall between two frames still reach LVGL as a press, then a release: pointer samples are queued one per frame, a move replacing a queued move but never a press or a release, and a press or release wakes a screen idling at its slower rate
- `docs/verify_drag.mjs`, after a touch drag scrolls ha_widgets_group to its middle, sees a 40 ms tap on a power key report once, a tap straight after the scroll ends report once, and a slider follow a drag and report once on release
- an example page takes a finger on any document with an `on.tap` or `on.hold`, whether or not the example binds an act, while an index card keeps such a document swipeable; `node docs/test_acts.mjs` holds it for every example; `docs/verify_press.mjs` sees a tap on espresso's Stop, no act bound, reach the renderer
- an example page takes a finger on a document with an `input`: a mouse or touch tap on the field draws the panel's keyboard (`docs/verify_press.mjs` on text-entry; `node docs/test_acts.mjs`)

## note

Not built: a JavaScript approximation of scroll or snap. Every pixel comes
from LVGL's own scroll and snap logic running against a real synthetic touch
stream, as `espsim drag` does on a board. `--scroll ID=PX` stays a different
thing: a container offset for one screenshot, a layout question and not an
input one. Pacing matters: LVGL's throw is velocity-based, so the same
distance over fewer, larger tick steps reads as a harder flick and overshoots;
`tools/websim/test_drag.js` records the pacing it settled on, matching the OS
tier's `deliver_drag()`.

torture_home_full is in test_persistent.js's STILL_AT_OPEN: its ambient motion lies below the 320x240
opening screen (at 800x480 four frames differ, 287 px at x 37-58, y 240-261), and the entry fails the day a frame moves.
