#!/usr/bin/env python3
"""rate.py - what a document costs per second while it animates and while it
rests, as a share of the board's CPU.

    python3 panel/test/lvglcmp/rate.py [scenario ...] [--mhz 160] [--json]
    python3 panel/test/lvglcmp/rate.py --list
    python3 panel/test/lvglcmp/rate.py --check [scenario ...]    # the guard: exit 1 past the baseline
    python3 panel/test/lvglcmp/rate.py --update [scenario ...]   # write today's figures as the baseline

Per scenario, two figures, each callgrind Ir inside lv_timer_handler() and
lumilang_render() (the frames and the patch), minus host_render's flush_cb():

  sweep  one retarget plus the frames of one feed period after it, per second
         - a screen fed at that period costs this for as long as it is fed
  idle   one second with no state change, long after the last retarget -
         an ambient `motion` or a `tick` expression is all that runs

Each is the difference of two runs of plugin/host/render's `render`, so the
build and the first frames cancel. The render is `--partial`: the board's two
40-line bands (panel_display.c), where a band repaints every object crossing
it. `--board-loop` steps the clock as panel/main/main.c's loop does, so a
frame is drawn every 33 ms as on the board, not every 48. flush_cb is
subtracted because it converts the band into the host's own picture; a
board's flush is DMA.

Host tier, x86-64, LVGL at the target's CONFIG_LV_* block, lumilang.c at the
harness's -O1: Ir are not Xtensa instructions and not cycles. The share of
--mhz assumes one instruction a cycle, the optimistic end (UI-34). A
scenario's states are the example's own (tank-fill's levels and the blinds'
positions are picked here); heatpump's three differ in more than values,
so its sweep is a rebuild per state (lumilang_render dominates).

--check holds each scenario named in rate_baseline.json (every one by default) to its
committed sweep and idle Ir/s, plus SLACK (1 %): the figures are deterministic on one
toolchain, and a document that costs more while it rests is what it exists to stop
(UI-84, benchmarks/idle-cost.yml). Not in CI, which has no valgrind: a lab runs it.
It never fails on a figure that fell; --update records it.

Needs valgrind (the lab image has it) and builds the tier-2 `render` binary
through plugin/host/harness.py on first use.

@req UI-84
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "plugin" / "host" / "render"),
                str(ROOT / "lumilang" / "examples" / "window-blinds")]
from blind_state import state_for  # noqa: E402
from render_test_util import clock_faces_render_binary  # noqa: E402

EX = ROOT / "lumilang" / "examples"
SIZE = "480x320"
IDLE_AFTER_MS = 3000
BASELINE = Path(__file__).with_name("rate_baseline.json")
SLACK = 0.01   # of a committed figure: another compiler's inlining, not a cost


def _seq(name):
    return json.loads((EX / name / f"{name}.sequence.json").read_text())[:3]


def _clock():
    s = json.loads((EX / "clock-face" / "clock-face.state.json").read_text())
    return [dict(s, sec_n=(s["sec_n"] + k) % 60) for k in range(3)]


def _heatpump():
    d = EX / "heatpump"
    return [json.loads((d / f).read_text()) for f in
            ("heatpump.state.json", "heatpump.boost.state.json", "heatpump.defrost.state.json")]


def _desk(faders):
    """audio_mixer's own state, its four channel faders moved to `faders` (dB)."""
    s = json.loads((EX / "audio_mixer" / "audio_mixer.state.json").read_text())
    return dict(s, **{f"ch{i}.fader.v": v for i, v in enumerate(faders, 1)})


def _room(name, position):
    """A room example's own lit evening, its blind at `position`."""
    s = json.loads((EX / name / f"{name}.state.json").read_text())
    return dict(s, **{"blind.position": position})


def _rooms(*names):
    """Per room: its blind dragged, the position written every frame from 80 to 20; and the lit room at rest."""
    drag = {f"{n}-drag": (lambda n=n: [_room(n, p) for p in (80, 50, 20)], 33, n) for n in names}
    return {**drag, **{f"{n}-rest": (lambda n=n: [_room(n, 0)] * 3, 1000, n) for n in names}}


def _pixel_room(**kw):
    """room_pixel's all_off scene with `kw` over it: a dark room, only what a scenario moves."""
    s = json.loads((EX / "room_pixel" / "room_pixel-all_off.state.json").read_text())
    return dict(s, **kw)


def _house(case=""):
    """energy_house's state for `case` (its noon without one), held: only `tick` moves the screen."""
    return [json.loads((EX / "energy_house" / f"energy_house{case}.state.json").read_text())] * 3


def _hp(case=""):
    """heatpump_house's state for `case` (heating without one)."""
    return json.loads((EX / "heatpump_house" / f"heatpump_house{case}.state.json").read_text())


def _speakers(vols):
    """sonos_mixer's own state, its first speakers' volumes moved to `vols`."""
    s = json.loads((EX / "sonos_mixer" / "sonos_mixer.state.json").read_text())
    return dict(s, **{f"s{i}.vol.v": v for i, v in enumerate(vols, 1)})


def _garden(scene):
    """One of garden's own sample states."""
    return json.loads((EX / "garden" / f"garden-{scene}.state.json").read_text())


def _blinds():
    return [state_for(20, 10), state_for(60, 40), state_for(90, 80)]


# name: (states s0, s1, s2 - s1 at 0 ms, s2 one period later), period in ms[, example].
# The sunburst pair's 240 ms is the docs page's own feed (docs/src/acts.js VU_MS).
# The mixer's meter runs off `tick`: at 0 dB it moves every frame, at -60 dB it rests; audio_mixer's five meters do.
SCENARIOS = {
    "sunburst": (lambda: _seq("sunburst"), 240),
    "sunburst-tri": (lambda: _seq("sunburst-tri"), 240),
    "clock-face": (_clock, 1000),
    "espresso": (lambda: _seq("espresso"), 1000),
    "heatpump": (_heatpump, 1000),
    "tank-fill": (lambda: [{"tank_l": 0.55}, {"tank_l": 0.3}, {"tank_l": 0.8}], 1000),
    "window-blinds": (_blinds, 1000),
    "mixer": (lambda: [{"gain": 3.5, "fader": 0}] * 3, 1000),
    "mixer-rest": (lambda: [{"gain": 3.5, "fader": -60}] * 3, 1000, "mixer"),
    "audio_mixer": (lambda: [_desk((0, -6, 4, -12)), _desk((-9, 2, -4, 5)), _desk((0, -6, 4, -12))], 1000),
    "audio_mixer-rest": (lambda: [_desk((-60,) * 4)] * 3, 1000, "audio_mixer"),
    # Four links' dots run off `tick` at noon; with every power at zero nothing moves.
    "energy_house": (_house, 1000),
    "energy_house-rest": (lambda: _house("-idle"), 1000, "energy_house"),
    # The pipes' dots hop off `tick` while the pump runs: heating, hot water, a defrost; idle, nothing moves.
    "heatpump_house": (lambda: [_hp(), _hp("-dhw"), _hp("-defrost")], 1000),
    "heatpump_house-rest": (lambda: [_hp("-idle")] * 3, 1000, "heatpump_house"),
    "sonos_mixer": (lambda: [_speakers((30, 47, 64, 81)), _speakers((60, 20, 40, 90)), _speakers((30, 47, 64, 81))], 1000),
    "sonos_mixer-rest": (lambda: [_speakers(())] * 3, 1000, "sonos_mixer"),
    # each room: its blind dragged, the position written every frame, 80 to 20; and the lit room at rest
    **_rooms("room_scene", "room_iso"),
    # A finger on the blind writes its key every frame or two: 100 ms apart it is a drag, not the server's glide.
    "room_pixel-drag": (lambda: [_pixel_room(**{"blind.position": v}) for v in (20, 60, 90)], 100, "room_pixel"),
    "room_pixel-tv": (lambda: [_pixel_room(**{"tv.playing": 1})] * 3, 1000, "room_pixel"),
    "room_pixel-rest": (lambda: [_pixel_room()] * 3, 1000, "room_pixel"),
    # garden's sprays and rain step on `tick`; at noon with every valve shut nothing moves
    **{f"garden-{k}": (lambda k=s: [_garden(k)] * 3, 1000, "garden")
       for k, s in (("spray", "morning"), ("night", "night"), ("rain", "rain"), ("rest", "noon_dry"))},
}


def render_argv(exe, doc, state, tick):
    """`render` drawing `doc` in `state` at SIZE and 150 dpi, clock to `tick`, no tree."""
    return [str(exe), "--size", SIZE, "--dpi", "150", "--no-tree", "--doc", str(doc),
            "--state", json.dumps(state), "--tick", str(tick)]


def ir_minus_flush(out, label):
    """Ir in the callgrind file `out` minus host_render's flush_cb; exits if either is missing."""
    total = re.search(r"^(?:summary|totals): (\d+)", out.read_text(), re.M)
    ann = subprocess.run(["callgrind_annotate", "--inclusive=yes", "--threshold=100", str(out)],
                         capture_output=True, text=True, check=True).stdout
    flush = re.search(r"^\s*([\d,]+) .*host_render\.c:flush_cb \[", ann, re.M)
    if not total or not flush:
        sys.exit(f"{label}: no Ir total or no flush_cb in the profile - nothing was counted")
    return int(total.group(1)) - int(flush.group(1).replace(",", ""))


def ir(exe, doc, states, tick, again2, tmp, extra=()):
    """Counted Ir of one run: s0, s1 at 0 ms, s2 at `again2` ms if given, clock to `tick`,
    `extra` appended to render's argv (rotbench.py's --xform)."""
    out = Path(tmp) / "cg.out"
    argv = render_argv(exe, doc, states[0], tick) + [
        "--partial", "--board-loop", "--again-state", json.dumps(states[1]), *extra]
    if again2 is not None:
        argv += ["--again2-state", json.dumps(states[2]), "--again2-ms", str(again2)]
    run = subprocess.run(["valgrind", "--tool=callgrind", f"--callgrind-out-file={out}",
                          "--toggle-collect=lv_timer_handler", "--toggle-collect=lumilang_render"]
                         + argv, capture_output=True, text=True)
    if run.returncode != 0:
        sys.exit(f"render under callgrind failed ({run.returncode}): {run.stderr[-1500:]}")
    return ir_minus_flush(out, doc.name)


def measure(exe, name, mhz):
    make, period, *example = SCENARIOS[name]
    ex = example[0] if example else name
    states, doc = make(), EX / ex / f"{ex}.lumi.json"
    with tempfile.TemporaryDirectory() as tmp:
        sweep = ir(exe, doc, states, 2 * period, period, tmp) - ir(exe, doc, states, period, None, tmp)
        rest = 2 * period + IDLE_AFTER_MS
        idle = ir(exe, doc, states, rest + 1000, period, tmp) - ir(exe, doc, states, rest, period, tmp)
    per_s = sweep * 1000 // period
    budget = mhz * 1e6
    return {"scenario": name, "period_ms": period, "sweep_ir_per_s": per_s,
            "sweep_pct": round(100 * per_s / budget, 2), "idle_ir_per_s": idle,
            "idle_pct": round(100 * idle / budget, 2)}


def check(results, base):
    """Each figure in `results` (per scenario, measure()'s dicts) against `base`; the failures."""
    bad = []
    for r in results:
        want = base.get(r["scenario"])
        if want is None:
            bad.append(f"{r['scenario']}: no baseline in {BASELINE.name} (--update writes one)")
            continue
        for key in ("sweep_ir_per_s", "idle_ir_per_s"):
            if r[key] > want[key] * (1 + SLACK):
                bad.append(f"{r['scenario']}: {key} {r[key]:,} is {100 * (r[key] / want[key] - 1):.1f} % over "
                           f"the baseline {want[key]:,} (+{SLACK:.0%} allowed)")
    return bad


def _parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("scenario", nargs="*", help="default: every scenario (--list)")
    ap.add_argument("--mhz", type=float, default=160.0, help="the board's clock (default 160)")
    ap.add_argument("--json", action="store_true", help="one JSON object per line")
    ap.add_argument("--list", action="store_true", help="name the scenarios and exit")
    ap.add_argument("--check", action="store_true", help="fail when a figure is over its baseline")
    ap.add_argument("--update", action="store_true", help="write the figures as the baseline")
    return ap


def _measure_all(a, names):
    exe = clock_faces_render_binary(ROOT, SIZE)
    results = []
    for n in names:
        r = measure(exe, n, a.mhz)
        results.append(r)
        print(json.dumps(r) if a.json else
              f"{n:13} sweep {r['sweep_pct']:6.2f}% ({r['sweep_ir_per_s']:,} Ir/s, "
              f"{r['period_ms']} ms feed)  idle {r['idle_pct']:5.2f}% ({r['idle_ir_per_s']:,} Ir/s)")
    return results


def main():
    ap = _parser()
    a = ap.parse_args()
    if a.list:
        print("\n".join(f"{n}  (period {v[1]} ms)" for n, v in SCENARIOS.items()))
        return 0
    base = json.loads(BASELINE.read_text()) if BASELINE.exists() else {}
    names = a.scenario or (list(base) if a.check else list(SCENARIOS))
    unknown = [n for n in names if n not in SCENARIOS]
    if unknown:
        ap.error(f"unknown scenario(s) {unknown}; --list names them")
    return _finish(a, _measure_all(a, names), base)


def _finish(a, results, base):
    """--update writes the figures as the baseline, --check compares them; the exit status."""
    if a.update:
        base.update({r["scenario"]: {k: r[k] for k in ("sweep_ir_per_s", "idle_ir_per_s")} for r in results})
        BASELINE.write_text(json.dumps(base, indent=2, sort_keys=True) + "\n")
        print(f"wrote {BASELINE.name}: {len(results)} scenario(s)")
    bad = check(results, base) if a.check else []
    if a.check:
        print("\n".join(bad) if bad else f"rate: {len(results)} scenario(s) within the baseline")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
