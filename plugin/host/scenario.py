#!/usr/bin/env python3
# @req LAB-6
# @req LAB-7
# @req PLG-30
# @req CI-5
"""
A scenario is a file, not a script.

LAB-6 asks for the test to be data so that whoever designs a screen can write
one, and the argument is worth restating because it decides everything about
this file: a test written in shell can be written only by whoever wrote the
harness, and a screen's test is a statement about the screen. So a scenario
names steps, the input each one delivers, and what has to be true afterwards -
and nothing here is a Python callback a scenario can reach for. If an
expectation is not in the vocabulary below it does not exist, and adding one is
a diff to this file that says out loud what is now checkable.

Three parts:

    the reader     an indentation-based subset of YAML, strict, with line
                   numbers on every refusal
    the runner     compose an image per `images` entry, hand the steps to
                   plugin/host/os/host_scenario.c, carry the restart across
    the judge      grade each step's record and tree dump against `expect`

Why the reader is here and PyYAML is not
----------------------------------------
The tier this has to run in is the tinylab (PLAB-15), which carries gcc,
python3, jsonschema and LVGL's source and no PyYAML - and #28's acceptance is
that the scenario runs *there*, in seconds. Two ways out of that were worse
than this one. Importing PyYAML when it is present and falling back otherwise
means the file is parsed by one library on a GitHub runner and by another in a
lab, so a scenario could mean two things and the difference would show up as a
test that passes in one place; and JSON would have cost the comments, which in
a file whose whole purpose is to be read and edited by somebody who did not
write the harness are most of what it is for.

So: one reader, everywhere, that understands maps, lists, flow lists, flow
maps, quoted and bare scalars, and comments - and refuses everything else by
name and line number rather than guessing. A scenario that needs an anchor or a
block scalar is a scenario that has outgrown this file, and it will be told so
rather than silently misread.

    python3 plugin/host/harness.py os --scenario FILE --out DIR
"""

import json
import re
import subprocess
import sys
import time
from pathlib import Path

HOST = Path(__file__).resolve().parent
ROOT = HOST.parent.parent
sys.path.insert(0, str(ROOT / "lumilang"))
sys.path.insert(0, str(ROOT / "plugin"))
import plugc                                                # noqa: E402
import uicheck                                              # noqa: E402


class Refused(Exception):
    pass


# --------------------------------------------------------------------------
# the reader
# --------------------------------------------------------------------------

SCALARS = {"true": True, "false": False, "null": None, "~": None, "": None}


def _strip_comment(line):
    """Everything after an unquoted `#`. Quoted, because a URL has one in it
    about as often as a sentence does, and a reader that ate `#rrggbb` would
    make the theme keys unwritable."""
    out, quote = [], None
    for i, ch in enumerate(line):
        if quote:
            out.append(ch)
            if ch == quote:
                quote = None
            continue
        if ch in "\"'":
            quote = ch
            out.append(ch)
            continue
        if ch == "#" and (i == 0 or line[i - 1] in " \t"):
            break
        out.append(ch)
    return "".join(out).rstrip()


def _scalar(text, lineno):
    t = text.strip()
    if len(t) >= 2 and t[0] == t[-1] and t[0] in "\"'":
        return t[1:-1]
    if t in SCALARS:
        return SCALARS[t]
    if re.fullmatch(r"-?\d+", t):
        return int(t)
    if re.fullmatch(r"-?\d+\.\d+", t):
        return float(t)
    for bad, what in (("&", "an anchor"), ("*", "an alias"),
                      ("|", "a block scalar"), (">", "a folded scalar")):
        if t.startswith(bad):
            raise Refused(f"line {lineno}: {what} is not part of the subset "
                          f"plugin/host/scenario.py reads")
    return t


def _flow(text, lineno):
    """`[a, b]` and `{k: v, k: v}`, one level deep and no nesting.

    One level is what a scenario needs - a list of ids, a handful of counters -
    and nesting inside a flow collection is where a hand-written reader starts
    guessing. It refuses instead."""
    body = text[1:-1].strip()
    if not body:
        return [] if text[0] == "[" else {}
    parts = [p.strip() for p in body.split(",")]
    for p in parts:
        if any(c in p for c in "[]{}"):
            raise Refused(f"line {lineno}: nested flow collections are not part "
                          f"of the subset plugin/host/scenario.py reads; use "
                          f"indentation")
    if text[0] == "[":
        return [_scalar(p, lineno) for p in parts]
    out = {}
    for p in parts:
        if ":" not in p:
            raise Refused(f"line {lineno}: `{p}` is not a key: value in a flow map")
        k, v = p.split(":", 1)
        out[k.strip()] = _scalar(v, lineno)
    return out


def _value(text, lineno):
    t = text.strip()
    if (t.startswith("[") and t.endswith("]")) or (t.startswith("{") and t.endswith("}")):
        return _flow(t, lineno)
    return _scalar(t, lineno)


def _lines(text):
    out = []
    for n, raw in enumerate(text.splitlines(), 1):
        if "\t" in raw[:len(raw) - len(raw.lstrip())]:
            raise Refused(f"line {n}: a tab in the indentation. YAML forbids it "
                          f"and this reader will not guess how wide it is.")
        body = _strip_comment(raw)
        if body.strip():
            out.append((len(body) - len(body.lstrip()), body.strip(), n))
    return out


def _block(lines, i, indent):
    """Everything at `indent` or deeper, starting at lines[i]. Returns
    (value, next index)."""
    if lines[i][1].startswith("- "):
        return _seq(lines, i, indent)
    return _map(lines, i, indent)


def _seq(lines, i, indent):
    out = []
    while i < len(lines) and lines[i][0] == indent and lines[i][1].startswith("- "):
        col, body, lineno = lines[i]
        item = body[2:].strip()
        i += 1
        if ":" in item and not item.startswith(("[", "{", '"', "'")):
            # A map whose first key is on the dash's own line. Everything that
            # belongs to it is indented past the dash.
            inner = [(col + 2, item, lineno)]
            while i < len(lines) and lines[i][0] > col:
                inner.append(lines[i])
                i += 1
            v, _ = _map(inner, 0, col + 2)
            out.append(v)
        elif item:
            out.append(_value(item, lineno))
        else:
            if i < len(lines) and lines[i][0] > col:
                v, i = _block(lines, i, lines[i][0])
                out.append(v)
            else:
                out.append(None)
    return out, i


def _map(lines, i, indent):
    out = {}
    while i < len(lines) and lines[i][0] == indent:
        col, body, lineno = lines[i]
        if body.startswith("- "):
            break
        if ":" not in body:
            raise Refused(f"line {lineno}: `{body}` is not a key: value")
        key, rest = body.split(":", 1)
        key, rest = key.strip(), rest.strip()
        i += 1
        if rest:
            out[key] = _value(rest, lineno)
            continue
        if i < len(lines) and lines[i][0] > col:
            out[key], i = _block(lines, i, lines[i][0])
        elif i < len(lines) and lines[i][0] == col and lines[i][1].startswith("- "):
            out[key], i = _seq(lines, i, col)
        else:
            out[key] = None
    return out, i


def read_document(path):
    text = Path(path).read_text()
    lines = _lines(text)
    if not lines:
        raise Refused(f"{path} is empty")
    value, i = _block(lines, 0, lines[0][0])
    if i != len(lines):
        raise Refused(f"line {lines[i][2]}: `{lines[i][1]}` is indented "
                      f"differently from the block it belongs to")
    if "like" in value:   # the other scenario's panel, time, wifi and images, under this one's own
        base = read_document(Path(path).parent / value.pop("like"))
        value = {**{key: base[key] for key in ("panel", "time", "wifi", "images") if key in base}, **value}
    return value


# --------------------------------------------------------------------------
# the scenario
# --------------------------------------------------------------------------

# `dispatched` and `display` are the two the timeout scenario needed and the
# vocabulary could not say, and the first of them is the interesting one.
#
# `verb` was already here and looks like it answers the question. It does not:
# it is the verb the widget under the finger *carried*, read out of the
# document at the moment of the press, and a panel that swallows a touch and a
# panel that delivers it produce the same widget with the same verb on it. What
# a scenario has to be able to assert about waking a sleeping panel is that
# nothing was dispatched - a claim about what the panel did, not about what was
# under the finger, and one no screenshot and no tree dump can make.
#
# So the panel says it: main.c prints `@@VERB` for every verb it routes, which
# is the one place they all pass through, and this reads them out of the
# stream the way `open` is read out of `@@OPEN`. `dispatched: []` is then a
# real assertion that a thing did not happen, and it fails loudly with the
# verb that did.
KNOWN_EXPECT = {"image", "open", "at_home", "present", "absent", "text",
                "min_nodes", "follows", "ota", "hit", "ring", "verb", "uicheck",
                "dispatched", "display", "scrolled", "resident", "flushes", "flushes_at_least",
                "theme", "bg", "rotation", "stored_rotation", "setup_line", "light_level", "announces_brightness", "light_drive",
                "document_room", "above_bar", "channel", "unmoved"}
KNOWN_STEP = {"name", "do", "target", "taps", "ms", "after_ms", "hold_ms",
              "x", "y", "dx", "dy", "across", "line", "expect", "doc", "state", "serves"}
NET_TARGETS = ("wifi-up", "wifi-down", "server-up", "server-down")
OTA_STATES = {1: "pending_verify", 3: "invalid"}   # esp_ota_img_states_t; any other value reads as valid
# boards/README.md's role sets (tools/test_boards.py holds the two equal), in the order the keys are declared. @req HW-42
KEY_ROLE_SETS = [("scan",), ("step", "act"), ("prev", "next", "act"), ("prev", "next", "act", "back"),
                 ("up", "down", "left", "right", "act"), ("up", "down", "left", "right", "act", "back"),
                 ("system",)]
KNOB_KEY_ROLE_SETS = [(), ("act",), ("act", "back")]   # beside `panel: knob:`, the setup line's knob=
KEY_ROLES = {r for s in KEY_ROLE_SETS for r in s}
TURN = re.compile(r"turn[+-][1-9][0-9]?")


def _check_action(st, n, path):
    _check_serves(st, n, path)
    if st.get("do") not in ("tap", "drag", "scroll_to", "key", "wait", "shot", "console", "doc", "sntp", "net", "send"):
        raise Refused(f"{path}: step {n} ({st.get('name')}) does `{st.get('do')}`; a step taps, drags, scrolls to a widget, "
                      f"presses a key, types a console line, shows a document, has the time server answer, moves the network or the server, "
                      f"sends the server's screen, waits or shoots")
    if st.get("do") == "net" and st.get("target") not in NET_TARGETS:
        raise Refused(f"{path}: step {n} ({st.get('name')}): a `net` step's target is one of {', '.join(NET_TARGETS)}")
    if (st.get("do") == "console") != bool(st.get("line")):
        raise Refused(f"{path}: step {n} ({st.get('name')}): a `console` step sends one "
                      f"`line:`, and only a console step has one")
    if st.get("do") in ("doc", "send") and not Path(st.get("doc") or "").is_file():
        raise Refused(f"{path}: step {n} ({st.get('name')}) shows `doc: {st.get('doc')}`, which is not a file")
    if st.get("do") == "key" and st.get("target") not in KEY_ROLES and not TURN.fullmatch(str(st.get("target"))):
        raise Refused(f"{path}: step {n} ({st.get('name')}) presses "
                      f"`{st.get('target')}`; a key step's target is a role of "
                      f"the board's `keys` ({', '.join(sorted(KEY_ROLES))}), or turn+N, turn-N of its `knob`; HW-42)")


def _check_serves(step, index, path):
    """A step's `serves: {stable|dev: same|other-app}` is one channel and what its manifest names (OTA-18)."""
    serves = step.get("serves")
    if serves is not None and (not isinstance(serves, dict) or len(serves) != 1 or list(serves)[0] not in ("stable", "dev")
                               or list(serves.values())[0] not in ("same", "other-app")):
        raise Refused(f"{path}: step {index} ({step.get('name')}) `serves:` is {{stable|dev: same|other-app}}, one channel")


def _check_keys(scn, path):
    """`panel: keys:` is {role: gpio} in one of the role sets, and every key step presses one of them."""
    keys = (scn.get("panel") or {}).get("keys") or {}
    knob = (scn.get("panel") or {}).get("knob")
    if knob is not None and not (isinstance(knob, list) and len(knob) == 3 and all(type(value) is int for value in knob)):
        raise Refused(f"{path}: `panel: knob:` is [a, b, changes per click], as the setup line's knob=")
    if keys and (not isinstance(keys, dict) or tuple(keys) not in (KNOB_KEY_ROLE_SETS if knob else KEY_ROLE_SETS)
                 or not all(type(g) is int and 0 <= g <= 48 for g in keys.values())):
        raise Refused(f"{path}: `panel: keys:` is {{role: gpio, ...}} in one of the role sets {KEY_ROLE_SETS}")
    for n, st in enumerate(scn.get("steps") or []):
        if st.get("do") == "key" and knob and TURN.fullmatch(str(st.get("target"))):
            continue
        if st.get("do") == "key" and st.get("target") not in keys:
            raise Refused(f"{path}: step {n} ({st.get('name')}) presses `{st.get('target')}`, a key `panel: keys:` does not declare")


def check(scn, path):
    """Everything a scenario can get wrong that does not need a compiler.

    Deliberately before anything is built: a misspelled expectation that is
    discovered after a two-image compose is a misspelled expectation discovered
    two minutes late, and the whole argument for this tier is that the answer
    arrives while the person is still looking at it."""
    for key in ("scenario", "images", "steps"):
        if key not in scn:
            raise Refused(f"{path}: a scenario needs a `{key}:` block")
    boots = [im for im in scn["images"] if im.get("boots")]
    if len(boots) != 1:
        raise Refused(f"{path}: exactly one image carries `boots: true` - the "
                      f"one this panel is running when the scenario starts; "
                      f"{len(boots)} do")
    for im in scn["images"]:
        if not im.get("set"):
            raise Refused(f"{path}: image `{im.get('name')}` names no set")
    for n, st in enumerate(scn["steps"]):
        unknown = set(st) - KNOWN_STEP
        if unknown:
            raise Refused(f"{path}: step {n} ({st.get('name')}) has "
                          f"{', '.join(sorted(unknown))}, which no step means. "
                          f"Steps take: {', '.join(sorted(KNOWN_STEP))}")
        _check_action(st, n, path)
        if st.get("do") == "scroll_to":
            if not st.get("target"):
                raise Refused(f"{path}: step {n} ({st.get('name')}) scrolls to "
                              f"nothing - `scroll_to` names the widget to put "
                              f"on the glass, and that is all it takes")
            # The whole point, enforced rather than described: a distance on
            # this step would be the magic number back with an extra step
            # around it, and a scenario carrying one would be indistinguishable
            # from the drag it replaced.
            extra = [k for k in ("x", "y", "dx", "dy") if st.get(k) is not None]
            if extra:
                raise Refused(
                    f"{path}: step {n} ({st.get('name')}) gives "
                    f"{', '.join(extra)} to a `scroll_to`, which takes a "
                    f"`target:` and nothing else. A pixel distance is what "
                    f"this step exists to remove - if the distance is the "
                    f"point, the step is a `drag`.")
        if st.get("do") == "drag":
            if not (st.get("dx") or st.get("dy")):
                raise Refused(f"{path}: step {n} ({st.get('name')}) drags "
                              f"nowhere - a drag needs `dx:` or `dy:`, in "
                              f"document pixels")
            if not st.get("target") and (st.get("x") is None or
                                         st.get("y") is None):
                raise Refused(f"{path}: step {n} ({st.get('name')}) drags "
                              f"from nowhere - name a `target:` or give both "
                              f"`x:` and `y:`")
        unknown = set(st.get("expect") or {}) - KNOWN_EXPECT
        if unknown:
            raise Refused(
                f"{path}: step {n} ({st.get('name')}) expects "
                f"{', '.join(sorted(unknown))}, which nothing checks. An "
                f"expectation this runner does not know is an assertion that "
                f"silently passes, which is worse than not writing it. "
                f"Known: {', '.join(sorted(KNOWN_EXPECT))}")


# --------------------------------------------------------------------------
# reading what the driver said
# --------------------------------------------------------------------------

def segment(stdout):
    """The driver's stream, cut into one record per step.

    @@OPEN comes from plug.c and is printed the moment the runtime hands the
    screen over, so `open` is read out of the stream rather than out of an
    accessor nobody would have added except for this. That is the difference
    between observing the product and instrumenting it."""
    steps, cur, last_open, panel, widgets, flushes = [], None, None, None, [], 0
    verbs = []

    def flush():
        if cur is not None:
            cur["open"] = cur["open_at_step"]
            cur["panel"] = panel
            cur["widgets"] = widgets
            steps.append(cur)

    for line in stdout.splitlines():
        if line.startswith("@@OPEN "):
            last_open = json.loads(line[7:])["id"]
        elif line.startswith("@@VERB "):
            verbs.append(json.loads(line[7:])["v"])
        elif line.startswith("@@STEP "):
            flush()
            cur = json.loads(line[7:])
            cur["flushed"], flushes = cur["flushes"] - flushes, cur["flushes"]
            cur["open_at_step"] = last_open
            # Everything the panel dispatched since the last step's record.
            # The driver prints a step's record *after* performing it, so
            # these lines arrive before the @@STEP they belong to - the same
            # ordering @@OPEN has, for the same reason.
            cur["verbs"] = verbs
            verbs = []
            panel, widgets = None, []
        elif line.startswith("@@PANEL ") and cur is not None:
            panel = json.loads(line[8:])
            panel["classes"] = [c for c in panel["classes"].split(",") if c]
        elif line.startswith("@@W ") and cur is not None:
            widgets.append(json.loads(line[4:]))
    flush()
    return steps


def handover(stdout):
    for line in stdout.splitlines():
        if line.startswith("@@HANDOVER "):
            return json.loads(line[11:])
    return None


# --------------------------------------------------------------------------
# the judge
# --------------------------------------------------------------------------

def visible(widgets):
    """The widgets a person can actually see, out of the ordered dump.

    `hidden` is a property of one widget and not of its children, so a
    container that has been hidden - which is how the settings sheet closes,
    and how anything on the top layer goes away without being deleted - leaves
    a subtree in the dump that no eye can reach. Reading the flag alone made
    `present:` and `absent:` mean "is in the tree", which is not what anybody
    writing a scenario means by them, and made a step that asserts a sheet
    closed unwritable.

    The dump is depth-first with a depth on every row, so hiding a subtree is
    "skip every row deeper than the hidden one until the depth comes back" -
    no tree to rebuild, and it resets by itself at the start of each layer."""
    out, hide_at = [], None
    for w in widgets:
        if hide_at is not None:
            if w["depth"] > hide_at:
                continue
            hide_at = None
        if w.get("hidden"):
            hide_at = w["depth"]
            continue
        out.append(w)
    return out


def paper(step, want):
    """@req UI-97: how often the panel redrew during the step, and on what paper."""
    bad, theme = [], (step["panel"] or {}).get("theme")
    if "flushes" in want and step["flushed"] > want["flushes"]:
        bad.append(f"flushes during this step: at most {want['flushes']}, got {step['flushed']}")
    if "flushes_at_least" in want and step["flushed"] < want["flushes_at_least"]:
        bad.append(f"flushes during this step: at least {want['flushes_at_least']}, got {step['flushed']}")
    if "theme" in want and theme != want["theme"]:
        bad.append(f"the theme: expected {want['theme']!r}, got {theme!r}")
    if "bg" in want and step["bg"] != want["bg"]:
        bad.append(f"the bg token: expected {want['bg']!r}, got {step['bg']!r}")
    return bad


def _grade_scrolled(step, want):
    """The sentence for a stroke that scrolled otherwise than `scrolled:` says, or nothing."""
    if "scrolled" not in want:
        return []
    got = step.get("scrolled") or ""
    wanted = want["scrolled"] or ""
    if got == wanted:
        return []
    if not wanted:
        return [f"the stroke scrolled {got!r}, and this step "
                f"expects it to scroll nothing - either it moved "
                f"less than the scroll threshold and is still a "
                f"tap, or a layer above the scroll (a system "
                f"gesture, or waking the panel) should have taken "
                f"it first. lumilang/TOUCH.md rule 23."]
    return [f"the stroke scrolled {got or 'nothing'!r}, not "
            f"{wanted!r} - LVGL converts a press into a scroll "
            f"only when a scrollable view under it can "
            f"actually move"]


def _unmet(what, got, expected):
    return f"{what}: expected {expected!r}, got {got!r}"


def _grade_followed(step, want):
    """The sentences for what the panel follows (`follows`, the stored `channel`) and what its OTA doubles did (`ota`)."""
    bad = []
    if "follows" in want and not (step["follow"].endswith(want["follows"]) if want["follows"] else step["follow"] == ""):
        bad.append(_unmet("the channel this panel follows", step["follow"], want["follows"]))
    if "channel" in want and step.get("channel") != want["channel"]:   # @req OTA-18
        bad.append(_unmet("the update channel stored", step.get("channel"), want["channel"]))
    for key, value in (want.get("ota") or {}).items():
        got = OTA_STATES.get(step["ota_state"], "valid") if key == "state" else step.get(f"ota_{key}", step.get(key))
        if got != value:
            bad.append(_unmet("the slot state" if key == "state" else f"the OTA doubles' {key}", got, value))
    return bad


def turned(step, want):
    """@req UI-115: the turn the glass is in, the turn storage holds, and what the setup line made from storage says."""
    got = {"rotation": step.get("rotation"), "stored_rotation": step.get("stored_rotation"),
           "setup_line": step.get("setup_rot")}
    return [f"{key}: expected {want[key]!r}, got {got[key]!r}" for key in got
            if key in want and str(got[key]).removeprefix("rot=") != str(want[key])]


# What luminode_mem() keeps free where documents live (lumilang/include/luminode.h): a build that would cut into it is refused.
LUMINODE_HEAP_RESERVE = int(re.search(r"#define LUMINODE_HEAP_RESERVE (\d+)u",
                                   (ROOT / "lumilang" / "include" / "luminode.h").read_text()).group(1))


def document_room(board):
    """@req CAP-6: (bytes, what they are) luminode_mem() draws documents from on `board`: its PSRAM (lumilang_port_esp.c
    caps_of), else an upper bound in internal RAM, its image's free DRAM at link time (tools/imagebudget.py's dram_free
    in benchmarks/image-budget.json) less its draw buffers (panel_display.c NO_PSRAM_DRAW_BUFFER_BYTES)."""
    text = (ROOT / "boards" / f"{board}.yml").read_text()
    found = re.search(r"^\s*psram_mb:\s*(\d+)", text, re.M)
    if found and int(found[1]):
        return int(found[1]) << 20, f"{board}'s PSRAM"
    image = re.search(r"^\s*image_class:\s*(\S+)", text, re.M)
    free = json.loads((ROOT / "benchmarks" / "image-budget.json").read_text())["figures"].get(f"{image[1]}/dram_free") if image else None
    if not free:
        raise Refused(f"boards/{board}.yml states no PSRAM and its image's free DRAM is not recorded (imagebudget dram_free)")
    buffers = int(re.search(r"#define NO_PSRAM_DRAW_BUFFER_BYTES (\d+)", (ROOT / "panel" / "main" / "panel_display.c").read_text())[1])
    return free[0] - buffers, (f"{board}'s UPPER BOUND, {image[1]}'s {free[0]} B of free DRAM at link time less {buffers} B of "
                               "draw buffers (Wi-Fi, LwIP, MQTT and task stacks take more after boot; this host's heap is "
                               "64-bit, where records take more bytes than on the chip, so the check is conservative)")


def roomed(step, want):
    """@req CAP-6: records live in the heap luminode_mem() draws on, not LVGL's pool: none refused, and the most LumiLang's own
    blocks held during the step (host_scenario.c's cmp_heap account, as the RAM census counts) fits each named board's
    room with the reserve kept."""
    bad = [f"{step['heap_refused']} allocation(s) refused where documents live; a build that met one is refused whole"]\
        if "document_room" in want and step.get("heap_refused") else []
    boards = want.get("document_room", [])
    for board in [boards] if isinstance(boards, str) else boards:
        room, what = document_room(board)
        print(f"     LumiLang's heap {step['heap_live']} B held, at most {step['heap_peak']} B during the step, "
              f"{step.get('heap_refused')} refused; {what}: {room} B less the {LUMINODE_HEAP_RESERVE} B reserve")
        if step["heap_peak"] + LUMINODE_HEAP_RESERVE > room:
            bad.append(f"LumiLang's heap reached {step['heap_peak']} B, more than {what}: {room} B for documents less the "
                       f"{LUMINODE_HEAP_RESERVE} B reserve")
    return bad


def lit(step, want):
    """@req UI-120 @req HW-198: the level the backlight was last told to show, and whether the announce says the panel dims."""
    bad = [f"the backlight level: expected {want['light_level']!r}, got {step.get('light_level')!r}"] \
        if "light_level" in want and step.get("light_level") != want["light_level"] else []
    for key in ("announces_brightness", "light_drive"):
        bad += [f"{key}: expected {want[key]!r}, got {step.get(key)!r}"] if key in want and step.get(key) != want[key] else []
    return bad


def cleared(step, want):
    """@req UI-22: each node named lies wholly above the navigation bar, the dump's `bar` (none: the whole glass)."""
    panel = step["document"]["panel"]
    top = panel["h"] - panel.get("bar", 0)
    boxes = {widget["name"]: widget for widget in visible(step["widgets"]) if widget["name"]}
    bad = []
    for wanted in want.get("above_bar") or []:
        box = boxes.get(wanted)
        if not box:
            bad.append(f"{wanted!r} is not on the screen, so it is above no bar")
        elif box["y"] + box["h"] > top:
            bad.append(f"{wanted!r} reaches y {box['y'] + box['h']}, under the navigation bar from y {top}")
    return bad


def unmoved(name, seen, want, boxes):
    """@req HA-2: each node named has the box (x, y, w, h) it had at the earlier step named, so nothing scrolled it."""
    boxes[name] = {widget["name"]: tuple(widget[side] for side in ("x", "y", "w", "h")) for widget in seen if widget["name"]}
    bad = []
    for node, since in (want.get("unmoved") or {}).items():
        before, now = boxes.get(since, {}).get(node), boxes[name].get(node)
        if before is None or now != before:
            bad.append(f"{node!r} moved since {since}: its box (x, y, w, h) was {before}, is {now}")
    return bad


def grade(step, want, ctx):
    """One step against its `expect`. Returns a list of sentences, each of
    which is a reason this run is not green."""
    seen = visible(step["widgets"])
    bad = unmoved(step["name"], seen, want, ctx.setdefault("boxes", {}))
    names = {w["name"] for w in seen if w["name"]}
    on_screen = [w for w in seen if w["layer"] == "screen"]

    # `resident:` is `present:` with the eye taken out of it: the widget is in
    # the tree, whether or not anything can see it. It exists for one thing
    # `present:`/`absent:` structurally cannot say, and CAP-1's pool floor
    # turns on it - the settings sheet closes by being hidden, so a pool small
    # enough that `budget_check()` evicts the sheet under ordinary use looks
    # exactly like a pool that merely closed it, and a sweep down the pool
    # sizes reported no unmet expectation at every size where the eviction
    # was firing on every app open. @req CAP-1
    resident = {w["name"] for w in step["widgets"] if w["name"]}

    def say(what, got, expected):
        bad.append(f"{what}: expected {expected!r}, got {got!r}")

    if "image" in want:
        got = ctx["set_names"].get(step["set"], step["set"])
        if got != want["image"]:
            say("the image running", got, want["image"])
    if "open" in want and step["open"] != want["open"]:
        say("the app holding the screen", step["open"], want["open"])
    if "at_home" in want and bool(step["at_home"]) != bool(want["at_home"]):
        say("plug_at_home()", step["at_home"], want["at_home"])
    if "hit" in want and step["hit"] != want["hit"]:
        bad.append(f"the tap at ({step['x']},{step['y']}) reached "
                   f"{step['hit'] or 'nothing'!r}, not {want['hit']!r} - the "
                   f"coordinate is the centre of {step['target']!r}, so "
                   f"something is on top of it or it is not where it was drawn")
    if "ring" in want:
        got = [w.get("ring") for w in step["widgets"] if "focused" in (w.get("state") or [])]
        if got != [want["ring"]]:
            say("the focus ring width in px", got, [want["ring"]])
    if "verb" in want and step["verb"] != want["verb"]:
        say("the verb the widget carried", step["verb"], want["verb"])
    bad += _grade_scrolled(step, want)
    bad += paper(step, want) + turned(step, want) + lit(step, want) + roomed(step, want) + cleared(step, want)
    if "display" in want and step.get("display") != want["display"]:
        say("what the panel is doing", step.get("display"), want["display"])
    if "dispatched" in want:
        got = step.get("verbs") or []
        wanted = want["dispatched"]
        wanted = [] if wanted is None else (
            wanted if isinstance(wanted, list) else [wanted])
        wanted = [str(v) for v in wanted]
        if got != wanted:
            if not wanted:
                # The assertion this vocabulary was extended for, so it says
                # what it means rather than printing two lists.
                bad.append(f"the panel dispatched {', '.join(got)} and this "
                           f"step expects it to dispatch nothing at all - a "
                           f"touch reached something it should not have")
            else:
                say("the verbs the panel dispatched", got, wanted)
    for wanted in want.get("present") or []:
        if wanted not in names:
            bad.append(f"{wanted!r} is not on the screen")
    for wanted in want.get("absent") or []:
        if wanted in names:
            bad.append(f"{wanted!r} is still on the screen")
    for wanted in want.get("resident") or []:
        if wanted not in resident:
            bad.append(f"{wanted!r} is not in the tree at all - it was never "
                       f"built, or something tore it down. A widget a person "
                       f"cannot see is still resident; this is the assertion "
                       f"that it has not been evicted (CAP-1)")
    for node, text in (want.get("text") or {}).items():
        got = [w["text"] for w in seen if w["name"] == node]
        if not got:
            bad.append(f"{node!r} is not on the screen, so it has no text")
        elif got[0] != str(text):
            say(f"the text of {node}", got[0], str(text))
    if "min_nodes" in want and len(on_screen) < want["min_nodes"]:
        bad.append(f"the screen holds {len(on_screen)} widget(s), fewer than "
                   f"the {want['min_nodes']} this step says it must - which is "
                   f"what a blank panel looks like from here (DEV-9)")
    bad += _grade_followed(step, want)
    # uicheck runs and prints on every step; `uicheck:` is a ceiling, not a boolean: every
    # screen has an error today, and a ceiling fails a regression but lets an improvement through.
    allow = want.get("uicheck")
    found = uicheck.run(uicheck.load(step["document"]),
                        manifest=step["document"]["manifest"])
    errs = uicheck.errors(found)
    step["uicheck"] = errs
    if allow is not None:
        allow = 0 if allow is True else int(allow)
        if len(errs) > allow:
            bad.append(f"uicheck: {len(errs)} error(s), and this step allows "
                       f"{allow}")
            bad += [f"  {f}" for f in errs]
    return bad


# --------------------------------------------------------------------------
# running it
# --------------------------------------------------------------------------

def _doc_fields(st):
    """A `doc` step shows a LumiLang document file on the screen with its state, given inline or as the path of a JSON file."""
    if st["do"] not in ("doc", "send"):
        return {}
    state = st.get("state") or {}
    return {"doc": Path(st["doc"]).read_text(), "state": Path(state).read_text() if isinstance(state, str) else json.dumps(state)}


def panel_density(document):
    """Device pixels per document pixel: 2 is the Android app's libpanel2x.so (DEV-19), sizes and strokes stay document pixels."""
    density = (document.get("panel") or {}).get("density", 1)
    if density not in (1, 2):
        raise Refused(f"panel density {density}: a panel is 1 or 2 device pixels per document pixel")
    return density


def _panel_doc(panel):
    """The panel a run starts as: its size, shape, nav, keys with their roles, touch, dpi and density."""
    keys = panel.get("keys") or {}
    return {"size": panel.get("size", "320x240"), "shape": panel.get("shape", "rect"), "density": panel.get("density", 1),
            "nav": panel.get("nav", "gesture"), "keys": list(keys.values()), "key_roles": list(keys), "knob": panel.get("knob"),
            "touch": panel.get("touch", True), "dpi": panel.get("dpi", 0),
            "language": panel.get("language", "en"), "dimmable": panel.get("dimmable", False), "backlight": panel.get("backlight")}


def published(images, by_channel, current, follow):
    """The image the store's manifest names while `current` runs: another channel's until the panel follows its own,
    then its own, or none when it says `origin: dark` (OTA-4)."""
    image = images[current]
    if follow and by_channel.get(image.get("store_id")) == current:
        return None if image.get("origin") == "dark" else image
    other = [name for name in by_channel.values() if name != current]
    return images[other[0]] if other else None


def built_broker(image):
    """Whether the image carries the host's build broker: `broker: build` (the default) or `none`, as a release image."""
    if image.get("broker", "build") not in ("build", "none"):
        raise Refused(f"image `{image.get('name')}` has `broker: {image.get('broker')}`; it takes `build` or `none`")
    return image.get("broker", "build") == "build"


def build_images(harness, document):
    """({name: image}, objects compiled): every image `document` can be running, composed and compiled."""
    # Every image the scenario can be running, composed before the first frame.
    # A set the device would refuse is refused here too, by the firmware's own
    # resolver, and a scenario whose second image does not compose is a
    # scenario that fails in seconds rather than four steps in.
    images, built_total = {}, 0
    for image in document["images"]:
        name = image["name"]
        ids = list(image["set"])
        exe, build_s, built, res = harness.build_os(
            ids, "scn-" + name, driver="host_scenario.c", density=panel_density(document),
            ctrl=image.get("ctrl", "fake"), broker=built_broker(image))
        sid = plugc.set_id(res, plugc.DEFAULT_TARGET)
        # `build:` puts OTA-5's build after the set - `dev` is the one that
        # holds. Absent, the version is the older base+set form, which
        # follows, so every scenario written before the build existed still
        # installs.
        version = f"{image.get('version', '0.1.0')}+{sid}"
        if image.get("build"):
            version += f".{image['build']}"
        images[name] = dict(image, exe=exe, set_id=sid, ids=ids, version=version)
        built_total += built
        print(f"image {name}: {'+'.join(ids)} -> set {sid}, "
              f"build {build_s:.2f}s ({built} compiled)")
    return images, built_total


def run(harness, path, out_directory, build_only=False):
    """Run the scenario at `path` into `out_directory`; with `build_only`, compile its images and run nothing."""
    t0 = time.time()
    scn = read_document(path)
    check(scn, path)
    if build_only:
        build_images(harness, scn)
        return 0
    _check_keys(scn, path)
    out = Path(out_directory)
    out.mkdir(parents=True, exist_ok=True)
    for stale in list(out.glob("*.png")) + list(out.glob("*.json")):
        stale.unlink()

    panel = scn.get("panel") or {}
    timing = scn.get("time") or {}
    wifi = scn.get("wifi") or {}
    store = scn.get("store") or {}

    images, built_total = build_images(harness, scn)

    set_names = {im["set_id"]: name for name, im in images.items()}
    catalogue = json.dumps({"sets": store.get("catalogue") or []})

    # Which image each channel would install. plugin_manager.c builds a row's
    # channel out of cap_store_origin() and the row's id, so `store_id` is the
    # only thing a scenario has to state - and the image the panel restarts
    # into is chosen by the URL the tap wrote, not by this runner deciding.
    by_channel = {im["store_id"]: name for name, im in images.items()
                  if im.get("store_id")}

    steps = scn["steps"]
    todo, index, records = list(steps), 0, []
    current = [name for name, im in images.items() if im.get("boots")][0]
    follow, probation, run_seconds = store.get("pin", ""), False, 0.0

    while todo:
        im = images[current]
        # What the store publishes on the *other* channel, in the shape
        # panel_ota.c already fetches every hour. The version is the set id
        # PLG-5 puts in the app version string, which is what makes "is this
        # newer" a question the panel can answer about a set rather than about
        # a build.
        publish = published(images, by_channel, current, follow)
        run_doc = {
            **_panel_doc(panel),
            "tick_ms": timing.get("tick", 33),
            "settle_ms": timing.get("settle", 3000),
            "watchdog_s": timing.get("watchdog", 60),
            "version": im["version"],
            "project": "panel",
            "wifi": {"join": bool(wifi.get("join")),
                     "creds": wifi.get("creds", True),
                     "ssid": wifi.get("ssid", "workshop"), "address": wifi.get("address", True), "paired": bool(wifi.get("paired"))},
            "nvs": [["ota", "url", follow]] if follow else [],
            "ota": {"probation": probation},
            "catalogue": catalogue,
            "steps": [{"i": index + n, "name": s["name"],
                       "file": f"{index + n:02d}-{s['name']}",
                       "do": s["do"],
                       "target": s.get("target", ""),
                       "line": s.get("line", ""),
                       "taps": s.get("taps") or [],
                       "ms": s.get("ms", 1000),
                       "x": s.get("x", -1), "y": s.get("y", -1),
                       "dx": s.get("dx", 0), "across": s.get("across", 50),
                       "dy": s.get("dy", 0),
                       "after_ms": s.get("after_ms", 500), "serves": s.get("serves", {}),
                       "hold_ms": s.get("hold_ms", 120), **_doc_fields(s)}
                      for n, s in enumerate(todo)],
        }
        if publish:
            run_doc["publish_set"] = publish["store_id"]
            run_doc["publish_manifest"] = json.dumps(
                {"version": publish["version"], "url": "panel-ota-esp32s3.bin",
                 "app": "panel"})
        runfile = out / f"run-{current}.json"
        runfile.write_text(json.dumps(run_doc, indent=2) + "\n")

        t1 = time.time()
        r = subprocess.run([str(im["exe"]), "--run", str(runfile),
                            "--out", str(out)],
                           capture_output=True, text=True)
        run_seconds += time.time() - t1
        sys.stderr.write(r.stderr)
        got = segment(r.stdout)
        if r.returncode and not got:
            raise Refused(f"image {current} did not run:\n{r.stdout[-2000:]}")

        for n, rec in enumerate(got):
            rec["image"] = current
            records.append((todo[n], rec))
        index += len(got)
        hand = handover(r.stdout) or {}
        todo = todo[len(got):]
        if r.returncode:
            print(f"\nimage {current} stopped after {len(got)} step(s), "
                  f"exit {r.returncode}", file=sys.stderr)
            break
        if not todo:
            break

        # The restart. Nothing here decides to do it: the panel's own OTA watch
        # task installed an image and called esp_restart(), the driver stopped
        # at the step that happened on, and the channel in NVS is the one the
        # person's tap wrote. What this does is choose the image that channel
        # names - and refuse if the scenario does not have one, because a panel
        # that follows a channel nobody published is a panel that is simply
        # still running what it was running.
        if not hand.get("restarts"):
            raise Refused(
                f"image {current} ran out of steps to give: {len(todo)} left "
                f"and nothing restarted the panel. A scenario that continues "
                f"past an image has to get there by installing one.")
        follow = hand.get("follow", "")
        m = re.search(r"sets/([^/]+)/firmware\.json$", follow)
        if not m or m.group(1) not in by_channel:
            raise Refused(
                f"the panel is following {follow!r}, which is not a channel "
                f"any image in this scenario is published on. `store_id:` is "
                f"what says which.")
        current = by_channel[m.group(1)]
        probation = hand.get("ota_state") == 1
        print(f"restart: installed from {follow} -> image {current} "
              f"({'on probation' if probation else 'valid'})")

    # --------------------------------------------------------------- grading
    ctx = {"set_names": set_names}
    fails, shots = 0, 0
    print()
    for want_step, rec in records:
        # Whose claims travel with the screen. uicheck's app rules - the shape
        # it was drawn for, whether it is the home app - are questions about a
        # plugin, so the manifest is the manifest of whichever plugin is
        # holding the glass. An OS screen with no plugin behind it answers
        # harness.OS_MANIFEST instead, which is the same honest answer
        # harness.py's own `os --screen` gives.
        pid = rec["open"]
        mf = harness.OS_MANIFEST
        if pid and (harness.PLUGINS / pid / "plugin.json").exists():
            mf = json.loads((harness.PLUGINS / pid / "plugin.json").read_text())
            mf.pop("provenance", None)
        doc = {"panel": rec["panel"], "doc": rec["file"], "manifest": mf,
               "widgets": rec["widgets"]}
        rec["document"] = doc
        dump = out / f"{rec['file']}.json"
        dump.write_text(json.dumps(doc, indent=2) + "\n")
        shots += 1

        bad = grade(rec, want_step.get("expect") or {}, ctx)
        mark = "ok  " if not bad else "FAIL"
        print(f"{mark} {rec['file']:<22} {rec['do']:<5} "
              f"{(rec['target'] or '-'):<22} "
              f"{len(rec['widgets']):>3} nodes  "
              f"{len(rec.get('uicheck') or []):>2} uicheck  "
              f"{rec['ms'] / 1000:>6.1f}s virtual  {rec['image']}")
        for line in bad:
            print(f"       {line}")
        fails += len(bad)

    missed = [s["name"] for s, _ in zip(todo, todo)]
    if missed:
        print(f"\n{len(missed)} step(s) never ran: {', '.join(missed)}")
        fails += len(missed)

    print(f"\nscenario {scn['scenario']}: {shots} step(s), "
          f"{len(images)} image(s), {fails} unmet expectation(s), "
          f"{time.time() - t0:.1f}s wall clock "
          f"({run_seconds:.1f}s of it running the OS), "
          f"screens in {out}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import harness                                          # noqa: E402
    sys.exit(run(harness, sys.argv[1],
                 sys.argv[2] if len(sys.argv) > 2 else "scenario-out"))
