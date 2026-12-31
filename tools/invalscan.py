#!/usr/bin/env python3
"""invalscan - which events invalidate far more of the screen than they change, and who asked.

    invalscan.py run OUT.jsonl [--only RE] [-j 2] [--exe RENDER]
    invalscan.py report OUT.jsonl [--top N]
    invalscan.py same BEFORE.jsonl AFTER.jsonl
    invalscan.py check [--exe RENDER]

`run` drives every corpus document (stresscorpus.py: examples, patbench patterns, stress documents) through
host_render's `--inval-script`: steady frames, one state leaf moved and put back at a time, taps on a 4x3
grid, a horizontal and a vertical drag, a theme and the same theme again. Each event is settled and summed
(invalidated union vs changed pixels, frames with >= 90 % of the screen, LVGL's 32-area overflow), then a
full redraw checks it left no stale pixel. Call stacks of each large raw area and each overflowing call are
named from the binary's symbols. `report` lists the events that invalidate >= 90 % of the screen, or more
than 4x the pixels they change (and >= 5 % of the screen more), grouped by cause, and exits 1 on a stale
pixel. `same` compares two runs' panels frame by frame and lists the events whose pixels differ. `check` (CI) runs
the GUARD documents and fails on a frame invalidating >= 90 % of the screen in any event but the open, a scroll
(every pixel of the scroller moves), a theme that recolours 90 % of the screen and the KNOWN ones, on a stale pixel, or on a document whose own patch settles on
a panel a fresh build of the patched state does not draw. Native only: needs `python3 tools/wasmsim/wasmsim.py build` once.

@req UI-92
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import stresscorpus as sc  # noqa: E402

pb = sc.pb   # patbench, as the corpus uses it

# The documents CI holds to it: a full-screen frame in one of their events is a regression unless KNOWN names it.
GUARD = ("ex:turntable_house_v2", "ex:castle_house", "ex:doom_house", "pb:cond_subtree@128", "st:drag_gate", "ex:ha_widgets_header",
         "ex:turntable_house", "ex:room_pixel")   # #3091: a stale patch, and a patch other than a fresh build
KNOWN = {
    ("ex:castle_house", "theme"): "a theme message builds the screen again, and LVGL repaints it whole (#1798)",
    ("ex:doom_house", "theme"): "a theme message builds the screen again, and LVGL repaints it whole (#1798)",
    ("ex:turntable_house_v2", "theme"): "a theme message builds the screen again, and LVGL repaints it whole (#1798)",
    ("ex:turntable_house", "theme"): "a theme message builds the screen again, and LVGL repaints it whole (#1798)",
    ("ex:room_pixel", "theme"): "a theme message builds the screen again, and LVGL repaints it whole (#1798)",
    ("ex:ha_widgets_header", "patch:own"): "a layer shown or dismissed builds the screen again (#1180)",
    ("ex:ha_widgets_header", "patch:own-back"): "a layer shown or dismissed builds the screen again (#1180)",
    ("ex:ha_widgets_header", "patch:alert.up"): "a layer shown or dismissed builds the screen again (#1180)",
    ("ex:ha_widgets_header", "patch:alert.up-back"): "a layer shown or dismissed builds the screen again (#1180)",
}
THEME = {"seed": "#03a9f4", "mode": "dark", "colors": {"bg": "#111111", "surface-1": "#1c1c1c", "fg": "#e1e1e1"}}
LEAVES = 24
PLUMBING = re.compile(r"^(lv_event|event_send|lv_obj_send_event|lv_display_send_event|lv_inv_area|invalidate_area_core"
                      r"|lv_obj_invalidate|obj_invalidate|inv_|backtrace)")


def leaves(st, path=()):
    for k, v in st.items():
        if isinstance(v, dict):
            yield from leaves(v, path + (k,))
        elif isinstance(v, (bool, int, float)):
            yield path + (k,), v


def moved(st, path):
    out = json.loads(json.dumps(st))
    d = out
    for k in path[:-1]:
        d = d[k]
    v = d[path[-1]]
    d[path[-1]] = (not v) if isinstance(v, bool) else (1 - v if v in (0, 1) else v + 1)
    return out


def script(doc, st, patch):
    """(lines, labels): the events a document is put through."""
    w, h = (int(v) for v in pb.SIZE.split("x"))
    ev = [("frames 10", "tick")]
    if patch != st:
        ev += [(f"patch {json.dumps(patch)}", "patch:own"), (f"patch {json.dumps(st)}", "patch:own-back")]
    for path, _ in list(leaves(st))[:LEAVES]:
        name = ".".join(path)
        ev += [(f"patch {json.dumps(moved(st, path))}", f"patch:{name}"), (f"patch {json.dumps(st)}", f"patch:{name}-back")]
    for r in range(3):
        for c in range(4):
            ev.append((f"tap {w * (2 * c + 1) // 8} {h * (2 * r + 1) // 6}", f"tap:{c},{r}"))
    if '"drag"' in Path(doc).read_text() or '"scroll' in Path(doc).read_text():
        ev += [(f"drag {w // 8} {h // 2} {w * 7 // 8} {h // 2} 16", "drag:h"), (f"drag {w // 2} {h * 7 // 8} {w // 2} {h // 8} 16", "drag:v")]
    ev += [(f"theme {json.dumps(THEME)}", "theme"), (f"theme {json.dumps(THEME)}", "theme:same"), ("frames 10", "tick:end")]
    return [e[0] for e in ev], [e[1] for e in ev]


def text_symbols(path):
    out = subprocess.run(["nm", "-C", "--defined-only", str(path)], capture_output=True, text=True, check=True).stdout
    return sorted((int(a, 16), n) for a, t, n in (ln.split(" ", 2) for ln in out.splitlines() if ln.count(" ") >= 2)
                  if t.lower() == "t")


def symbols(exe):
    """The executable's text symbols, and LVGL's when it is a shared object (tier 2), each as (anchor, addresses, names)."""
    tables = [("inv_cb", text_symbols(exe))]
    ldd = subprocess.run(["ldd", str(exe)], capture_output=True, text=True, check=True).stdout
    so = re.search(r"(\S*liblvgl\S*\.so)\s", ldd)
    if so:
        tables.append(("lv_inv_area", text_symbols(so.group(1))))
    return [(next(a for a, n in t if n == anchor), [a for a, _ in t], [n for _, n in t]) for anchor, t in tables]


def name_of(syms, off, lvgl_at):
    """The function an offset from inv_cb falls in: the executable's, else LVGL's shared object's."""
    import bisect
    for k, (anchor, addrs, names) in enumerate(syms):
        at = anchor + off - (lvgl_at if k else 0)
        i = bisect.bisect_right(addrs, at - 1) - 1
        if 0 <= i < len(addrs) - 1:
            return names[i]
    return "?"


def inval(exe, d, st, lines):
    """host_render's run of `lines` as an --inval-script over document `d` built in state `st`."""
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
        f.write("\n".join(lines) + "\n")
    args = [str(exe), "--size", pb.SIZE, "--dpi", "150", "--partial", "--no-tree", "--doc", str(d),
            "--state", json.dumps(st), "--phases", "2", "--inval-script", f.name]
    r = subprocess.run(args, capture_output=True, text=True, env={**os.environ, "LUMILANG_THEME": "hearth-dark"})
    Path(f.name).unlink()
    return r


def run_one(exe, syms, item):
    name, d, st, patch, _ = item
    lines, labels = script(d, st, patch)
    r = inval(exe, d, st, lines)
    if r.returncode or "@@INVEV" not in r.stderr:
        return [{"doc": name, "error": f"rc {r.returncode}: " + re.sub(r"@@INV.*\n", "", r.stdout + r.stderr)[-300:]}]
    rows, fbs = [], []
    for kind, m in re.findall(r"^@@(INV|INVEV) (\{.*\})$", r.stderr, re.M):
        e = json.loads(m)
        if kind == "INV":
            fbs.append(e["fb"])
            continue
        e["doc"], e["label"], e["fb"], fbs = name, labels[e["step"]], fbs, []   # every drawn frame's panel
        for s in e["stacks"]:
            s["fns"] = [name_of(syms, o, e.get("lvgl_at", 0)) for o in s.pop("pc")]
        rows.append(e)
    return rows


def fresh(exe, item):
    """None, or why the panel a document's own patch settles on is not what a fresh build of the patched state draws at
    the same clock: a patch that read the state it replaced (#3091). Settled 60 frames more, so an ease has landed."""
    name, d, st, patch, _ = item
    if patch == st:
        return None
    ev = lambda r: [json.loads(m) for m in re.findall(r"^@@INVEV (\{.*\})$", r.stderr, re.M)]  # noqa: E731
    patched = ev(inval(exe, d, st, ["frames 10", f"patch {json.dumps(patch)}", "frames 60"]))
    built = ev(inval(exe, d, patch, [f"frames {sum(e['frames'] for e in patched)}"])) if len(patched) == 3 else []
    if not built:
        return f"{name} patch:own: the patched or the fresh run did not finish"
    return None if built[-1]["end"] == patched[-1]["end"] else \
        f"{name} patch:own: the patched panel is not what a fresh build of the patched state draws"


def cause(stack):
    """The first caller past LVGL's invalidation plumbing, and the LumiLang function nearest it."""
    fns = [f for f in stack["fns"] if not PLUMBING.match(f)]
    lumilang = next((f for f in fns if f.startswith(("lumilang", "fp_", "gate", "build", "shape", "rec_", "paint", "layer"))
                  or not f.startswith("lv_")), "?")
    return f"{stack['why']}:{fns[0] if fns else '?'}<{lumilang}"


def scrolled(e):
    """A scroll moves every visible pixel of its scroller: its full repaint is legitimate (scroll-copy is a lever of its
    own, not a bug, and it covers what else the step repaints). True when a large area of the event came from one."""
    return any("lv_obj_scroll_by_raw" in s["fns"] for s in e["stacks"])


def themed(event):
    """A theme that recolours at least 90 % of the screen (its ground) repaints it whole by right; one that changes less does not."""
    return event["label"] == "theme" and event["changed_px"] * 10 >= event["screen_px"] * 9


def flagged(e):
    scr, drew = e["screen_px"], max(1, e["drew"])
    over = e["union_px"] > 4 * e["changed_px"] and e["union_px"] - e["changed_px"] >= scr * drew // 20
    return e["full"] > 0 or over


def native(exe=None):
    """--exe, else the tier-2 render CI's step builds (`harness.py render clock-faces`; other sets' are built beside it
    with other flags), else wasmsim's native build."""
    t2 = ROOT / "plugin" / "host" / "build" / "t2" / "t2-clock-faces" / "render"
    exe = Path(exe) if exe else t2 if t2.exists() else ROOT / "tools" / "wasmsim" / "build" / "native" / "render"
    if not exe.exists():
        sys.exit(f"invalscan: no {exe}: `python3 plugin/host/harness.py render clock-faces --no-tree` builds one")
    return exe


def checked(r):
    """Whether a guarded event passes: no full-screen frame unless a scroll or KNOWN, no stale pixel; says why not."""
    ok = True
    if r["full"] and not (KNOWN.get((r["doc"], r["label"])) or scrolled(r) or themed(r)):
        causes = sorted({cause(st) for st in r["stacks"]}) or ["LVGL's 32 areas overflowed" if r["overflow"] else "many areas"]
        print(f"invalscan: {r['doc']} {r['label']}: {r['full']} frame(s) invalidate the whole screen "
              f"({r['union_px']:,} px for {r['changed_px']:,} changed): {' ; '.join(causes)}")
        ok = False
    elif (r["doc"], r["label"]) in KNOWN and not r["full"]:
        print(f"invalscan: {r['doc']} {r['label']} no longer repaints the whole screen: drop it from KNOWN")
    if r["stale_off_edge"]:
        print(f"invalscan: {r['doc']} {r['label']}: {r['stale_off_edge']} px changed that no invalidation reached")
        ok = False
    return ok


def guarded(exe, syms, j):
    """The GUARD documents' event rows, and why each whose own patch is not a fresh build is not."""
    only = "^(" + "|".join(re.escape(g) for g in GUARD) + ")$"
    with tempfile.TemporaryDirectory(prefix="invalscan-") as tmp:
        items = sc.corpus(tmp, only)
        if len(items) != len(GUARD):
            sys.exit(f"invalscan: GUARD names {len(GUARD)} documents, the corpus has {len(items)} of them")
        with ThreadPoolExecutor(j) as ex:
            rows = [r for rs in ex.map(lambda it: run_one(exe, syms, it), items) for r in rs]
            return rows, [w for w in ex.map(lambda it: fresh(exe, it), items) if w]


def cmd_check(a):
    exe = native(a.exe)
    rows, unlike = guarded(exe, symbols(exe), a.j)
    bad = [r for r in rows if "error" in r]
    for r in bad:
        print(f"invalscan: {r['doc']} did not run: {r['error'][-200:]}")
    rows = [r for r in rows if "error" not in r]
    bad += [r for r in rows if not checked(r)] + unlike
    for w in unlike:
        print(f"invalscan: {w}")
    print(f"invalscan: {len(rows)} events over {len(GUARD)} documents, {len(bad)} failing")
    return 1 if bad or not rows else 0


def cmd_run(a):
    exe = native(a.exe)
    syms = symbols(exe)
    with tempfile.TemporaryDirectory(prefix="invalscan-") as tmp, open(a.out, "w") as out:
        items = sc.corpus(tmp, a.only)
        with ThreadPoolExecutor(a.j) as ex:
            for rows in ex.map(lambda it: run_one(exe, syms, it), items):
                for row in rows:
                    out.write(json.dumps(row) + "\n")
                    out.flush()
                bad = [r for r in rows if "error" not in r and flagged(r)]
                print(f"{rows[0]['doc']}: {len(rows)} events, {len(bad)} flagged", file=sys.stderr, flush=True)
    return 0


def evclass(label):
    return label.split(":")[0]


def report_classes(rows):
    cls = defaultdict(lambda: [0, 0, 0, 0, 0])   # events, frames drawn, union, changed, full frames
    for r in rows:
        c = cls[evclass(r["label"])]
        c[0] += 1; c[1] += r["drew"]; c[2] += r["union_px"]; c[3] += r["changed_px"]; c[4] += r["full"]
    print("| event | n | frames drawn | invalidated px | changed px | waste | full frames |\n|---|---|---|---|---|---|---|")
    for k, (n, dr, u, ch, fu) in sorted(cls.items()):
        print(f"| {k} | {n} | {dr} | {u:,} | {ch:,} | {u / max(1, ch):.1f}x | {fu} |")


def report_causes(rows, top):
    groups = defaultdict(list)
    for r in rows:
        if flagged(r):
            key = sorted({cause(s) for s in r["stacks"]}) or ["(many small areas, no overflow)" if not r["overflow"] else "o:?"]
            groups[(evclass(r["label"]), " ; ".join(key))].append(r)
    print("\n| event | cause (first caller < LumiLang caller) | n | docs | full frames | invalidated / changed px |\n|---|---|---|---|---|---|")
    for (ev, key), rs in sorted(groups.items(), key=lambda kv: -sum(r["union_px"] - r["changed_px"] for r in kv[1]))[:top]:
        docs = sorted({r["doc"] for r in rs})
        print(f"| {ev} | {key} | {len(rs)} | {', '.join(docs[:4])}{' +' + str(len(docs) - 4) if len(docs) > 4 else ''} | "
              f"{sum(r['full'] for r in rs)} | {sum(r['union_px'] for r in rs):,} / {sum(r['changed_px'] for r in rs):,} |")


def cmd_report(a):
    rows = [json.loads(ln) for ln in open(a.jsonl)]
    errs = [r for r in rows if "error" in r]
    rows = [r for r in rows if "error" not in r]
    report_classes(rows)
    report_causes(rows, a.top)
    stale = [r for r in rows if r["stale_off_edge"]]
    for r in stale:
        print(f"STALE {r['doc']} {r['label']}: {r['stale_off_edge']} px no invalidation reached", file=sys.stderr)
    for r in errs:
        print(f"ERROR {r['doc']}: {r['error'][-160:]!r}", file=sys.stderr)
    return 1 if stale else 0


def cmd_same(a):
    """Events whose panel differs between two runs once settled (--strict: any drawn frame's); fewer refreshes are
    fine when the panel they leave matches."""
    def load(p):
        return {(r["doc"], r["step"]): r for r in map(json.loads, open(p)) if "error" not in r}
    b, f = load(a.before), load(a.after)
    diff = [k for k in b if k in f and (b[k]["end"] != f[k]["end"] or (a.strict and b[k]["fb"] != f[k]["fb"]))]
    for k in diff:
        print(f"DIFF {k[0]} {b[k]['label']}: {len(b[k]['fb'])} vs {len(f[k]['fb'])} frames")
    print(f"invalscan: {len(b)} events, {len(diff)} with other pixels, {len(set(b) ^ set(f))} not in both")
    return 1 if diff or set(b) ^ set(f) else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("out")
    r.add_argument("--only")
    r.add_argument("-j", type=int, default=2)
    r.add_argument("--exe")
    p = sub.add_parser("report")
    p.add_argument("jsonl")
    p.add_argument("--top", type=int, default=40)
    q = sub.add_parser("same")
    q.add_argument("before")
    q.add_argument("after")
    q.add_argument("--strict", action="store_true", help="every frame, not the last of each event")
    c = sub.add_parser("check")
    c.add_argument("--exe")
    c.add_argument("-j", type=int, default=2)
    a = ap.parse_args(argv)
    return {"run": cmd_run, "report": cmd_report, "same": cmd_same, "check": cmd_check}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
