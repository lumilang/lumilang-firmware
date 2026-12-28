# WEB-23 — Any number of LumiLang documents on one page draw through one renderer instance, each a context with its own live tree and clock

## need

A LumiLang document is meant to be embeddable as a widget: someone builds a
control or a tile and puts it on their dashboard, maybe every button on
it. An instance of render.wasm per widget does not scale there: each
reserves about 10 GB of address space, so a renderer process holds about
125 of them (WEB-21) and then refuses with "Out of memory: Cannot
allocate Wasm memory", and each costs about half a megabyte of memory
before it draws. A page of widgets shares one instance instead, and so
that a state change still eases and a press is still a press, each
widget keeps its own live tree and clock in it as a context: the
module's own displays, timers and animations per context, and the
statics of LumiLang and the renderer swapped by the host. The website's
panels share an engine the same way.

## accepts

- `node tools/websim/test_contexts.js` boots 40 contexts of five documents (four small widgets and living_room) in one instance, then animates them interleaved with presses and drags; every frame, as a canvas holds it, and every event equal the same calls on an instance of its own, and an extra context costs under 64 KB of wasm memory
- the same test: a frame hands over only the areas that changed, each by itself, and no more pixels than on an instance of its own
- the same test: this holds while contexts change size and are freed and opened again, and one whose canvas lost its picture is drawn whole in one frame
- a module names the statics a context owns in its own section `lumilang.contexts`, from the link map; a static added to any app source is per-context unless it is the theme's, cJSON's, the PNG writer's, the heap counter's or named `g_*`
- `<lumilang-widget>` (tools/websim/lumilang-widget.js) draws every widget on a page through one instance per theme, takes its document by `src` or property and its state by attribute, property or a Home Assistant `hass` object, emits `lumilang-action` events, and gives up its canvas pixels while out of view
- the panels of a page that take their frames by `onFrame` (`tools/websim/panel.js`) share one instance and show and report what each does alone; one that stops the instance goes on in its own, and the others start again in one new instance with their newest state (`node tools/websim/test_panel.js`)
- a transition, a timer and the time of day go on after a frame that changed nothing (test: a transition with a still frame in it, and a minute that turns)
- a widget out of view, in a hidden tab or under a covered view is not drawn and asks for no frame while its values change, and with none in sight the loop stops; the first picture on return shows the newest values (test: 0 calls, picture equal to a fresh one)
- the pointer over a widget says what a press there does, by the renderer's own hit rule, as on the website (planned; browser test)
- a widget whose document cannot be drawn, or that is removed while it draws, leaves the others on the page drawing and answering (test with one faulty widget among ten)
- a page of 200 widgets in headless Chrome holds one wasm memory, and a module without contexts is still drawn, each frame a cold boot

## note

A widget-scale study has the measurements and the
architectures compared; tools/websim/bench/ reproduces them. Not covered here:
no real old tablet, Safari or 32-bit Android has run it. The Home
Assistant card uses it through panel.js (HA-110 of its register). The point on a faulty widget was added on 2026-12-26 and has no test yet.

Not met on 2026-12-26: a frame that changes nothing ends a widget's loop, so a transition can stand still and the time stays that of its first frame.
After a fault in the renderer every widget starts anew and loses what a person had set on it. No test covers the time out of view or the pointer.
Hence `gap`. The website's screens are the second user of contexts.js, with tests in a browser of its own (WEB-126 of its register).
