#!/usr/bin/env python3
"""Build and run test_lumilang_templates.c: UI-58's components rendered from
their definitions through each instance's scope, on the records build.

    python3 panel/test/test_lumilang_templates.py          build and run everything
    python3 panel/test/test_lumilang_templates.py --help   this text

Each listed `lumilang/fixtures/components_*.lumi.json` is rendered from its
template and its `.expanded.json` written out, at a state and then patched to
another: the C side holds the two to the same records, ease slots, state
keys read (in order), patch-or-rebuild, ids, verbs, taps, drags and node
ceiling. Then both draw the
same pixels at 800x480 and 320x240 through lumilang/render_harness
(`python3 lumilang/render_harness/build.py` first). Last, the boundary: a read of
`$`, `set`, `emit`, `id` or `expr` outside lumilang_scope.inc is counted per
file and may not grow past BOUNDARY, so a new read site is seen and routed
through the scope. Exits non-zero on any difference.

@req UI-58
"""
import json
import re
import subprocess

import lumilang_cc as fc

FIXTURES = fc.ROOT / "lumilang" / "fixtures"
RENDER = fc.ROOT / "lumilang" / "render_harness" / "build"
# The fixtures read wholly through the scope so far, each with two states, every
# scoped key distinct and the unscoped twins wrong; the second patches the first.
CASES = {
    "components_keys": (
        {"g": 4, "a.v": 3, "a.name": "alpha", "a.p.w": 5, "a.d.v": 2, "a.lvl": 10, "a.t.n": 5,
         "b.v": 8, "b.name": "beta", "b.p.w": 9, "b.d.v": 7, "b.lvl": 80, "b.t.n": 9,
         "r_0.v": 5, "r_0.name": "r0", "r_0.p.w": 3, "r_0.d.v": 6, "r_0.lvl": 50,
         "r_1.v": 1, "r_1.name": "r1", "r_1.p.w": 12, "r_1.d.v": 4, "r_1.lvl": 0,
         "q_0.v": 2, "q_1.v": 9, "v": 50, "name": "WRONG", "w": 40, "n": 40, "lvl": 60},
        {"g": 4, "a.v": 3, "a.name": "ALPHA", "a.p.w": 5, "a.d.v": 3, "a.lvl": 90, "a.t.n": 11,
         "b.v": 8, "b.name": "beta", "b.p.w": 9, "b.d.v": 9, "b.lvl": 20, "b.t.n": 9,
         "r_0.v": 5, "r_0.name": "r0", "r_0.p.w": 7, "r_0.d.v": 6, "r_0.lvl": 50,
         "r_1.v": 1, "r_1.name": "r1", "r_1.p.w": 12, "r_1.d.v": 1, "r_1.lvl": 100,
         "q_0.v": 2, "q_1.v": 9, "v": 50, "name": "WRONG", "w": 40, "n": 40, "lvl": 60}),
    "components_names": (
        {"a.n": 1, "a.v": 3, "a.items": [{"name": "a0"}, {"name": "a1"}], "r_0.n": 4, "r_0.v": 7,
         "r_0.items": [{"name": "p"}], "r_1.n": 0, "r_1.v": 1, "r_1.items": [], "n": 9, "v": 5,
         "items": [{"name": "WRONG"}]},
        {"a.n": 2, "a.v": 6, "a.items": [{"name": "a0"}, {"name": "a1"}], "r_0.n": 4, "r_0.v": 7,
         "r_0.items": [{"name": "p"}], "r_1.n": 5, "r_1.v": 1, "r_1.items": [], "n": 9, "v": 5,
         "items": [{"name": "WRONG"}]}),
}
# No written-out twin: a param's default that reads the instance's other params (std scale's lengths and label decimals)
# writes out as nested text, past the 255 bytes or 8 levels the panel compiles a value at, and the panel shows such a value
# as written. Each is held to that, so one whose twin compiles again leaves the list. @req UI-58
NO_TWIN = {"audio_mixer", "mixer", "pages", "pages_sheet", "physical_controls", "physical_controls-amp",
           "physical_controls-instruments", "std-instrument"}
# Reads of a scoped string outside lumilang_scope.inc, per file: b2 and b3 take these down.
BOUNDARY = {"lumilang_action.inc": 5, "lumilang_build.inc": 3, "lumilang_drag.inc": 4, "lumilang_image.inc": 1,
            "lumilang_internal.h": 3, "lumilang_prop.inc": 4, "lumilang_shapes.inc": 5}
# Checks the records build fails today, each `doc: check` as test_lumilang_templates.c names it: each must still fail,
# and one that holds again fails the run until its line goes. Reads while patching: the template reads its instances'
# keys more often than the written-out twin (audio_mixer ch1.fader.v 10 against 6, sonos_mixer and pages_sonos s1.vol.v
# 8 against 2, ha_widgets_sliders 9 against 6, pages_snap top.texts 16 against none); std-instrument's twin is past the
# value limits (NO_TWIN). ha_widgets_history: the template reads humid.lit building where its twin reads lit. @req UI-58
KNOWN = [f"{doc}.lumi.json: the same state keys read, patching" for doc in
         ("audio_mixer", "ha_widgets_sliders", "pages_snap", "pages_sonos", "sonos_mixer", "std-instrument")]
KNOWN += ["ha_widgets_history.lumi.json: the same state keys read, in order, building"]
SCOPED_READ = re.compile(r"lumiv_get\([^()]*(?:\([^()]*\))*[^()]*, LUMIK_(?:_|SET|EMIT|ID|EXPR)\)")


def verdict(ok, what, bad):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        bad.append(what)


def pixels(binary, doc, state, size, png, *extra):
    subprocess.run([str(binary), "--doc", str(doc), "--state", str(state), "--size", size, "--out", str(png), *extra],
                   check=True, capture_output=True)
    return png.read_bytes()


def uncompiled(binary, doc, state, png):
    """Whether `doc` at `state` holds a value the panel does not compile, which it then shows as written."""
    shown = subprocess.run([str(binary), "--doc", str(doc), "--state", str(state), "--size", "800x480", "--out", str(png)],
                           check=True, capture_output=True, text=True).stderr
    return "a value that does not compile" in shown


def boundary(bad):
    main = fc.ROOT / "lumilang" / "engine"
    over = []
    for f in sorted([*main.glob("lumilang*.inc"), main / "lumilang.c", main / "lumilang_internal.h"]):
        if f.name != "lumilang_scope.inc":
            n = len(SCOPED_READ.findall(f.read_text()))
            if n > BOUNDARY.get(f.name, 0):
                over.append(f"{f.name} {n} > {BOUNDARY.get(f.name, 0)}")
    verdict(not over, "no new read of `$`, `set`, `emit`, `id` or `expr` outside lumilang_scope.inc"
            + (f": {', '.join(over)}" if over else ""), bad)


EXPAND = fc.EXPAND_JS + """const [out, ...docs] = process.argv.slice(1);
docs.forEach((f, i) => fs.writeFileSync(`${out}/${i}.json`, JSON.stringify(expand(JSON.parse(fs.readFileSync(f)), core).doc)));
"""


def bumped(st):
    """`st` with every number moved by one, to patch what the first state built."""
    if isinstance(st, dict):
        return {k: bumped(v) for k, v in st.items()}
    if isinstance(st, list):
        return [bumped(v) for v in st]
    return st + 1 if isinstance(st, (int, float)) and not isinstance(st, bool) else st


def cases(tmp):
    """(name, template, written out, [state0, state1]) for every fixture and example with `components`."""
    out = [(n, FIXTURES / f"{n}.lumi.json", FIXTURES / f"{n}.expanded.json", list(st)) for n, st in CASES.items()]
    rest = [f for f in sorted(FIXTURES.glob("components_*.lumi.json")) if f.name[:-11] not in CASES]
    rest += fc.example_docs()
    resolved = fc.resolved_docs(rest, tmp)
    fc.node(EXPAND, tmp, *resolved)
    for i, (f, d) in enumerate(zip(rest, resolved)):
        side = f.with_name(f.name.replace(".lumi.json", ".state.json"))
        st = json.loads(side.read_text()) if side.exists() else {}
        out.append((f.name[:-11], d, tmp / f"{i}.json", [st, bumped(st)]))
    return out


def case_lines(tmp, all_cases):
    lines = []
    for name, tpl_doc, wide_doc, states in all_cases:
        paths = [tmp / f"{name}.{i}.state.json" for i in range(2)]
        for p, st in zip(paths, states):
            p.write_text(json.dumps(st))
        lines.append("|".join(map(str, [tpl_doc, wide_doc, *paths])))
    return lines


def compare(tmp, all_cases):
    bad = []
    tool = RENDER / "render_harness"
    for name, tpl_doc, wide_doc, states in all_cases:
        if name in NO_TWIN:
            verdict(tool.exists() and any(uncompiled(tool, wide_doc, tmp / f"{name}.{state}.state.json", tmp / "b.png") for state in range(2))
                    and not any(uncompiled(tool, tpl_doc, tmp / f"{name}.{state}.state.json", tmp / "a.png") for state in range(2)),
                    f"{name}: every value of the template compiles, and its written-out twin is past the panel's value limits (NO_TWIN)", bad)
            continue
        for size in ("800x480", "320x240"):
            same = tool.exists() and all(
                pixels(tool, tpl_doc, tmp / f"{name}.{i}.state.json", size, tmp / "a.png")
                == pixels(tool, wide_doc, tmp / f"{name}.{i}.state.json", size, tmp / "b.png")
                for i in range(2))
            verdict(same, f"{name}: template and written out draw the same pixels at {size}, both states", bad)
        # Mid-ease: the second state at 200 ms, the frame 150 ms into its 300 ms ease: each instance's slot is its own.
        steps = tmp / f"{name}.steps.json"
        steps.write_text(json.dumps(states))
        mid = ("--step-ms", "100", "--tick", "350")
        verdict(tool.exists() and pixels(tool, tpl_doc, steps, "800x480", tmp / "a.png", *mid)
                == pixels(tool, wide_doc, steps, "800x480", tmp / "b.png", *mid),
                f"{name}: the same frame mid-ease, 150 ms into a state change's ease", bad)
    boundary(bad)
    print(f"templates: {len(all_cases)} document(s), {len(bad)} failed "
          "(render_harness; `python3 lumilang/render_harness/build.py` first)")
    return bad


if __name__ == "__main__":
    tmp = fc.tmpdir("templates-")
    all_cases = cases(tmp)
    env = {"LUMILANG_CASES": fc.case_file(tmp, case_lines(tmp, all_cases)), "LUMILANG_KNOWN": "\n".join(KNOWN)}
    raise SystemExit(fc.run_then("test_lumilang_templates", __doc__, lambda: compare(tmp, all_cases), env,
                                 cflags=("-DLUMILANG_READ_TRACE",), records=True))
