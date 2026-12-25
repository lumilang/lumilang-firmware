#!/usr/bin/env python3
# @req PLG-6
"""
Boots composed images in QEMU and asserts what is actually on the panel.

"It booted and did not crash" is the weak version of this test, and this repo
has already paid for that lesson: a parser that accepted nonsense and reported
success, a widget pool that truncated silently, an ACL that denied without
saying so. So each case here asserts three different kinds of thing, because
each catches what the others cannot:

  serial   the composition of the image — which plugins are in it, which
           started, and what set identifier the firmware thinks it is running
  widgets  the live LVGL tree, by name, including names that must NOT be there
  pixels   the framebuffer, read back through QMP, at coordinates, in colour

The pixel check is the one that matters most and it is the one that is easy to
skip. A widget can exist in the tree, report the right geometry, and still be
invisible — drawn in the background colour, behind something else, or clipped
to nothing. Only the framebuffer settles it.

This runs in the lab pod, not in CI: it needs QEMU and an X server. The host
tests next to it (test_boundaries.py, test_compose.py, test_doubles.c) are the
ones CI runs.

    python3 plugin/test/test_qemu.py            # every case
    python3 plugin/test/test_qemu.py clock      # one
"""

import json
import os
import re
import subprocess
import zlib
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
HOST = ROOT / "panel"
SHOTS = ROOT / "shots"
DISPLAY = ":97"

# RGB565 is what the panel actually stores, so an 8-bit theme colour comes back
# quantised. Comparing exactly would fail on every colour in the palette.
TOLERANCE = 10


def shipped_set():
    return next(x["plugins"] for x in json.load(open(ROOT / "plugin/store/store.json"))["sets"]
                if x["name"] == "shipped")


def plugin_count(ids):
    """What `@@SET ... "count"` reports: the set closed over its dependencies, as plugc composes it."""
    sys.path.insert(0, str(ROOT / "plugin"))
    import plugc
    return len(plugc.resolve_for_target(ids, plugc.DEFAULT_TARGET)["plugins"])


# Each case is one composed image. `absent` is as important as `widgets`: a
# panel showing a plugin that should not be on screen is the failure this
# architecture exists to prevent, and it looks exactly like success in a log.
CASES = {
    "clock": {
        "set": ["clock-face"],
        "serial": [r'"count":{count}\b', r'"id":"clock-face".*"started":true'],
        "widgets": ["clock_time", "clock_note"],
        "absent": ["sonos_title", "dlna_title"],
        # The document asks for the `bg` token, so the corners are the one
        # place on any panel whose colour is known without reading a layout.
        # #181008 is what `bg` resolves to: the default direction is
        # LUMILANG_DIRS[0], `hearth`. This case said #11161d and failed; the
        # three below did too, and #489 corrects them against a boot each,
        # below. This one is corrected here because `clockfaces` asserts the
        # same two corners, and a port claiming to draw the same screen as
        # this plugin is worth nothing if this plugin's case cannot run.
        "pixels": [(4, 4, "#181008"), (315, 235, "#181008")],
    },
    # The clock the shipped set actually carries. Four faces on one plugin,
    # and the boot has to reach the first of them: the tap target that owns
    # the whole body, the dial, and the centre column inside it - which only
    # exists because an arc hosts children (UI-26).
    #
    # NOT `time`, and that is the point rather than an omission: the emulator
    # has no time server, so a booted panel sits in CAP_TIME_WAITING and the
    # digits are hidden with the sentence in their place. Asserting on either
    # one would be asserting on whether this lab has a route to an NTP server.
    # The three below are there in every state.
    #
    # `clock_time` is clock-face's own label id and is absent, which is what
    # says the swap happened rather than that both clocks are in the image.
    # @req UI-24
    "clockfaces": {
        "set": ["clock-faces"],
        "serial": [r'"count":{count}\b', r'"id":"clock-faces".*"started":true'],
        "widgets": ["face", "sweep", "centre"],
        "absent": ["clock_time", "sonos_title"],
        "pixels": [(4, 4, "#11161d"), (315, 235, "#11161d")],
    },
    # The calculator with the members of store.json's `shipped` set (read at
    # run time, so a member added there is composed here), opened from its launcher tile.
    # A whole sum: `+` and `=` sit half below calc_keys' edge
    # here, and read "23" while `espsim click` tapped their hidden centre (#555).
    "ship": {
        "set": shipped_set(),
        "serial": [r'"count":{count}\b', r'"id":"calculator".*"started":true'],
        "widgets": ["home_title", "open_calculator"],
        "absent": ["calc_readout"],
        "pixels": [(4, 4, "#181008")],
        "then": [{
            "clicks": ["open_calculator", "k2", "kadd", "k3", "keq"],
            "widgets": ["calc_readout"],
            "absent": ["home_title"],
            "texts": {"calc_readout": "5"},
            "stacks": ["timer"],   # @req DEV-54: the timer task's stack, after a sum, within DEV-21's margin
        }],
    },

    "sonos": {
        "set": ["sonos-remote"],
        "serial": [r'"count":{count}\b', r'"id":"upnp-av".*"kind":"library"',
                   r'@@USES.*"cap":"upnp.av"'],
        "widgets": ["sonos_title", "btn_play", "sonos_vol"],
        "absent": ["dlna_title", "clock_time"],
        "pixels": [(4, 4, "#181008")],
    },
    "pair": {
        "set": ["sonos-remote", "dlna-renderer"],
        "serial": [r'"count":{count}\b', r'"id":"dlna-renderer".*"started":true'],
        # Both apps are in this image and both started. Only one owns the
        # screen, and the other must not have drawn anything into it.
        #
        # Which one that is, is decided by the generated table's order, which
        # is libraries first and then alphabetical — so dlna-renderer, not the
        # plugin named first on the command line. This assertion was written
        # the other way round and the test caught it; that "which app is the
        # home app" is currently an alphabetical accident is recorded as PLG-9
        # rather than papered over here.
        "widgets": ["dlna_title", "btn_stop"],
        "absent": ["sonos_title", "btn_play"],
        "pixels": [(4, 4, "#181008")],
        # Then open the next app and check the screen changed hands
        # completely, in both directions.
        "then": {
            "send": "NEXTAPP",
            "widgets": ["sonos_title", "btn_play"],
            "absent": ["dlna_title", "btn_stop"],
        },
    },
}




def sh(cmd, timeout=2400, env=None):
    return subprocess.run(["bash", "-lc", cmd], cwd=str(HOST), capture_output=True,
                          text=True, timeout=timeout,
                          env=dict(os.environ, SIM_PROJECT=str(HOST),
                                   SIM_DISPLAY=DISPLAY, **(env or {})))


def espsim(args, timeout=300):
    return sh(f"espsim {args}", timeout)


def compose(name, ids, link=None, env=None):
    """Build the set. `link` is a case's PLUG_LINK, and it is a per-case choice
    rather than the default because the OpenCores MAC is compiled in by it: a
    case with nothing to talk to would carry the driver, the netif and lwIP's
    DHCP client for no reason, and every case here but one has nothing to talk
    to. `env` layers further overrides (e.g. PANEL_MQTT_* gates) on top of
    whatever `link` already set, for a case that needs more than PLUG_LINK."""
    pre = f"PLUG_LINK={link} " if link else ""
    r = sh(f"{pre}python3 {ROOT}/plugin/plugc.py build {' '.join(ids)} --name {name}", env=env)
    if r.returncode != 0:
        return f"could not compose {name}: {r.stdout.strip()} {r.stderr.strip()}"
    return None


def boot():
    espsim("stop")
    r = espsim("start")
    if r.returncode != 0:
        return f"qemu would not start: {r.stdout} {r.stderr}"
    r = espsim("wait-boot --timeout 120")
    if r.returncode != 0:
        return f"never reached @@READY: {r.stdout} {r.stderr}"
    return None


def serial(settle=0):
    """The boot log, after waiting `settle` seconds for evidence that is
    produced after @@READY rather than during init().

    Every case but one asserts on lines printed while the plugins start, so
    the default is no wait at all and no case pays for another's. sleep(0) is
    a no-op, which is why this is a parameter rather than a branch."""
    time.sleep(settle)
    return espsim("logs -n 400").stdout


def tree():
    out = espsim("tree --json").stdout
    try:
        return json.loads(out[out.index("["):out.rindex("]") + 1])
    except (ValueError, IndexError):
        return []


def pixel_at(png, x, y):
    """One pixel out of a PNG, with no imaging library.

    tools/espsim.py writes these itself because Espressif's QEMU build ships
    without libpng; reading them back the same way keeps the test runnable
    wherever the harness is, which turned out to matter — the login shell in
    the lab pod resolves python3 to the IDF virtualenv, and Pillow is not in it.
    """
    data = png.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
    idat, w, h, depth, colour = b"", 0, 0, 0, 0
    i = 8
    while i < len(data):
        n = int.from_bytes(data[i:i + 4], "big")
        kind = data[i + 4:i + 8]
        body = data[i + 8:i + 8 + n]
        if kind == b"IHDR":
            w = int.from_bytes(body[0:4], "big")
            h = int.from_bytes(body[4:8], "big")
            depth, colour = body[8], body[9]
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
        i += 12 + n
    assert depth == 8 and colour == 2, f"expected 8-bit RGB, got depth {depth} type {colour}"
    raw = zlib.decompress(idat)
    stride = w * 3
    prev = bytearray(stride)
    for row in range(h):
        f = raw[row * (stride + 1)]
        line = bytearray(raw[row * (stride + 1) + 1:(row + 1) * (stride + 1)])
        for k in range(stride):
            a = line[k - 3] if k >= 3 else 0
            b = prev[k]
            c = prev[k - 3] if k >= 3 else 0
            if f == 1:
                line[k] = (line[k] + a) & 0xFF
            elif f == 2:
                line[k] = (line[k] + b) & 0xFF
            elif f == 3:
                line[k] = (line[k] + (a + b) // 2) & 0xFF
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[k] = (line[k] + pr) & 0xFF
        if row == y:
            return tuple(line[x * 3:x * 3 + 3])
        prev = line
    raise IndexError(f"row {y} is outside a {w}x{h} image")


def near(got, want_hex):
    want = tuple(int(want_hex[i:i + 2], 16) for i in (1, 3, 5))
    return all(abs(a - b) <= TOLERANCE for a, b in zip(got, want))


def spawn_helper(argv):
    """One helper process on the host side of slirp, from an argv list
    (`case["helper"]` or `case["reboot"]["helper"]`), or None.

    The guest reaches it at 10.0.2.2, which makes a case a real socket wait
    on a real peer rather than a timer the test controls."""
    if not argv:
        return None
    return subprocess.Popen([sys.executable, str(ROOT / argv[0])] + argv[1:],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)


def stop_helper(peer):
    if not peer:
        return
    peer.terminate()
    try:
        peer.wait(timeout=5)
    except subprocess.TimeoutExpired:
        peer.kill()
        peer.wait()


def check(name, case):
    fails = []
    t0 = time.time()
    return _check(name, case, fails, t0)


def _assert_screen(fails, name, log, serial_patterns, want_widgets, absent_widgets,
                    then_send=None):
    """The three checks a screen assertion always runs: serial, widgets
    present, widgets absent. `then_send` is the command just sent, if this is
    the post-`then` repeat of the same three checks - it only changes the
    wording of a failure, not what is checked."""
    prefix = f"after {then_send}, " if then_send else ""
    for pattern in serial_patterns:
        if not re.search(pattern, log):
            fails.append(f"{name}: {prefix}serial never matched /{pattern}/")

    names = {w.get("name") for w in tree()}
    for want in want_widgets:
        if want not in names:
            if then_send:
                fails.append(f"{name}: after {then_send}, no widget '{want}'")
            else:
                fails.append(f"{name}: no widget named '{want}' on screen")
    for gone in absent_widgets:
        if gone in names:
            if then_send:
                fails.append(f"{name}: after {then_send}, '{gone}' is still there")
            else:
                fails.append(f"{name}: '{gone}' is on screen and must not be")


def _assert_texts(fails, name, prefix, texts):
    """A widget's live text against what a case (or its `then` step) expects.
    `prefix` is empty for the initial screen and "after <label>, " for a
    `then` step - the same wording `_assert_screen` already uses for the
    same reason."""
    by_name = {w.get("name"): w.get("text", "") for w in tree()}
    for widget, want in texts.items():
        got = by_name.get(widget)
        if got != want:
            fails.append(f"{name}: {prefix}'{widget}' reads {got!r}, "
                         f"expected {want!r}")


def _check_then(name, then, fails, tag="next"):
    """The one interaction step a case may take after its initial screen is
    asserted: a sequence of taps by widget name (`clicks`) or a raw
    control-channel command (`send` - NEXTAPP, a module's own verb, not a
    widget tap at all), then the same three assertions `_check` already ran,
    against what changed.

    `clicks` re-reads the tree before every tap (espsim's own `click`), so a
    step that changes screen (opening an app from its home tile) is safe to
    follow with a tap on the new screen - unlike a coordinate computed once
    up front, which a scroll or screen change can invalidate. """
    clicks = then.get("clicks")
    if clicks:
        for widget in clicks:
            r = espsim(f"click {widget}")
            if r.returncode != 0:
                fails.append(f"{name}: click {widget!r} failed: "
                             f"{r.stdout.strip()} {r.stderr.strip()}")
        label = ",".join(clicks)
    else:
        r = espsim(f"send {then['send']}")
        if r.returncode != 0:
            fails.append(f"{name}: send {then['send']!r} failed: "
                         f"{r.stdout.strip()} {r.stderr.strip()}")
        label = then["send"]
    # `settle` here is the same idea as the case's own: the evidence a verb
    # produces arrives after the verb is acknowledged, and for a case whose
    # verb starts a wait, that is seconds later by construction.
    time.sleep(then.get("settle", 1.5))
    log = serial()
    # `absent` is optional where `widgets` is not: a step in a sequence is
    # usually asserting that one more thing appeared, and repeating the same
    # absent list on every step would be noise that goes stale.
    _assert_screen(fails, name, log, then.get("serial", []), then["widgets"],
                   then.get("absent", []), then_send=label)
    # Guarded, unlike _check's own top-level texts check: every other `then`
    # step in this file (pair) carries no `texts` at all, and this
    # would otherwise spend one more tree() round-trip to QEMU on each of
    # them for a loop that then does nothing.
    if then.get("texts"):
        _assert_texts(fails, name, f"after {label}, ", then["texts"])
    if then.get("stacks") or then.get("stacks_gone"):
        _assert_stacks(fails, name, label, then.get("stacks", []), then.get("stacks_gone", []))
    espsim(f"shot {SHOTS / ('plug-' + name + '-' + tag + '.png')}")


STACK_LINE = re.compile(r'input \(UI-90.*?(\{.*"stk":\{[^{}]*\}\})')


def _assert_stacks(fails, name, label, need, gone, wait=75):
    """@req DEV-54: the newest up/input line names every `need` stack within DEV-21's margin (tools/stackmargin.py) and no
    `gone` one. The line is printed when it changes and the health log runs every 30 s, so this waits for it."""
    sys.path.insert(0, str(ROOT / "tools"))
    import stackmargin
    deadline, last = time.time() + wait, None
    while time.time() < deadline:
        lines = STACK_LINE.findall(serial())
        last = json.loads(lines[-1])["stk"] if lines else None
        if last is not None and all(task in last for task in need) and not any(task in last for task in gone):
            break
        time.sleep(5)
    if last is None:
        fails.append(f"{name}: after {label}, no up/input line with stk in {wait} s")
        return
    for task in gone:
        if task in last:
            fails.append(f"{name}: after {label}, the {task} stack is still held: {last[task]}")
    lines, ok = stackmargin.verdict({task: tuple(mark) for task, mark in last.items()}, need)
    if not ok:
        fails.append(f"{name}: after {label}: " + "; ".join(x for x in lines if x.startswith("FAIL")))
    print(f"  {name} stacks after {label}: " + "; ".join(lines))


def _check_thens(name, then, fails):
    """A case's follow-up: one step, several, or none.

    A list is not a convenience. Some behaviour only exists after a previous
    verb has run - a catalogue probe needs the address `TVW OPEN` gave the
    module - and splitting those into separate cases would mean composing and
    booting the same image again for each step, minutes apiece, to check
    something the same boot already knows. A bare dict stays one step, so
    every case written before this reads unchanged. Each step tags its own
    screenshot so a later one cannot overwrite an earlier one's.
    """
    if not then:
        return
    for i, step in enumerate(then if isinstance(then, list) else [then]):
        _check_then(name, step, fails, "next" if i == 0 else f"next{i + 1}")



def _check(name, case, fails, t0):
    # One function owns the whole helper-process lifecycle, spawn to stop:
    # the reboot phase below swaps it for a second instance mid-check, so
    # splitting "who starts it" from "who stops it" across two functions
    # (as an earlier version of this did) left one of them stopping a peer
    # the other had already replaced.
    peer = spawn_helper(case.get("helper"))
    try:
        err = compose(name, case["set"], case.get("link"))
        if err:
            return [err], time.time() - t0
        built = time.time()

        err = boot()
        if err:
            return [err], time.time() - t0

        log = serial(case.get("settle", 0))
        want = [p.replace("{count}", str(plugin_count(case["set"]))) for p in case["serial"]]
        _assert_screen(fails, name, log, want, case["widgets"], case["absent"])

        _assert_texts(fails, name, "", case.get("texts", {}))

        SHOTS.mkdir(exist_ok=True)
        shot = SHOTS / f"plug-{name}.png"
        if espsim(f"shot {shot}").returncode != 0:
            fails.append(f"{name}: could not capture the framebuffer")
        else:
            for x, y, want in case["pixels"]:
                got = pixel_at(shot, x, y)
                if not near(got, want):
                    fails.append(f"{name}: pixel ({x},{y}) is "
                                 f"#{got[0]:02x}{got[1]:02x}{got[2]:02x}, expected {want}")

        _check_thens(name, case.get("then"), fails)

        reboot = case.get("reboot")
        if reboot:
            # A real cold boot, not a screen switch: `boot()` neither
            # recomposes nor recreates flash_image.bin, so whatever `keep`
            # wrote to NVS during `then` above is still there. This is the
            # only way to check that a value `keep` persisted actually
            # survives a reboot, not only a screen switch.
            stop_helper(peer)
            peer = spawn_helper(reboot["helper"])
            err = boot()
            if err:
                fails.append(f"{name}: reboot - {err}")
            else:
                espsim(f"send {reboot['send']}")
                log = serial(reboot.get("settle", 0))
                _assert_screen(fails, name, log, reboot["serial"],
                               reboot.get("widgets", []), reboot.get("absent", []),
                               then_send="reboot")

        return fails, (time.time() - t0, built - t0)
    finally:
        stop_helper(peer)


def main():
    known = list(CASES)
    want = sys.argv[1:] or known
    bad = 0
    for name in want:
        if name not in known:
            print(f"no such case: {name}; known: {', '.join(known)}")
            return 1
        fails, timing = check(name, CASES[name])
        total, build_s = timing if isinstance(timing, tuple) else (timing, 0)
        if fails:
            bad += 1
            print(f"{name}: FAIL ({total:.0f}s, {build_s:.0f}s of it compiling)")
            for f in fails:
                print(f"    {f}")
        else:
            print(f"{name}: ok ({total:.0f}s, {build_s:.0f}s of it compiling)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
