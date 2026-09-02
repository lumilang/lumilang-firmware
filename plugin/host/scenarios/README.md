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

panel:
  size: 480x320               # the panel a scenario says this board has
  shape: rect | round
  nav: gesture | buttons | edge

time:
  tick: 33                    # ms of harness clock per frame
  settle: 3000                # after app_main() returns, before the first step
  watchdog: 60                # wall-clock ceiling; LVGL halts rather than
                              # returning when its pool runs out

wifi:
  join: true                  # the network answers
  creds: true                 # there are credentials to answer with
  ssid: workshop

store:
  catalogue:                  # what device.json serves, as rows
    - {id: desk, title: Desk, state: published}

images:                       # every image this panel can be running
  - name: remote
    store_id: remote          # the channel it is published on
    set: [launcher, plugin-manager, samsung-tv]
    version: 0.1.0
    boots: true               # exactly one image starts

steps:
  - name: launcher
    do: shot | tap | wait
    target: open_calculator   # a node id, resolved in the laid-out tree
    taps: [k7, kadd, k8, keq] # several taps, one picture
    ms: 70000                 # `wait` only
    after_ms: 500             # frames run after the step, before the picture
    hold_ms: 120              # how long the finger is down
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

## Expectations

One line each, checked against the step's record and its tree dump. An
expectation this runner does not know is refused before anything is built,
because an assertion that silently passes is worse than one nobody wrote.

| key | is true when |
|---|---|
| `image: NAME` | the set id running is that image's |
| `open: ID` | the runtime last handed the screen to that app (`@@OPEN`, from plug.c) |
| `at_home: BOOL` | `plug_at_home()` says so |
| `present: [ID...]` | those nodes are in the tree |
| `absent: [ID...]` | they are not |
| `text: {ID: STRING}` | that node's text is exactly that |
| `min_nodes: N` | the screen layer holds at least N widgets — what "not blank" is, from here (DEV-9) |
| `hit: ID` | the tap reached that widget |
| `verb: VERB` | carrying that verb |
| `dispatched: [VERB...]` | the panel dispatched exactly those verbs during this step, in order — and `[]` is the assertion that it dispatched none |
| `display: active \| dim \| off` | what the panel is doing: the display timeout's own state (UI-13), which is not the same question as what its backlight is doing |
| `follows: SUFFIX` | the channel in NVS ends with it |
| `ota: {installs, restarts, fetches, aborts, state, confirmed}` | the OTA doubles counted that |
| `uicheck: N` | `lumilang/uicheck.py` finds at most N errors on this screen |

`dispatched` is the one that asserts a thing did **not** happen, which is why
it is not `verb`. `verb` is what the widget under the finger *carried*, read
out of the document at the moment of the press — and a panel that swallows a
touch and one that delivers it put the same widget under the same finger with
the same verb written on it. What was actually dispatched is a fact about the
panel, so the panel says it: `main.c` prints `@@VERB` for each verb it routes,
which is the single place all of them pass through, and the runner reads them
out of the stream the way it reads `open` out of `@@OPEN`. A waking touch that
presses something fails `dispatched: []` and is named in the failure.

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
