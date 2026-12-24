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

import hashlib
import json
import os
import re
import subprocess
import tempfile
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
        # below. This one is corrected here because `clockwasm` asserts the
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
        "pixels": [(4, 4, "#181008")],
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
    # calculator-wasm with the members of store.json's `shipped` set (read at
    # run time, so a member added there is composed here), opened from its launcher tile
    # (@req PLG-68). A whole sum: `+` and `=` sit half below calc_keys' edge
    # here, and read "23" while `espsim click` tapped their hidden centre (#555).
    "shipwasm": {
        "set": shipped_set(),
        "serial": [r'"count":{count}\b', r'"id":"calculator-wasm".*"started":true'],
        "widgets": ["home_title", "open_calculator-wasm"],
        "absent": ["calc_readout"],
        "pixels": [(4, 4, "#181008")],
        "then": [{
            "clicks": ["open_calculator-wasm", "k2", "kadd", "k3", "keq"],
            "serial": [r'@@WASMOPEN'],
            "widgets": ["calc_readout"],
            "absent": ["home_title"],
            "texts": {"calc_readout": "5"},
            "stacks": ["wasm", "timer"],   # @req DEV-54: the worker's stack, after a sum, within DEV-21's margin
        }, {
            "send": "NEXTAPP",
            "widgets": [],
            "stacks_gone": ["wasm"],       # @req DEV-54: leaving the calculator closes its module, and the worker ends
        }],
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
    # #489 corrected wasm (above), sonos and pair (below) against a boot
    # each; see clock's comment above for why #181008.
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
            # `[^}]*` after recvs rather than the exact field list:
            # tv_report() grows a field whenever the module learns to answer
            # something new (`apps`, `volume` and `muted` arrived with the
            # https wiring), and a pattern that spelled every one of them
            # made each such change read as this case regressing.
            "serial": [r'@@TVWASM \{"job":1,"result":0,'
                       r'"report":\{"result":0,"chan":2,"opens":2,'
                       r'"recvs":\d+[^}]*\},'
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
            # `recvs` is the evidence, not `suspensions`. One recv means the
            # very first read carried the set's answer - which only happens
            # when the path went out with `token=`, i.e. when the restored
            # credential was really there. An owner who has to press Allow
            # takes several one-second reads instead.
            #
            # This asserted `"suspensions":1` until 2026-09-13, and that
            # number was never reachable: chan_open_seq() always tries :8002
            # first, and this mock serves nothing there, so every reconnect
            # is at least ws_open(:8002) + ws_open(:8001) + one recv = three.
            # It went unnoticed because test_qemu.py is not in CI (no QEMU
            # job) and no lab carried wasm-opt until PLAB-23's claim was
            # actually mounted, so this case could not be run at all. The
            # mechanism it was written to prove does hold - `recvs":1` is it.
            "serial": [r'@@TVWASM \{"job":1,"result":0,'
                       r'"report":\{"result":0,"chan":2,"opens":\d+,'
                       r'"recvs":1[^}]*\},"suspensions":3,'],
        },
    },
    # The `https` half, against a real socket: the catalogue probe and the
    # volume read-back. This is the only tier that runs the module's own
    # HTTP code - the host tier's cap_wasm fake executes no module, so
    # test_samsung_tv_wasm_https.c can only prove the shim's half - and it is
    # the only one where tv_apps()'s nine sequential suspensions actually
    # happen.
    #
    # The mock's INSTALLED is slots 0 and 4, so the mask is 1 + 16 = 17, and
    # the case asserts that number rather than "some mask": a probe that
    # answered the same for every id (the failure a `"version"` scan against
    # the wrong body would give) lands on 0 or 511, never on 17. `apps`
    # appears in tv_report() as the kept mask, which is also what proves
    # tv_keep_persist_apps() ran.
    #
    # No TVW OPEN first: the catalogue is on :8001's REST surface and needs
    # no channel and no pairing. It does need an address, which is why the
    # case opens the channel anyway - g_ip reaches the module through
    # tv_begin, and a probe with no address is the "open the channel first"
    # refusal rather than a reading.
    "samsungwasm_https": {
        "set": ["samsung-tv-wasm"],
        "link": "openeth",
        "helper": ["plugin/test/mock_tv_chan.py", "--port", "8001",
                   "--prompt", "0", "--volume", "14"],
        "serial": [r'@@PLUG \{"id":"samsung-tv-wasm".*"started":true'],
        "widgets": ["tvwasm_state", "tvwasm_note"],
        "absent": ["calc_readout", "clock_time", "sonos_title"],
        "pixels": [(4, 4, "#181008"), (315, 235, "#181008")],
        "then": [
            {
                "send": "TVW OPEN 10.0.2.2",
                "settle": 12,
                "serial": [r'@@TVWASM \{"job":1,"result":0,'],
                "widgets": ["tvwasm_state"],
            },
            # Nine GETs, nine suspensions, one job. `suspensions` being at
            # least nine is the claim that each one really did unwind rather
            # than block the interpreter for the whole probe.
            {
                "send": "TVW APPS",
                "settle": 12,
                "serial": [r'@@TVWASM \{"job":3,"result":17,'
                           r'"report":\{.*"apps":17,',
                           r'"suspensions":(9|\d\d+),'],
                "widgets": ["tvwasm_state", "tvwasm_note"],
            },
            {
                "send": "TVW VOLUME",
                # Two SOAP posts, each with cap_https's own 4 s budget for a
                # plain-http request, plus the drive() loop's 100 ms cadence
                # between polls. Ten seconds was under that in practice.
                "settle": 25,
                "serial": [r'@@TVWASM \{"job":4,"result":14,'
                           r'"report":\{.*"volume":14,"muted":0\}'],
                "widgets": ["tvwasm_state"],
            },
        ],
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
    # step in this file (tvwasm, pair) carries no `texts` at all, and this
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


# ---------------------------------------------------------------- MQTT push
#
# Not a CASES entry, on purpose: every case above composes a self-contained
# image and boots it with nothing outside the pod, and this one needs a live
# MQTT broker reachable from this lab. `.claude/skills/lab/SKILL.md`'s "The
# credentials a lab holds" is why that is a *full* lab's own lab.sh deriving
# PANEL_MQTT_URI/_USER/_PASS/_OTA/_PLUG from the mosquitto-creds secret, and
# not a tinylab or a CI pod (which carries no such secret at all, so this
# case could never run there regardless). Absent, this case skips rather
# than fails - the same distinction a missing WASI_SDK already makes for a
# wasm case that cannot compose.
#
# @req PLG-46 @req PLG-50, issue #472's own concrete next step: build
# wasm-host + PANEL_MQTT_PLUG, push a real .wasm module over
# disp/<id>/dn/plug/{begin,data,end} for the id wasm-host claims, and
# confirm reload() actually runs the pushed bytes rather than only that the
# write session completed. plugin/test/mqtt_push_probe.c is built here with
# wasi-sdk (the same toolchain plugin/plugins/calculator-wasm/CMakeLists.txt
# uses) instead of composed into the image, because the bytes under test are
# exactly the ones nothing in the booted image was built to carry.
MQTT_PLUG_PROBE_C = ROOT / "plugin" / "test" / "mqtt_push_probe.c"
MQTT_PLUG_SET = "mqttplug"


def mqtt_env_missing():
    """None when this lab can run the case; otherwise why not."""
    need = ("MQTT_HOST", "MQTT_USERNAME", "MQTT_PASSWORD")
    missing = [n for n in need if not os.environ.get(n)]
    if missing:
        return f"not a full lab with a broker (unset: {', '.join(missing)})"
    return None


def build_probe_wasm(out):
    """None on success; otherwise why the module could not be built.

    The flags are calculator-wasm/CMakeLists.txt's own - not re-derived, the
    same module shape (five plug_* exports, one 64 KiB page, no imports) -
    and wasi_sdk() is plugc.py's own toolchain discovery (a lab has it
    mounted; nothing here should learn a second way to find it).

    A real plugin's own module is instead built by
    plugin/test/test_wasm_conformance.py's build_module(), which reads the
    clang invocation out of that plugin's CMakeLists.txt at run time rather
    than copying it, precisely so the two cannot drift. That path takes a
    plugin id under plugin/plugins/ and this probe deliberately is not one -
    the bytes under test stand in for an id nothing in the tree has ever
    shipped, and giving it a CMakeLists.txt (or plugin.json, or any of the
    plugin/CLAUDE.md four-artefact machinery that goes with one) to satisfy
    a builder written for shipped plugins would be inventing a fixture to
    fit the tool rather than the other way round. A stated exception, not a
    licence to hand-roll flags generally - if calculator-wasm's own flags
    move, this copy has to be re-checked by hand.
    """
    sys.path.insert(0, str(ROOT / "plugin"))
    import plugc

    wasi = plugc.wasi_sdk(dict(os.environ))
    if not wasi:
        return "WASI_SDK is unset and no wasi-sdk-* is mounted"
    r = subprocess.run([
        f"{wasi}/bin/clang", "--target=wasm32", "-Os", "-nostdlib",
        "-Wl,--no-entry", "-Wl,--strip-all",
        "-Wl,-z,stack-size=4096",
        "-Wl,--initial-memory=65536", "-Wl,--max-memory=65536",
        "-Wl,--export=__heap_base", "-Wl,--export=__data_end",
        "-Wl,--export=__stack_pointer",
        "-Wl,--export=plug_init", "-Wl,--export=plug_view",
        "-Wl,--export=plug_event", "-Wl,--export=plug_stop",
        "-Wl,--export=plug_tick",
        "-o", str(out), str(MQTT_PLUG_PROBE_C),
    ], capture_output=True, text=True)
    if r.returncode != 0:
        return f"wasi-sdk would not build the probe module: {r.stderr.strip()}"
    return None


def link_up(case):
    """Bring the emulator's link up, or say why it did not. None on success.

    Nothing in a composed set brings the stack up on its own (cap_tcp.c's own
    header: it is asked for, not automatic) - net-agent's OPEN verb does, as a
    side effect of trying to connect. 10.0.2.2:8883 is `labctl new`'s own
    default bridge target (mosquitto's TLS port at the pod's loopback), so the
    TCP handshake succeeds even though nothing MQTT-shaped follows over it;
    only the link coming up is what this is for.

    The failure to check is the *text*, not the return code: cmd_send() in
    espsim.py prints "no reply" and exits 0 regardless, so a link that never
    came up would otherwise surface several steps later as an opaque MQTT
    timeout.
    """
    r = espsim("send \"OPEN tcp 10.0.2.2 8883\"")
    if "no reply" in r.stdout:
        return (f"{case}: OPEN tcp got no reply over the control channel - "
                "the emulator's link may never have come up")
    return None


def probe_on_board(name, ids):
    """(blob, built_at, err): the probe module's bytes, and set `name` of `ids`
    composed with MQTT push on, booted and its link up. PLUG_LINK=openeth is
    the emulator's only NIC; PANEL_MQTT_OTA=1 is the approval push reuses."""
    with tempfile.TemporaryDirectory() as td:
        wasm_path = Path(td) / "probe.wasm"
        err = build_probe_wasm(wasm_path)
        if err:
            return None, time.time(), err
        blob = wasm_path.read_bytes()
    # mqtt-link is here only to make the panel's key; its own broker is a dead plain port, since a TLS session next to
    # the log sink's starves the emulator's receive buffers.
    failure = compose(name, ids + ["mqtt-link"], env={"PLUG_LINK": "openeth", "PANEL_MQTT_OTA": "1", "PANEL_MQTT_PLUG": "1", "PANEL_SIM_BROKER": "1",
                                                  "MQTT_LINK_URI": "mqtt://10.0.2.2:1", "MQTT_LINK_CA": "",
                                                  "MQTT_LINK_CN": ""})
    built = time.time()
    return blob, built, failure or boot() or link_up(name) or identity_wait(name)


def identity_wait(case, timeout=120):
    """None once the panel has made its ident id (DEV-40), otherwise why not."""
    end = time.time() + timeout
    while time.time() < end:
        if panel_device():
            return None
        time.sleep(2)
    return f"{case}: the panel never made an ident id within {timeout}s"


def panel_device():
    """The panel's ident id from the boot log, or an empty string."""
    found = re.search(r"(?:identity |log to disp/)([0-9a-f]{32})[ /]", espsim("logs -n 100000").stdout)   # a busy NIC floods the tail
    return found.group(1) if found else ""


def server_conn(tag):
    """A broker connection authenticated as `server`, which is the credential a
    lab holds and the one the ACL lets read a device's up/ and write its dn/.

    tools/otaflash.py's own Conn, for the reason mqtt_push() states: a second
    MQTT client in this file would be a second place for the one framing bug to
    hide. `tag` only distinguishes the client identifiers, since a broker drops
    the older session when two clients share one [MQTT-3.1.4-2].
    """
    sys.path.insert(0, str(ROOT / "tools"))
    from otaflash import Conn

    return Conn(os.environ["MQTT_HOST"], int(os.environ.get("MQTT_PORT", "1883")),
                os.environ["MQTT_USERNAME"], os.environ["MQTT_PASSWORD"],
                f"testqemu-{tag}-{os.getpid()}")


def plug_conn(device, tag, *extra_topics):
    """server_conn(), subscribed to this board's up/plug and any `extra_topics`."""
    c = server_conn(tag)
    c.subscribe(f"disp/{device}/up/plug", *extra_topics)
    return c


def mqtt_push(device, blob, plugin_id, timeout=60, done=None, extra=None):
    """Approve `device` and push `blob` over dn/plug/{begin,data,end}.

    Reuses tools/otaflash.py's own Conn and chunks() - same MQTT 3.1.1
    client and wire format as a firmware push, same reason for both (no
    paho on these pods, and a second offset-prefix encoder is a second place
    to get the one arithmetic bug that never shows up at either end) -
    authenticated as "server" (MQTT_HOST/MQTT_USERNAME/MQTT_PASSWORD), since
    the broker's ACL refuses a device publishing to its own dn/.

    Two phases, because only the first has to survive a race: the board's
    own MQTT reconnect, after the OPEN command that brought its link up,
    runs on a schedule nothing here controls, and `approve` is the one
    message this device cannot yet be subscribed to receive. So `approve` is
    retried alone until *something* comes back on up/ota or up/plug - proof
    the board's session is up - and only then is begin/data/end sent, once,
    with its own short retry against a genuinely dropped message rather than
    against the same reconnect race.
    """
    sys.path.insert(0, str(ROOT / "tools"))
    from otaflash import chunks  # the OTA pusher's wire format

    c = plug_conn(device, "push", f"disp/{device}/up/ota")
    base = f"disp/{device}/dn/plug/"
    replies = []

    def sink(m):
        # otaflash.Conn.pump() already decodes a PUBLISH payload to str.
        replies.append(m[1])

    end = time.time() + timeout
    while not replies:
        if time.time() > end:
            c.close()
            return f"no reply at all after {timeout}s - is the board's own MQTT session ever up?"
        c.publish(f"disp/{device}/dn/ota/approve", device.encode(), qos=1, sink=sink)
        for m in c.pump(3.0):
            sink(m)

    digest = hashlib.sha256(blob).hexdigest()
    header = json.dumps({"id": plugin_id, "size": len(blob), "sha256": digest, "version": "pushed-472",
                         **(extra or {})}, separators=(",", ":"))   # extra: a python app's kind and caps (PLG-103)
    # "pushed bytes" is in both do_end() success lines ("loaded: ... is
    # now running THE pushed bytes" and "installed: ... is now recorded
    # as running pushed bytes") and in neither of its failure lines -
    # "installed:" alone also matches do_end()'s OTHER message, "written
    # to pluginfs - not part of this image's linked set", which is what
    # a plugin-id/compose regression would actually produce and is not a
    # push this case may call successful. The two success lines differ
    # by one word ("the"), so "pushed bytes" is what they share.
    ok = done or (lambda r: "pushed bytes" in r and "running" in r)
    # Time-budgeted, not a fixed attempt count: do_end() runs
    # pluginfs_write_end()'s digest check and, on success, a real
    # cap_wasm_open()/plug_init() before it replies, all inside the same
    # MQTT event callback that also has to get through the render loop's
    # other work - so how long one round genuinely takes is not this file's
    # to guess, and a short fixed wait was seen to time out a good push.
    push_end = time.time() + 30.0
    while time.time() < push_end:
        replies.clear()
        c.publish(base + "begin", header.encode(), qos=1, sink=sink)
        for _, payload in chunks(blob, 512):
            c.publish(base + "data", payload, qos=1, sink=sink)
        c.publish(base + "end", b"", qos=1, sink=sink)
        for m in c.pump(8.0):
            sink(m)
        if any(ok(r) for r in replies):
            c.close()
            return None
    c.close()
    return f"no matching reply on up/plug after 30s (replies seen: {replies!r})"


def mqtt_remove(device, plugin_id, want, timeout=20):
    """Publish dn/plug/remove for `plugin_id`; None once a reply on up/plug
    contains `want`. The board was approved by the push before it."""
    c = plug_conn(device, "rm")
    replies = []

    def sink(m):
        replies.append(m[1])

    end = time.time() + timeout
    while time.time() < end:
        c.publish(f"disp/{device}/dn/plug/remove", ('{"id":"%s"}' % plugin_id).encode(),
                  qos=1, sink=sink)
        replies += [m[1] for m in c.pump(4.0)]
        if any(want in r for r in replies):
            c.close()
            return None
    c.close()
    return f"no reply containing {want!r} to removing '{plugin_id}' (replies: {replies!r})"


PLUG_REQ_SET = "plugreq"
PLUG_REQ_ID = "wasm-host"


def open_screen(name, tries=6):
    """Cycle NEXTAPP until the widget `name` is on screen, or say it never was.

    NEXTAPP rather than a verb that opens one app by id, because there is no
    such verb - plug.h's own openable-app cycling is what the control channel
    exposes (panel/CONTROL.md), and a set of three apps is three taps at
    worst. The tree is what says which app is up: a set's boot app is
    whichever plugin declared `home`, and nothing in this file should encode
    which of the composed plugins that turned out to be.
    """
    for _ in range(tries):
        if any(w.get("name") == name for w in tree()):
            return None
        espsim("send NEXTAPP")
        time.sleep(1.5)
    return f"{name} never appeared on screen after {tries} NEXTAPPs"


def watch_requests(device):
    """Subscribe to disp/<id>/up/plug/request and return (conn, topic).

    Opened *before* the tap that produces the message, not after: the request
    is published at QoS 0 and is not retained (panel_mqtt_log.c's publish_line
    - the only safe QoS from inside esp-mqtt's own event callback), so a
    subscriber that arrives afterwards has missed it for good. Written as a
    real failure of this test's first draft, which watched afterwards and
    reported a board that had in fact published correctly.

    The same `server`-authenticated Conn mqtt_push() uses, and the same
    reason: the broker's ACL is what makes a device's up/ readable by somebody
    who is not that device, and a second client implementation here would be a
    second place for the one framing bug to hide. @req PLG-77
    """
    c = server_conn("req")
    topic = f"disp/{device}/up/plug/request"
    c.subscribe(topic)
    return c, topic


def next_request(c, topic, timeout=30):
    """(payload, None), or (None, why). See watch_requests()."""
    seen = []
    end = time.time() + timeout
    while time.time() < end:
        for m in c.pump(3.0):
            if m[0] == topic:
                return m[1], None
            seen.append(m[0])
    return None, (f"nothing on {topic} after {timeout}s "
                  f"(other topics seen: {sorted(set(seen))!r})")


def check_plugreq():
    """The round trip PLG-77 and PLG-78 are for, end to end on a booted board.

    A tap on plugin-manager's own screen publishes a request; this test plays
    the half of the loop a person plays, by answering with exactly the
    dn/plug/ push check_mqttplug() above already proves; and the screen is
    then read back to confirm the board's own state tracking followed it.

    That the answering half is scripted here is the point rather than a
    shortcut: nothing in this project answers a request automatically, and a
    test that pretended otherwise would be asserting a loop that does not
    exist (requirements/PLG-77.md).
    """
    t0 = time.time()
    # plugin-manager is the screen under test; wasm-host is the id it will ask
    # for and the one plugin whose reload() can actually run what comes back;
    # net-agent brings the emulator's link up, exactly as in check_mqttplug().
    blob, built, err = probe_on_board(PLUG_REQ_SET,
                                      ["plugin-manager", "wasm-host", "net-agent"])
    if err:
        return [err], (time.time() - t0, built - t0)

    device = panel_device()
    payload, err = plugreq_tap_ask(device)
    if err:
        return [f"{PLUG_REQ_SET}: {err}"], (time.time() - t0, built - t0)

    fails = plugreq_read_request(payload)

    # Now play the half a person plays - nothing in this project does it.
    err = mqtt_push(device, blob, PLUG_REQ_ID)
    if err:
        return fails + [f"{PLUG_REQ_SET}: {err}"], (time.time() - t0, built - t0)

    fails += plugreq_row_moved()

    SHOTS.mkdir(exist_ok=True)
    shot = SHOTS / f"plug-{PLUG_REQ_SET}.png"
    if espsim(f"shot {shot}").returncode != 0:
        fails.append(f"{PLUG_REQ_SET}: could not capture the framebuffer")

    return fails, (time.time() - t0, built - t0)


def pm_widgets():
    """Every pm_* widget name on screen, for a failure that has to say what it
    found instead of what it wanted."""
    return sorted(w.get("name", "") for w in tree()
                  if w.get("name", "").startswith("pm_"))


def plugreq_tap_ask(device):
    """Open plugin-manager, tap the ask for PLUG_REQ_ID, and return the
    request that went out. (payload, None) or (None, why)."""
    err = open_screen("pm_title")
    if err:
        return None, err

    # Named for the plugin rather than the row, so this does not depend on
    # where in the list wasm-host landed.
    button = f"pm_ask_{PLUG_REQ_ID}"
    if not any(w.get("name") == button for w in tree()):
        return None, (f"no {button} on plugin-manager's screen "
                      f"(pm_* widgets present: {pm_widgets()!r})")

    watcher, topic = watch_requests(device)
    try:
        if espsim(f"click {button}").returncode != 0:
            return None, f"could not tap {button}"
        return next_request(watcher, topic)
    finally:
        watcher.close()


def plugreq_read_request(payload):
    """What the board asked for, checked field by field: everything a watcher
    would otherwise have to ask back for. Plus the panel's own note, which is
    the state a person stands in front of for as long as nobody answers."""
    try:
        asked = json.loads(payload)
    except ValueError:
        return [f"{PLUG_REQ_SET}: the request is not JSON: {payload!r}"]

    fails = []
    if asked.get("id") != PLUG_REQ_ID:
        fails.append(f"{PLUG_REQ_SET}: asked for {asked.get('id')!r}, "
                     f"expected {PLUG_REQ_ID!r}")
    for field in ("have", "set", "target"):
        if field not in asked:
            fails.append(f"{PLUG_REQ_SET}: the request has no {field!r} - a "
                         "watcher would have to ask back for it")
    if asked.get("target") != "esp32c3":
        fails.append(f"{PLUG_REQ_SET}: target is {asked.get('target')!r} on an "
                     "esp32c3 boot")

    texts = {w.get("name"): w.get("text", "") for w in tree()}
    if "waiting" not in texts.get("pm_note", ""):
        fails.append(f"{PLUG_REQ_SET}: the note reads "
                     f"{texts.get('pm_note')!r} while nothing has answered")
    return fails


def plugreq_row_moved(timeout=20.0):
    """The row for PLUG_REQ_ID becoming removable, on its own.

    A wait rather than a NEXTAPP: plugin-manager's tick() follows the push with
    nobody tapping anything, and the row moving by itself is what PLG-78 asked
    for. Checking it after a reopen would prove the weaker thing."""
    end = time.time() + timeout
    while time.time() < end:
        time.sleep(2.0)
        if any(w.get("name") == f"pm_rm_{PLUG_REQ_ID}" for w in tree()):
            return []
    return [f"{PLUG_REQ_SET}: the row for {PLUG_REQ_ID} never became removable "
            f"after the push landed (pm_* widgets: {pm_widgets()!r})"]


def check_mqttplug():
    """Same (fails, timing) shape check() returns - mqtt_env_missing() is
    main()'s own gate, checked before this is ever called, so there is no
    third "skip" status to thread through here."""
    t0 = time.time()
    blob, built, err = probe_on_board(MQTT_PLUG_SET, ["wasm-host", "net-agent"])
    if err:
        return [err], (time.time() - t0, built - t0)

    device = panel_device()
    err = mqtt_push(device, blob, "wasm-host")
    if err:
        return [f"{MQTT_PLUG_SET}: {err}"], time.time() - t0

    # Same bar as the "wasm" case above: not just that the write session
    # completed, but that reload() ran the pushed bytes. wasm_host.c's
    # ensure() applies a pushed swap lazily, on the next tick() - so by now
    # the module itself has already been reopened - but tick() alone never
    # asks LumiLang to redraw, so the screen still shows whatever view() last
    # returned. NEXTAPP, the same verb the "pair" case above drives, closes
    # and reopens the one app in this set, and reopening is what calls
    # view() again.
    espsim("send NEXTAPP")
    time.sleep(2.0)
    fails = []
    widgets = tree()
    names = {w.get("name") for w in widgets}
    if "pushed_472" not in names:
        fails.append(f"{MQTT_PLUG_SET}: no widget named 'pushed_472' on screen "
                     "- the pushed module never rendered")
    by_name = {w.get("name"): w.get("text", "") for w in widgets}
    if by_name.get("pushed_472") != "PUSHED 472 OK":
        fails.append(f"{MQTT_PLUG_SET}: 'pushed_472' reads "
                     f"{by_name.get('pushed_472')!r}, expected 'PUSHED 472 OK'")

    SHOTS.mkdir(exist_ok=True)
    shot = SHOTS / f"plug-{MQTT_PLUG_SET}.png"
    if espsim(f"shot {shot}").returncode != 0:
        fails.append(f"{MQTT_PLUG_SET}: could not capture the framebuffer")
    else:
        got = pixel_at(shot, 4, 4)
        if not near(got, "#181008"):
            fails.append(f"{MQTT_PLUG_SET}: corner pixel is "
                         f"#{got[0]:02x}{got[1]:02x}{got[2]:02x}, expected #181008")

    return fails, (time.time() - t0, built - t0)


STORED_SET = "storedapp"
STORED_ID = "probe"


def stored_app_pinned(device, blob, names):
    """@req PLG-49 - check_storedapp()'s checks while the stored app is open."""
    def running():
        return names("pushed_472").get("pushed_472") == "PUSHED 472 OK"

    fails = []
    if not running():
        fails.append(f"{STORED_SET}: tapping the tile did not run the stored module")
    err = mqtt_remove(device, STORED_ID, "open on the panel")
    if err:
        fails.append(f"{STORED_SET}: removing the open app was not refused - {err}")
    err = mqtt_push(device, blob, "wasm-host", done=lambda r: "open on the panel" in r)
    if err:
        fails.append(f"{STORED_SET}: pushing over the host of the open app was not refused - {err}")
    if not running():
        fails.append(f"{STORED_SET}: the stored app left the screen after the refused push")
    return fails


def check_storedapp():
    """@req PLG-9 @req PLG-49 - a module pushed under an id the set does not
    carry gets a home-screen tile, opens on the module host when tapped, cannot
    be removed, nor its host pushed over, while open, and loses its tile once
    removed. The host takes a push again once home. Prints the RAM lines the
    report quotes."""
    t0 = time.time()
    blob, built, err = probe_on_board(STORED_SET, ["launcher", "wasm-host", "net-agent"])
    if err:
        return [err], (time.time() - t0, built - t0)

    device = panel_device()
    err = mqtt_push(device, blob, STORED_ID,
                    done=lambda r: "not part of this image's linked set" in r)
    if err:
        return [f"{STORED_SET}: {err}"], time.time() - t0

    def names(want, timeout=8.0):
        """Widget names on screen, polled until `want` appears or time runs out."""
        end = time.time() + timeout
        while True:
            got = {w.get("name"): w.get("text", "") for w in tree()}
            if want in got or time.time() > end:
                return got
            time.sleep(0.25)

    def go_home(want):
        # The bench navigates by gesture: home is a swipe up from the bottom edge.
        espsim("send \"SWIPE 160 239 160 140 200\"")
        return names(want)

    def redrawn_home(want):
        # The launcher reads storage when it is drawn, so leave and come back.
        espsim("send NEXTAPP")
        time.sleep(1.0)
        return go_home(want)

    fails = []
    tile = f"open_{STORED_ID}"
    if tile not in redrawn_home(tile):
        return ([f"{STORED_SET}: no tile for the pushed app on the home screen"],
                (time.time() - t0, built - t0))

    espsim(f"click {tile}")
    fails += stored_app_pinned(device, blob, names)

    if tile not in go_home(tile):
        fails.append(f"{STORED_SET}: going home did not show the tile again")
    err = mqtt_remove(device, STORED_ID, "removed:")
    if err:
        fails.append(f"{STORED_SET}: {err}")
    elif tile in redrawn_home("home_title"):
        fails.append(f"{STORED_SET}: the removed app still has a tile")
    err = mqtt_push(device, blob, "wasm-host") or mqtt_remove(device, "wasm-host", "removed:")
    if err:
        fails.append(f"{STORED_SET}: the host, with no loan open, {err}")

    for line in serial().splitlines():
        if line.startswith(("@@STORED", "@@MODHOST", "@@WASMOPEN", "@@OPEN")):
            print(f"    {line}")
    return fails, (time.time() - t0, built - t0)


PLUGFS_CASE = "mqttplugfs"
PLUGFS_ID = "ghost"


def pluglist():
    """The newest PLUGLIST answer's entries, by id.

    `espsim send` stops on no PLUGLIST line, so this waits out its timeout and
    reads the log: the lines between the last two @@PLUGLIST_END."""
    espsim("send PLUGLIST --timeout 2")
    lines = [l.strip() for l in serial().splitlines()]
    ends = [i for i, l in enumerate(lines) if l.startswith("@@PLUGLIST_END ")]
    if not ends:
        return {}
    start = ends[-2] + 1 if len(ends) > 1 else 0
    entries = [json.loads(l[len("@@PLUGLIST "):]) for l in lines[start:ends[-1]]
               if l.startswith("@@PLUGLIST ")]
    return {e.get("id"): e for e in entries}


def check_mqttplugfs():
    """@req PLG-48 @req PLG-49 - a module pushed under an id the set does not
    carry is listed by PLUGLIST as installed/pushed with its version and stored
    length, and is gone from PLUGLIST once dn/plug/remove says it removed it."""
    t0 = time.time()
    blob, built, err = probe_on_board(PLUGFS_CASE, ["wasm-host", "net-agent"])
    if err:
        return [err], (time.time() - t0, built - t0)

    device = panel_device()
    err = mqtt_push(device, blob, PLUGFS_ID,
                    done=lambda r: "not part of this image's linked set" in r)
    if err:
        return [f"{PLUGFS_CASE}: {err}"], time.time() - t0

    want = {"state": "installed", "origin": "pushed", "version": "pushed-472",
            "length": len(blob)}
    got = pluglist().get(PLUGFS_ID)
    print(f"    after push: {got}")
    if got is None:
        return ([f"{PLUGFS_CASE}: PLUGLIST does not list '{PLUGFS_ID}' after the push"],
                (time.time() - t0, built - t0))
    fails = [f"{PLUGFS_CASE}: '{PLUGFS_ID}' {k} is {got.get(k)!r}, expected {v!r}"
             for k, v in want.items() if got.get(k) != v]

    err = mqtt_remove(device, PLUGFS_ID, "removed:")
    if err:
        fails.append(f"{PLUGFS_CASE}: {err}")
    elif PLUGFS_ID in pluglist():
        fails.append(f"{PLUGFS_CASE}: PLUGLIST still lists '{PLUGFS_ID}' after the remove")
    else:
        print(f"    after remove: '{PLUGFS_ID}' not in PLUGLIST")
    return fails, (time.time() - t0, built - t0)


MQTT_CASES = {MQTT_PLUG_SET: check_mqttplug, PLUG_REQ_SET: check_plugreq,
              STORED_SET: check_storedapp, PLUGFS_CASE: check_mqttplugfs}


def main():
    known = list(CASES) + list(MQTT_CASES)
    want = sys.argv[1:] or known
    bad = 0
    for name in want:
        if name not in known:
            print(f"no such case: {name}; known: {', '.join(known)}")
            return 1
        if name in MQTT_CASES:
            skip = mqtt_env_missing()
            if skip:
                print(f"{name}: skip ({skip})")
                continue
            fails, timing = MQTT_CASES[name]()
        else:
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
