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


# Each case is one composed image. `absent` is as important as `widgets`: a
# panel showing a plugin that should not be on screen is the failure this
# architecture exists to prevent, and it looks exactly like success in a log.
CASES = {
    "clock": {
        "set": ["clock-face"],
        "serial": [r'"count":1', r'"id":"clock-face".*"started":true'],
        "widgets": ["clock_time", "clock_note"],
        "absent": ["sonos_title", "dlna_title"],
        # The document asks for the `bg` token, so the corners are the one
        # place on any panel whose colour is known without reading a layout.
        # #181008 is what `bg` resolves to: the default direction is
        # LUMILANG_DIRS[0], `hearth`. This case said #11161d and failed; the
        # three below still do, and #489 is correcting them against a boot
        # each. This one is corrected here because `clockwasm` asserts the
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
        "serial": [r'"count":1', r'"id":"clock-faces".*"started":true'],
        "widgets": ["face", "sweep", "centre"],
        "absent": ["clock_time", "sonos_title"],
        "pixels": [(4, 4, "#11161d"), (315, 235, "#11161d")],
    },
    # Phase 1 of the WebAssembly path, and its kill criterion. A module the
    # firmware did not compile has to load, run, and return a right answer;
    # then it has to give its memory back when it is closed, because if it does
    # not, a panel that opens and closes apps all day has a leak a wall-mounted
    # device will find within a week. Both numbers are printed rather than
    # asserted as a threshold — the point at this stage is to learn them.
    "wasm": {
        "set": ["wasm-add"],
        "serial": [r'@@WASM \{"add":5,"ok":true',
                   # A module that traps is contained: the call ends, the app is
                   # marked, the next call into it is refused, and the panel goes
                   # on to render. PLG-16 asked for this to be demonstrated.
                   r'@@WASMTRAP \{"trapped":true,"faulted":true,"refused_after":true',
                   r'@@WASMMEM \{.*"leaked":0\}'],
        "widgets": ["wasm_result"],
        # The label is built by the plugin from what the module returned, so
        # asserting its text checks the answer came back through the whole
        # chain rather than only that the module ran.
        "texts": {"wasm_result": "2 + 3 = 5"},
        "absent": ["sonos_title"],
        "pixels": [(4, 4, "#11161d")],
    },
    # Phase 2 of the WebAssembly path. "wasm" above (PLG-16's kill
    # criterion) proved the runtime itself boots and answers under QEMU with
    # a minimal, capability-free module; this is the asymmetric half that
    # was still missing - calculator-wasm is the more production-shaped
    # plugin (it is held to the native calculator's own 20-check test suite,
    # calculator-wasm/plugin.json's provenance note) and, unlike wasm-add,
    # had never itself been seen booted below a one-off, unpushed
    # measurement branch (`~/research/wasm-ram.md`). This closes that gap:
    # the same document (generated at build time from the native plugin's
    # own calculator.lumi.json), the same widget id, rendered under WAMR.
    "calcwasm": {
        "set": ["calculator-wasm"],
        "serial": [r'@@PLUG \{"id":"calculator-wasm".*"started":true',
                   r'@@WASMOPEN'],
        "widgets": ["calc_readout"],
        "texts": {"calc_readout": "0"},
        "absent": ["sonos_title", "clock_time"],
        "pixels": [(4, 4, "#181008")],
    },
    # The first WASM-hosted plugin that reads a capability. `time` reaches
    # the module as three imports published by the capability itself
    # (plugin/caps/cap_time/include/cap_time_wasm.h). @@CLOCKWASM is the state
    # document the module assembled inside the sandbox out of what those
    # imports answered.
    #
    # Both branches of the regex are allowed because whether this emulator
    # reaches a time server is not what is under test: digits mean
    # cap_time_format's bytes came back, `--:--` plus a sentence means
    # cap_time_state's tri-state did. The widgets are the `clock` case's, and
    # so are the corners - the module draws clock-face's own clock.lumi.json,
    # read at build time rather than copied, so the two have to be the same
    # screen. `clock_stopped_title` absent is what says the panel is showing
    # that screen and not the shim's fallback.
    #
    # #489 is why the three remaining cases below say #11161d.
    "clockwasm": {
        "set": ["clock-face-wasm"],
        "serial": [r'@@PLUG \{"id":"clock-face-wasm".*"started":true',
                   r'@@WASMOPEN',
                   r'@@CLOCKMEM \{"module":\d+,"open":true',
                   r'@@CLOCKWASM \{"time":"(--:--|\d\d:\d\d)",'
                   r'"note":"[^"]+"\}'],
        "widgets": ["clock_time", "clock_note"],
        "absent": ["clock_stopped_title", "calc_readout", "sonos_title"],
        "pixels": [(4, 4, "#181008"), (315, 235, "#181008")],
    },
    # A module that WAITS, and the reason #486 is not the end of the WASM path.
    #
    # probe_hello() is run twice from the same instance through the same call
    # sites: once with the blocking verb answering immediately, once with it
    # declining three times so the module unwinds and is rewound. `same: true`
    # is the assertion - a mis-scoped asyncify does not trap, it returns a
    # wrong number, so counting suspensions would pass while being wrong.
    # 371 is restated here rather than derived, which is what a test is for.
    #
    # @@ASYNCIFYLIVE is the other half and it is the whole of #486: while the
    # module sat logically blocked for three seconds, another export of the
    # same instance answered every time it was asked, and the UI task was
    # inside the module for a few milliseconds of it. A native plugin holding
    # this wait holds cap_wasm's worker for the full three seconds.
    #
    # `settle` rather than a longer wait-boot: the evidence arrives after
    # @@READY by construction, because the point is that the panel goes on
    # running while the module waits. @req PLG-64
    "asyncify": {
        "set": ["asyncify-probe"],
        "settle": 8,
        "serial": [r'@@PLUG \{"id":"asyncify-probe".*"started":true',
                   r'@@ASYNCIFYMEM \{"module":\d+,"open":true',
                   r'@@ASYNCIFY \{"suspensions":3,"waits":3,"result":371,'
                   r'"expect":371,"same":true,"unwind_buffer_peak":\d+,',
                   r'@@ASYNCIFYLIVE \{"answered_while_suspended":([1-9]\d*),'
                   r'"of":\1,'],
        "widgets": ["async_result", "async_note"],
        "texts": {"async_result": "371, suspended 3x"},
        "absent": ["calc_readout", "clock_time", "sonos_title"],
        "pixels": [(4, 4, "#181008"), (315, 235, "#181008")],
    },
    # Two WASM-hosted plugins in one image, which is the blocker PLG-62 names
    # and does not fix: cap_wasm_host() REPLACES the published import table
    # rather than composing one, and every shim calls it from its own init().
    # Whichever runs last wins, and the other module's imports do not resolve.
    #
    # So this case asserts a failure rather than a success, on purpose. Every
    # other WASM case here is a single-plugin set, which is the only reason
    # the defect has never shown up in a boot. clock-face-wasm's table wins
    # (it starts second) and calculator-wasm's module then cannot link
    # plug_home, which WAMR reports and resolves to a stub that traps if it is
    # ever called - so the panel still boots and the keypad's `home` is dead.
    #
    # When the table becomes per-app (#473 and the issue that follows #480),
    # this case is rewritten to assert both modules reaching their own
    # imports. Until then it is what keeps the blocker from being merely
    # absent from the suite.
    "twowasm": {
        "set": ["calculator-wasm", "clock-face-wasm"],
        "serial": [r'@@PLUG \{"id":"calculator-wasm".*"started":true',
                   r'@@PLUG \{"id":"clock-face-wasm".*"started":true',
                   r'failed to link import function \(env, plug_home\)'],
        "widgets": ["calc_readout"],
        "absent": ["clock_time"],
        "pixels": [(4, 4, "#181008")],
    },
    # samsung-tv's remote channel, hosted - and the first module in this tree
    # that suspends on a REAL capability verb. `asyncify` above proved the
    # mechanism against a probe whose blocking verb was a flag in the plugin;
    # here the two verbs that wait are cap_ws_open and cap_ws_recv, declared
    # blocking in cap_ws_wasm.h, and what they wait on is a socket.
    #
    # `helper` is a Samsung television, on the host side of slirp, which the
    # guest reaches at 10.0.2.2. Nothing is served on :8002, on purpose: that
    # is what puts the module through chan_open's TLS-to-plain downgrade, which
    # is the decision the audit says cannot move into `websocket`. The set then
    # says nothing for four seconds, the way one does while its owner is
    # looking at the Allow prompt, so the module goes round its own
    # thirty-second loop several times with nobody resident.
    #
    # The assertion is `result: 0` - paired - reached through more than one
    # suspension, while every ask of tv_alive was answered. A native plugin
    # holding this wait holds cap_wasm's worker, and therefore the UI task,
    # for the whole of it. @req PLG-64
    "samsungwasm": {
        "set": ["samsung-tv-wasm"],
        "link": "openeth",
        "helper": ["plugin/test/mock_tv_chan.py", "--port", "8001",
                   "--prompt", "4"],
        "serial": [r'@@PLUG \{"id":"samsung-tv-wasm".*"started":true',
                   r'@@TVWASMMEM \{"module":\d+,"open":true'],
        "widgets": ["tvwasm_state", "tvwasm_note"],
        "absent": ["calc_readout", "clock_time", "sonos_title"],
        "pixels": [(4, 4, "#181008"), (315, 235, "#181008")],
        "then": {
            "send": "TVW OPEN 10.0.2.2",
            "settle": 20,
            "serial": [r'@@TVWASM \{"job":1,"result":0,'
                       r'"report":\{"result":0,"chan":2,"opens":2,"recvs":\d+\},'
                       r'"suspensions":([2-9]|\d\d+),'
                       r'"answered_while_suspended":(\d+),"of":\2,'],
            "widgets": ["tvwasm_state"],
            "absent": ["calc_readout"],
        },
        # @req PLG-62: the token the `then` step above just paired, surviving
        # a real reboot - the whole point of wiring cap_keep_wasm.h into this
        # module rather than only probing it. `reboot` stops QEMU and starts
        # it again on the SAME flash_image.bin (espsim never recreates it),
        # so this is NVS across a cold boot, not a screen switch.
        #
        # mock_tv_chan.py decides its own wait from the request line, not from
        # `--prompt` (see its `known = "token=" in line"): a fresh instance
        # with no --prompt at all still answers instantly once the panel's
        # own reconnect carries `token=`, which it only does if tv_begin's
        # restored g_token (via tv_keep_restore, called the moment the module
        # re-opens after reboot) made it into chan_path(). A module that lost
        # the token instead sends no `token=`, and this same helper would then
        # wait forever (no --prompt means the default 4s, but no `--outcome`
        # override here - a stuck case reads as a timeout, not a false pass).
        "reboot": {
            "helper": ["plugin/test/mock_tv_chan.py", "--port", "8001"],
            "send": "TVW OPEN 10.0.2.2",
            "settle": 6,
            "serial": [r'@@TVWASM \{"job":1,"result":0,'
                       r'"report":\{"result":0,"chan":2,"opens":\d+,'
                       r'"recvs":\d+\},"suspensions":1,'],
        },
    },
    # The busy screen (PLG-72), caught mid-wait rather than after it settles:
    # `--prompt 30` tells the mock never to answer within this case's own
    # settle window, so at t=3s the module is still inside chan_hello's
    # thirty-second loop - g_pairing is set from the first tick of a job that
    # has never held a token, so chan_hello's very first iteration already
    # calls tv_note(), well inside 3s. Everything about the TLS-to-plain
    # downgrade and the socket this waits on is the `samsungwasm` case's own
    # comment above; this case only differs in the settle and what it
    # expects to find still on screen when it ends.
    "samsungwasm_pairing": {
        "set": ["samsung-tv-wasm"],
        "link": "openeth",
        "helper": ["plugin/test/mock_tv_chan.py", "--port", "8001",
                   "--prompt", "30"],
        "serial": [r'@@PLUG \{"id":"samsung-tv-wasm".*"started":true'],
        "widgets": ["tvwasm_state", "tvwasm_note"],
        "absent": ["calc_readout", "clock_time", "sonos_title"],
        "pixels": [(4, 4, "#181008"), (315, 235, "#181008")],
        "then": {
            "send": "TVW OPEN 10.0.2.2",
            "settle": 3,
            "widgets": ["tvwasm_busy_state", "tvwasm_busy_note"],
            "absent": ["tvwasm_state", "calc_readout"],
        },
    },
    "sonos": {
        "set": ["sonos-remote"],
        "serial": [r'"count":2', r'"id":"upnp-av".*"kind":"library"',
                   r'@@USES.*"cap":"upnp.av"'],
        "widgets": ["sonos_title", "btn_play", "sonos_vol"],
        "absent": ["dlna_title", "clock_time"],
        "pixels": [(4, 4, "#11161d")],
    },
    "pair": {
        "set": ["sonos-remote", "dlna-renderer"],
        "serial": [r'"count":3', r'"id":"dlna-renderer".*"started":true'],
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
        "pixels": [(4, 4, "#11161d")],
        # Then open the next app and check the screen changed hands
        # completely, in both directions.
        "then": {
            "send": "NEXTAPP",
            "widgets": ["sonos_title", "btn_play"],
            "absent": ["dlna_title", "btn_stop"],
        },
    },
}


def sh(cmd, timeout=2400):
    return subprocess.run(["bash", "-lc", cmd], cwd=str(HOST), capture_output=True,
                          text=True, timeout=timeout,
                          env=dict(os.environ, SIM_PROJECT=str(HOST),
                                   SIM_DISPLAY=DISPLAY))


def espsim(args, timeout=300):
    return sh(f"espsim {args}", timeout)


def compose(name, ids, link=None):
    """Build the set. `link` is a case's PLUG_LINK, and it is a per-case choice
    rather than the default because the OpenCores MAC is compiled in by it: a
    case with nothing to talk to would carry the driver, the netif and lwIP's
    DHCP client for no reason, and every case here but one has nothing to talk
    to."""
    pre = f"PLUG_LINK={link} " if link else ""
    r = sh(f"{pre}python3 {ROOT}/plugin/plugc.py build {' '.join(ids)} --name {name}")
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

    The guest reaches it at 10.0.2.2, which is what makes a case like
    `samsungwasm` a real socket wait on a real peer rather than a timer the
    test controls."""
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
        _assert_screen(fails, name, log, case["serial"], case["widgets"], case["absent"])

        by_name = {w.get("name"): w.get("text", "") for w in tree()}
        for widget, want in case.get("texts", {}).items():
            if by_name.get(widget) != want:
                fails.append(f"{name}: '{widget}' reads {by_name.get(widget)!r}, "
                             f"expected {want!r}")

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

        then = case.get("then")
        if then:
            espsim(f"send {then['send']}")
            # `settle` here is the same idea as the case's own: the evidence a
            # verb produces arrives after the verb is acknowledged, and for a
            # case whose verb starts a wait, that is seconds later by
            # construction.
            time.sleep(then.get("settle", 1.5))
            log = serial()
            _assert_screen(fails, name, log, then.get("serial", []), then["widgets"],
                           then["absent"], then_send=then["send"])
            espsim(f"shot {SHOTS / ('plug-' + name + '-next.png')}")

        reboot = case.get("reboot")
        if reboot:
            # A real cold boot, not a screen switch: `boot()` neither
            # recomposes nor recreates flash_image.bin, so whatever `keep`
            # wrote to NVS during `then` above is still there. This is the
            # only way to check that a value cap_keep_wasm.h persisted
            # actually survives a reboot - switching plugins mid-image would
            # only prove cap_wasm_close() and cap_wasm_open() again, not NVS
            # across a power cycle.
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
    want = sys.argv[1:] or list(CASES)
    bad = 0
    for name in want:
        if name not in CASES:
            print(f"no such case: {name}; known: {', '.join(CASES)}")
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
