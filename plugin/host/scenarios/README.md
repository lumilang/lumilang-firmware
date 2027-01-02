# Scenarios

A scenario is a file, not a script (LAB-6). It says what the panel is, what
happens to it in order, and what has to be true after each thing — and nothing
in it is code, so the person who designed a screen can write its test without
reading the harness.

    python3 plugin/host/harness.py os --scenario plugin/host/scenarios/first-run.yml \
                                      --out /tmp/first-run

Every step leaves `NN-name.png` and `NN-name.json` in `--out`: a picture of the
panel and the widget-tree dump `lumilang/TREEDUMP.md` defines, which is the same
document `lumilang/uicheck.py` grades and the same one `espsim tree` produces on
the bench. The dumps are byte-identical between runs on any machine at any
load, because every millisecond in a scenario is on the harness's own clock
(LAB-7) — a scenario that waits a minute for the OTA watch task costs about a
tenth of a second of real time.

The reader is `plugin/host/scenario.py`, and it is a strict subset of YAML
rather than PyYAML: a tinylab carries jsonschema and no PyYAML, and this tier
has to run there. It understands maps, lists, `[flow, lists]`, `{flow: maps}`,
quoted and bare scalars and `#` comments, and refuses anything else by name and
line number instead of guessing.

## The document

```yaml
scenario: first-run           # its name, in the summary line
title: ...                    # what it is for, for a person
like: start-quiet.yml         # optional: takes panel, time, wifi and images from the scenario beside it, except those given here

panel:
  size: 480x320               # the panel a scenario says this board has
  shape: rect | round
  nav: gesture | buttons | edge
  keys: {step: 45, act: 0}    # optional: role: GPIO, in the order of boards/README.md's role sets (HW-42)
  language: de                # optional, default en: what the panel's own screens speak
  touch: false                # optional, default true: no touch bus (one key is then `scan`, not `system`)
  dpi: 119                    # optional: the glass's density; the panel is told its size in mm (150 if absent)
  density: 2                  # optional, default 1: device pixels per document pixel, the Android app's libpanel2x.so (APP-3); size, x, y, dx and dy stay document pixels
  dimmable: true              # optional, default false: a GPIO backlight with a rate, so the settings sheet has a slider (UI-120)
  backlight: {controller: SH8601, pin: 38, hz: 5000, active: low, expander: false}   # optional, instead of dimmable: the wiring, and the panel's own rule (HW-198) says whether it dims; `announces_brightness:` expects the announce's flag, `light_drive:` the duty or 0x51 byte the level became

time:
  tick: 33                    # ms of harness clock per frame
  settle: 3000                # after app_main() returns, before the first step
  watchdog: 60                # wall-clock ceiling; LVGL halts rather than
                              # returning when its pool runs out

wifi:
  join: true                  # the network answers
  creds: true                 # there are credentials to answer with
  ssid: workshop
  paired: true                # optional, default false: the panel has its key already, so it dials its server at once
  address: false              # optional: the tcp capability answers no address (cap_tcp_up), as on a panel off its network

store:
  pin: https://...            # optional: the panel starts pinned to this address (NVS ota/url, as a console `follow` leaves it)
  catalogue:                  # what device.json serves, as rows
    - {id: desk, title: Desk, state: published}

images:                       # every image this panel can be running
  - name: remote
    store_id: remote          # the channel it is published on
    set: [launcher, plugin-manager, sonos-remote]
    version: 0.1.0
    build: dev                # optional: the build after the set (OTA-5).
                              #   `dev` is a hand build, and holds; absent,
                              #   the version is base+set and follows
    boots: true               # exactly one image starts
    ctrl: real                # optional: keep ctrl_channel.c, and print the announce's display as @@DISPLAY on stderr
    broker: none              # optional: no broker built in, as a release image; the panel boots with no server (PROV-2)
    origin: dark              # optional: once installed, its own channel answers
                              #   nothing (default: it names this image), OTA-4

steps:
  - name: launcher
    do: shot | tap | drag | scroll_to | key | wait | doc | sntp | net | send   # `sntp`: the time server answers, so an app draws again
    target: open_calculator   # a node id, resolved in the laid-out tree
                              #   (`scroll_to` takes this and nothing else;
                              #   `key`: a role of panel.keys, held hold_ms; `hit` is
                              #   then the node focused after it)
    taps: [k7, kadd, k8, keq] # several taps, one picture
    x: 160                    # `drag` only: start from a bare coordinate
    y: 236                    #   instead of a node's centre
    dx: 0                     # `drag` only: how far the finger travels,
    dy: -150                  #   in document pixels (device pixels at density 1)
    ms: 70000                 # `wait` only
                              #   `net`: target wifi-up | wifi-down | server-up | server-down; `send`: the server
                              #   sends `doc:` with `state:` (an image with mqtt-link and lumilang-remote; UI-210)
    doc: keys-lab.lumi.json  # `doc` only: this file on the screen, shown with `state: {key: value}`
    after_ms: 500             # frames run after the step, before the picture
    hold_ms: 120              # how long the finger is down
    serves: {stable: same}    # the one manifest the fake update page answers from this step on: a channel (stable | dev)
                              #   and what it names, this image (`same`) or another application (`other-app`); OTA-18
    expect: {...}
```

## Taps

A tap is a coordinate. The step names a node, the driver resolves the name to
the widget LVGL laid out, takes its centre, and writes that point into
`g_board_pointer` — the struct a CST816S writes on a real panel and
`sim_control.c` writes on the bench. From there nothing in the harness is
involved: LVGL hit-tests it, `panel_gesture.c` sees the sample before any
widget does, the widget takes the press, `lumilang.c` turns the click into the
verb the document declared, and `main.c` routes it.

Nothing calls a plugin's `event()`. A scenario that reached past the renderer
would prove that a plugin's switch statement works and nothing at all about the
screen, which is the part that breaks. What LVGL decided was under the finger
comes back as `hit`, read out of `LV_STATE_PRESSED` rather than computed a
second time here, so a control covered by the system bar reports the thing on
top of it rather than the thing the scenario meant.

The system bar is on the top layer and is found the same way, so `nav_back` is
tapped exactly as `open_calculator` is.

## Drags

A `drag` is the same pointer, moved while it is down: press at the start
point, ten samples to `start + (dx, dy)`, then lift. That is the only
difference between a tap and a stroke as far as this panel is concerned, and
it is what every layer that can claim a stroke decides on — waking, a system
edge gesture, a scroll, or the tap it would otherwise have been
(`lumilang/TOUCH.md` rule 23). A step that called an event handler could not tell
those four apart.

It starts at a node's centre, like a tap, or at a bare `x:`/`y:` when the
point matters more than the node — a system edge gesture starts in the 4 mm
strip at the very rim of the glass, which is not the centre of anything, and
the interesting question about it is what happens when a control is under that
strip.

## Getting a widget on screen: `scroll_to`

```yaml
  - name: reveal-the-light-row
    do: scroll_to
    target: set_light
```

A step whose only job is bringing something into view so the next step can
touch it. It names the widget, and that is the entire step — the reader
**refuses** an `x:`, `y:`, `dx:` or `dy:` on it, because a distance here would
be the magic number back with a nicer name on it.

It is the one step that is not a coordinate, and the reason is that this is
setup rather than the thing under test. Before it existed, "put `set_light` on
the glass" could only be written as "drag 188 px" — a fact about how tall the
document happens to be today, and `stroke-precedence.yml` retuned its copy of
that fact four times in one day, once per row the settings sheet grew. Each
retune cost a render, a subtraction off a dump, and a run.

So it moves the scrollable ancestors directly, with LVGL's own
`lv_obj_scroll_to_view_recursive()` — the same mechanism behind
`harness.py render --scroll ID=PX` and `sim_control.c`'s `SCROLL id px` on the
bench, so this is another caller and not another mechanism. Nothing about it is
a gesture: a helper that computed a drag distance internally would have moved
the arithmetic rather than removed it.

A booted panel has the same problem and now the same answer:
`espsim send "SCROLLTO set_restart"` scrolls whatever contains the row and
replies with where it landed and whether the point a `TAP` would press is on
the visible part of it — `@@ERR` when it is not. Scenarios themselves still run
on the host tier only; what lives on both tiers is the mechanism under them.

**It asserts, and a scenario stops if it cannot.** After scrolling, the point a
tap would press — the widget's centre, the same point a `tap` step computes —
has to land inside the part of the widget `lv_obj_area_is_visible()` says
survives every ancestor's clipping. If it does not, the run fails with where
the widget is, how much of it is visible, and where its scroller stands: a row
that genuinely does not fit is a finding about the document, and scrolling to
nothing in silence is exactly the failure this replaces. A target that is not
in the tree at all fails the same way — including a row a virtualised `each`
has not realised (UI-15), which `scroll_to` cannot reach and does not pretend
to.

What it does **not** claim is that the widget can be hit; whether something
covers it is what the next step's `hit:` says, out of a real press. That is why
`scroll_to` is nearly always followed by a step that names the same widget.

The record still reports `scrolled`, which is the view that actually moved —
useful in the log, but think before asserting it, since a document that grows
or shrinks until the widget is already on screen makes the honest answer `""`.
`present:` and the following step's `hit:` are the durable assertions.

A step that scrolls in order to prove something *about* scrolling is still a
`drag`, with a real distance and a real threshold to cross. Both live in
`stroke-precedence.yml`, one above the other.

## Expectations

One line each, checked against the step's record and its tree dump. An
expectation this runner does not know is refused before anything is built,
because an assertion that silently passes is worse than one nobody wrote.

| key | is true when |
|---|---|
| `image: NAME` | the set id running is that image's |
| `open: ID` | the runtime last handed the screen to that app (`@@OPEN`, from plug.c) |
| `at_home: BOOL` | `plug_at_home()` says so |
| `present: [ID...]` | those nodes are in the tree and a person can see them |
| `above_bar: [ID...]` | those nodes lie wholly above the navigation bar (the dump's `bar`; with none, the whole glass) |
| `absent: [ID...]` | they are not, or nothing visible is left of them |
| `resident: [ID...]` | those nodes are in the tree, whether or not a person can see them - the assertion that something hidden has not been *evicted* (CAP-1) |
| `text: {ID: STRING}` | that node's text is exactly that |
| `min_nodes: N` | the screen layer holds at least N widgets — what "not blank" is, from here (DEV-9) |
| `hit: ID` | the tap reached that widget |
| `scrolled: ID` | LVGL turned this stroke into a scroll of that view — and `""` says it turned it into no scroll at all |
| `verb: VERB` | carrying that verb |
| `dispatched: [VERB...]` | the panel dispatched exactly those verbs during this step, in order — and `[]` is the assertion that it dispatched none |
| `display: active \| dim \| off` | what the panel is doing: the display timeout's own state (UI-13), which is not the same question as what its backlight is doing |
| `follows: SUFFIX` | the channel in NVS ends with it; `""` says no address is pinned |
| `channel: NAME` | the update channel stored in NVS `ota/ch` (`stable`, `dev`, `""` when none; OTA-18) |
| `ota: {installs, restarts, fetches, aborts, state, confirmed}` | the OTA doubles counted that; `state` is `valid`, `pending_verify` or `invalid` (rolled back) |
| `uicheck: N` | `lumilang/uicheck.py` finds at most N errors on this screen |
| `light_level: N` | the level the backlight was last told to show, 1-100 (0 before any; UI-120) |
| `flushes: N` | the panel flushed at most N frames during this step (`0` on a `wait`: nothing redrew) |
| `flushes_at_least: N` | the panel flushed at least N frames during this step (a frame held back came) |
| `theme: ID` | the panel's theme id (`@@PANEL`), e.g. `hearth-light-mono` |
| `bg: "#RRGGBB"` | token `bg` is that colour |

`dispatched` is the one that asserts a thing did **not** happen, which is why
it is not `verb`. `verb` is what the widget under the finger *carried*, read
out of the document at the moment of the press — and a panel that swallows a
touch and one that delivers it put the same widget under the same finger with
the same verb written on it. What was actually dispatched is a fact about the
panel, so the panel says it: `main.c` prints `@@VERB` for each verb it routes,
which is the single place all of them pass through, and the runner reads them
out of the stream the way it reads `open` out of `@@OPEN`. A waking touch that
presses something fails `dispatched: []` and is named in the failure.

`present` and `absent` are about what is visible, not about what exists.
`hidden` is a property of one widget and not of its children, so a container
that has been hidden — which is how the settings sheet closes, and how
anything on the top layer goes away without being deleted — leaves a subtree
in the dump that no eye can reach. The runner walks the ordered dump and skips
everything under a hidden row, because "is it on the screen" is what somebody
writing a scenario means by both words.

`scrolled` is read from the input device's own scroll object rather than
measured out of the tree. The distinction is the point: a view that happened
to move a pixel and a stroke that LVGL decided *is* a scroll are different
facts, and only the second one cancels the tap underneath it.

`display` is the panel's own answer and not the backlight's. On a backlit LCD
`off` is the light going out; on a reflective panel the image stays without
power, so `off` there is the updates stopping and the backlight never moves.
A scenario asserts the state, and `panel_darkens()` is what decides which of
the two it costs this board.

`uicheck` runs on every step whether or not a step asks about it, and its
findings are in the log either way. The value is a ceiling rather than a
boolean for two reasons: every screen in this tree has at least one finding
today, so `true` would mean the check could only be off; and a ceiling fails on
a regression while letting an improvement through. Tightening one is a hand
edit, which is the point.

## Two images, one scenario

Under PLG-1 a plugin is linked, not loaded, so "installing" is following a
different channel and letting the update path swap the whole image. A scenario
therefore lists the images the panel can be running, and the runner composes
each one before the first frame — a set the device would refuse is refused here
too, by the firmware's own resolver.

Nothing in the runner decides to restart. The panel's own OTA watch task finds
a newer image on the channel the person's tap wrote, installs it and calls
`esp_restart()`; the driver stops at the step that happened on and prints what
the next image inherits — the channel, and the slot state the bootloader would
have left behind. The runner then boots the image *that channel names*, and
refuses if the scenario has not published one there. So the image the second
half of the scenario runs on is chosen by the tap, not by the file.
