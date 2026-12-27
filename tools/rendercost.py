#!/usr/bin/env python3
"""rendercost - what one LumiLang document costs, phase by phase, on every tier
the renderer runs on without a board.

    rendercost.py run [DOC ...] [--reps 5] [--frames 60] [--tiers native,callgrind,wamr,node,meter,chrome,pixels] [--json OUT]
    rendercost.py list
    rendercost.py record [DOC ...] [--sizes 480x320,800x480] [--tiers callgrind,meter] [--pr N]
    rendercost.py inval [DOC ...] [--band-lines N]

Phases (host_render.c `--phases`): parse (the device's 640-byte pieces into
the luminode tree), build (lumilang_load_parsed), draw (the first full refresh),
patch (lumilang_patch with one key changed; `--message`: that key alone, merged into the
state held as a board merges a patch message) and the 30 frames after it
(`settle`), then N steady frames at the board's 33 ms period. The flush is a
no-op in every tier: a board's is DMA. Partial rendering into 40-line bands,
as panel_display.c does.

Tiers and what each figure is:
  native     x86-64 wall time, -Os, median of --reps runs      [meas, host]
  callgrind  x86-64 Ir per phase, inclusive of the ph_* symbol  [meas, host]
  wamr       wasm32 pool and heap (cmp_heap: requested bytes,   [meas, wasm32 = target sizes]
             no TLSF header); WAMR interpreter time is not reported
  meter      wasm32 instructions per phase (wasmmeter scopes)  [meas, wasm32]
  pixels     pixels rasterised by the first draw and a patch's redraw, by kind and in calls, against the screen and the area
             flushed; est_instr is [I] guidance, not a count (the engine's pixel meter, lumilang_debug.h)  [meas, host]
  node       wall time of the docs renderer in V8, median      [meas, docs tier]
  chrome     the same in headless Chrome                        [meas, docs tier]
No tier here is a board: an instruction is not a cycle, and a host
millisecond is not an esp32s3 millisecond.

`inval` reports what each patch's refreshes redraw (`host_render.c --inval`): LVGL's invalidations,
the areas left after its join and the bands they are cut into, against the pixels that changed; it
exits 1 when a full redraw changes a pixel no band's border touches, a pixel no invalidation reached.

`record` appends open (parse+build+draw), patch (with its settle frames) and the
mean steady frame of each RECORDED document at each size to
benchmarks/render-cost-history.csv: counts only, never re-sorted (#1606).
Rows of tier qemu-c3 / qemu-s3 are the same phases counted by QEMU -icount on a lab bench (c3 with a 96 KB pool).

@req MEA-3
"""
import argparse
import csv
import json
import os
import re
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "lumilang"))
sys.path.insert(0, str(ROOT / "tools" / "wasmsim"))
import libdoc  # noqa: E402  a `use` of lumilang/lib/ inlined, as every renderer caller does (FMT-5)

EX = ROOT / "lumilang" / "examples"
HISTORY = ROOT / "benchmarks" / "render-cost-history.csv"
RECORDED = ("instrument_radar", "instrument_ais", "instrument_attitude")
RECORD_SIZES = "480x320,800x480"
RECORD_FRAMES = 30
RECORD_VERSION = "1"
RECORD_COLUMNS = ["commit", "commit_date", "subject", "pr", "tier", "doc", "size",
                  "open", "parse", "build", "draw", "patch", "steady", "tool_version"]
WASMSIM = ROOT / "tools" / "wasmsim"
BUILD = WASMSIM / "build"
NATIVE = BUILD / "native" / "render"
PHASES = ("parse", "build", "draw", "patch")
PIXEL_KEYS = ("raster_px", "raster_calls", "overdraw", "flushed_px", "vs_flushed", "flat", "blend", "masked", "kernel", "poly", "image",
              "text", "other", "kernel_share", "est_instr")
FRAMES = ("intro", "settle", "steady")
SYMS = {"parse": "ph_parse", "build": "ph_build", "draw": "ph_draw", "patch": "ph_patch",
        "intro": "ph_intro", "settle": "ph_settle", "steady": "ph_steady", "theme": "ph_theme"}
ENV = {**os.environ, "LUMILANG_THEME": "hearth-dark"}

# name: (document, state file, patched key, new value, size). The key is one the
# document draws from: a reading for the houses, the spin for the turntable.
DOCS = {
    "ha_widgets_header": ("ha_widgets_header/ha_widgets_header", "", "kitchen.on", 0, "480x320"),
    "ha_widgets_light": ("ha_widgets_light/ha_widgets_light", "", "desk.v", 30, "480x320"),
    "living_room": ("living_room/living_room", "-evening", "lamp1", 0, "480x320"),
    "mixer": ("mixer/mixer", "", "fader", 40, "480x320"),
    "audio_mixer": ("audio_mixer/audio_mixer", "", "ch1.fader.v", -6, "800x480"),
    "gaudi_house": ("gaudi_house/gaudi_house", "", "home_kw", 3.1, "480x320"),
    "lichtenstein_house": ("lichtenstein_house/lichtenstein_house", "", "home_kw", 3.1, "480x320"),
    "castle_house": ("castle_house/castle_house", "", "home_kw", 3.1, "480x320"),
    "voxel_house": ("voxel_house/voxel_house", "", "home_kw", 3.1, "480x320"),
    "diorama_house": ("diorama_house/diorama_house", "", "home_kw", 3.1, "480x320"),
    "kusama_house": ("kusama_house/kusama_house", "", "home_kw", 3.1, "480x320"),
    "turntable_house": ("turntable_house/turntable_house", "", "yaw", 30, "480x320"),
    "turntable_house:view": ("turntable_house/turntable_house", "", "view", 1, "480x320"),
    "turntable_house_v2": ("turntable_house_v2/turntable_house_v2", "", "yaw", 30, "480x320"),
    "turntable_house_v2:view": ("turntable_house_v2/turntable_house_v2", "", "view", 1, "480x320"),
    "turntable_house_3d": ("turntable_house_3d/turntable_house_3d", "", "yaw", 30, "480x320"),
    "turntable_house_3d:view": ("turntable_house_3d/turntable_house_3d", "", "view", 1, "480x320"),
    "instrument_radar": ("instrument_radar/instrument_radar", "", "tgt_rng", [1.6, 3.3, 4.2, -1, -1, -1, -1, -1], "480x320"),
    "instrument_ais": ("instrument_ais/instrument_ais", "", "range", 1.5, "480x320"),
    "instrument_ais:up": ("instrument_ais/instrument_ais", "", "up", 0, "480x320"),
    "instrument_attitude": ("instrument_attitude/instrument_attitude", "", "roll", -0.4, "480x320"),
    "press_track": ("press_track/press_track", "", "hr", 14, "480x320"),   # the hour a finger scrubs to
    "flight_controls": ("flight_controls/flight_controls", "", "roll", 25, "480x320"),   # the stick banks the whole dial
    "room_scene": ("room_scene/room_scene", "", "lamp.on", 0, "480x320"),
    "room_scene:blind": ("room_scene/room_scene", "", "blind.position", 50, "480x320"),
    "room_glass": ("room_glass/room_glass", "", "lamp.on", 0, "480x320"),   # its glow switches by a look, no rebuild
    "room_glass:blind": ("room_glass/room_glass", "", "blind.position", 50, "480x320"),   # eased: 600 ms of frames
    "ha_concepts": ("ha_concepts/ha_concepts", "", "ml.on", 0, "480x320"),   # a 300 ms fade over translucent layers
    "ha_concepts-glass-home-480": ("ha_concepts/ha_concepts-glass-home-480", "", "gl.on", 0, "480x320"),
    "sprinklers": ("sprinklers/sprinklers", "", "switch.popup_n", 1, "480x320"),   # a head starts: its spray and patch
    "sprinklers:valve": ("sprinklers/sprinklers", "", "valve.drip", 1, "480x320"),   # a zone opens: pipe flow, a drip line
    "torture_home": ("torture_home/torture_home", "", "e.pv_power", 2.0, "800x600"),   # every card kind on one page
    "clock-face": ("clock-face/clock-face", "", "sec_n", 55, "480x320"),   # the second hand steps
    "torture_home:kitchen": ("torture_home/torture_home", "", "ow.kitchen.on", 0, "480x320"),   # one card switch
    "pages_overview": ("pages_overview/pages_overview", "", "kitchen.on", 0, "480x320"),
    "pages_sheet": ("pages_sheet/pages_sheet", "", "more", 1, "480x320"),   # the sheet shows its second part
}
# A document drawn in its own theme: the theme message sent before it, as the panel's host does.
THEMES = {"ha_concepts": "ha_concepts/ha_concepts-enamel-dark", "ha_concepts-glass-home-480": "ha_concepts/ha_concepts-lumen-dark"}


def doc_args(name, size=None, message=False):
    stem, variant, key, value, own = DOCS[name]
    size = size or own
    into = Path(tempfile.gettempdir()) / "rendercost"
    into.mkdir(exist_ok=True)
    doc = Path(libdoc.resolved_path(EX / f"{stem}.lumi.json", into))
    sp = EX / f"{stem}{variant}.state.json"
    if not sp.exists():   # one state file serves a family of documents (ha_concepts)
        sp = EX / stem.split("/")[0] / f"{stem.split('/')[0]}{variant}.state.json"
    state = json.loads(sp.read_text()) if sp.exists() else {}
    if key not in state or state[key] == value:   # a key the state lacks patches nothing the document reads
        raise SystemExit(f"rendercost: {name}: {key}={value} is not a change to {sp.name}")
    again = dict(state, **{key: value})
    theme = ["--theme-msg", (EX / f"{THEMES[name]}.theme.json").read_text()] if name in THEMES else []
    # `message`: the patch a board takes, the changed key alone merged into the state it holds, not a whole new state.
    change = ["--again-patch", json.dumps({key: value})] if message else ["--again-state", json.dumps(again)]
    return doc, custom_args(size, state, change, theme)


def custom_args(size, state, change=(), extra=()):
    """host_render's flags for any document opened at `state`; `change` is its --again-state or --again-patch pair."""
    return ["--size", size, "--dpi", "150", "--partial", "--no-tree", *extra, "--state", json.dumps(state), *change]


def run(argv, **kw):
    """`argv`'s output; a failed command stops the run rather than reading as data (CI-14)."""
    r = subprocess.run(argv, capture_output=True, text=True, **kw)
    if r.returncode:
        raise SystemExit(f"rendercost: {argv[0]} exited {r.returncode}:\n{(r.stdout + r.stderr)[-800:]}")
    return r


def phases_line(text):
    m = re.search(r"^@@PHASES (\{.*\})$", text, re.M)
    if not m:
        raise SystemExit(f"rendercost: no @@PHASES line:\n{text[-800:]}")
    return json.loads(m.group(1))


def run_native(doc, args, frames):
    r = run([str(NATIVE), *args, "--doc", str(doc), "--phases", str(frames)], env=ENV)
    return phases_line(r.stdout + r.stderr)


def wall_ms(rows):
    """Median over runs of each phase, and of each frame series' median and max."""
    out = {p: statistics.median(r[p]["ns"] for r in rows) / 1e6 for p in PHASES if p in rows[0]}
    for f in FRAMES:
        if f in rows[0]:
            out[f + "_med"] = statistics.median(r[f]["med_ns"] for r in rows) / 1e6
            out[f + "_max"] = statistics.median(r[f]["max_ns"] for r in rows) / 1e6
            out[f + "_drew_med"] = statistics.median(r[f]["drew_med_ns"] for r in rows) / 1e6
            out[f + "_drew"] = rows[0][f]["drew"]
    return out


def tier_native(doc, args, a):
    return wall_ms([run_native(doc, args, a.frames) for _ in range(a.reps)])


def tier_callgrind(doc, args, a):
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "cg.out"
        r = run(["valgrind", "--tool=callgrind", f"--callgrind-out-file={out}",
                 str(NATIVE), *args, "--doc", str(doc), "--phases", str(a.frames)], env=ENV)
        ph = phases_line(r.stdout)
        ann = run(["callgrind_annotate", "--inclusive=yes", "--threshold=100", str(out)]).stdout
    ir = {}
    for p, sym in SYMS.items():
        m = re.search(rf"^\s*([\d,]+) \([^)]*\)\s+\S*:{sym}\b", ann, re.M)
        if m:
            ir[p] = int(m.group(1).replace(",", ""))
    for f in FRAMES:   # per frame, and per frame that drew
        if f in ir and f in ph:
            ir[f + "_per_frame"] = ir[f] / ph[f]["n"]
    return ir


def tier_wamr(doc, args, a):
    r = run([str(BUILD / "wasmrun"), "--dir", str(ROOT), "--dir", str(BUILD), "--", str(BUILD / "render.wasm"),
             *args, "--doc", str(doc), "--phases", "4"], env=ENV)
    ph = phases_line(r.stdout + r.stderr)
    keep = {k: ph[k] for k in ("nodes", "records", "draw_px", "patch_rebuilt")}
    for p in PHASES + ("end",):
        if p in ph:
            keep[p] = {k: v for k, v in ph[p].items() if k != "ns"}
    return keep


NODE_RUNNER = r"""
import { readFileSync } from "node:fs";
import { run } from "%(wasi)s";
import { createMeter } from "%(meter)s";
const [wasm, doc, reps, ...args] = process.argv.slice(2);
const mod = await WebAssembly.compile(readFileSync(wasm));
const bytes = readFileSync(doc);
for (let i = 0; i < Number(reps); i++) {
    const meter = createMeter(mod);
    const out = await run(mod, { args: ["render", ...args, "--doc", "/doc.lumi.json"],
        env: ["LUMILANG_THEME=hearth-dark"], files: new Map([["doc.lumi.json", bytes]]), meter });
    const line = out.stdout.split("\n").find((l) => l.startsWith("@@PHASES "));
    if (!line) { console.error(out.stderr.slice(-800)); process.exit(3); }
    console.log(line);
    if (meter) console.log("@@METER " + JSON.stringify(meter.read().scopes));
}
"""


def node_script(tmp):
    p = Path(tmp) / "runner.mjs"
    p.write_text(NODE_RUNNER % {"wasi": ROOT / "tools/websim/wasi.js", "meter": ROOT / "tools/websim/meter.js"})
    return p


def tier_node(doc, args, a):
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run(["node", str(node_script(tmp)), str(BUILD / "render.wasm"), str(doc),
                            str(a.reps), *args, "--phases", str(a.frames)], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f"rendercost: node: {r.stderr[-800:]}")
    rows = [json.loads(m) for m in re.findall(r"^@@PHASES (\{.*\})$", r.stdout, re.M)]
    return wall_ms(rows)


def metered_module():
    out = BUILD / "render.phases.meter.wasm"
    src = BUILD / "render.wasm"
    if not out.exists() or out.stat().st_mtime < src.stat().st_mtime:
        scopes = [x for s in SYMS.values() for x in ("--scope", s)]
        subprocess.run([sys.executable, str(WASMSIM / "wasmmeter.py"), str(src), str(out), *scopes], check=True)
    return out


def tier_meter(doc, args, a):
    mod = metered_module()
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run(["node", str(node_script(tmp)), str(mod), str(doc), "1", *args,
                            "--phases", str(a.frames)], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f"rendercost: meter: {r.stderr[-800:]}")
    ph = phases_line(r.stdout)
    sc = json.loads(re.search(r"^@@METER (\{.*\})$", r.stdout, re.M).group(1))
    out = {p: sc[s] for p, s in SYMS.items() if s in sc}
    for f in FRAMES:
        if f in out and f in ph:
            out[f + "_per_frame"] = out[f] / ph[f]["n"]
    return out


CHROME_PAGE = """<!doctype html><script type="module">
import { run } from "/wasi.js";
const q = new URLSearchParams(location.search);
const args = JSON.parse(q.get("args")), reps = Number(q.get("reps"));
const mod = await WebAssembly.compile(await (await fetch("/render.wasm")).arrayBuffer());
const doc = new Uint8Array(await (await fetch("/doc.lumi.json")).arrayBuffer());
const lines = [];
for (let i = 0; i < reps; i++) {
  const out = await run(mod, { args: ["render", ...args, "--doc", "/doc.lumi.json"],
      env: ["LUMILANG_THEME=hearth-dark"], files: new Map([["doc.lumi.json", doc]]) });
  lines.push(out.stdout.split("\\n").find((l) => l.startsWith("@@PHASES ")) || out.stderr.slice(-400));
}
window.RESULT = lines;
</script>"""

CHROME_DRIVER = r"""
import { createServer } from "node:http";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
const puppeteer = createRequire(process.env.NODE_PATH + "/x")("puppeteer-core");
const [wasi, wasm, doc, page, reps, args] = process.argv.slice(2);
const files = { "/wasi.js": [wasi, "text/javascript"], "/render.wasm": [wasm, "application/wasm"],
  "/doc.lumi.json": [doc, "application/json"], "/": [page, "text/html"] };
const server = createServer((req, res) => {
  const f = files[new URL(req.url, "http://x").pathname];
  if (!f) { res.writeHead(404).end(); return; }
  res.writeHead(200, { "content-type": f[1], "cross-origin-opener-policy": "same-origin",
    "cross-origin-embedder-policy": "require-corp" });
  res.end(readFileSync(f[0]));
});
await new Promise((r) => server.listen(0, "127.0.0.1", r));
const browser = await puppeteer.launch({ executablePath: process.env.CHROME,
  args: ["--no-sandbox", "--headless=new"], protocolTimeout: 900000 });
const p = await browser.newPage();
await p.goto(`http://127.0.0.1:${server.address().port}/?reps=${reps}&args=${encodeURIComponent(args)}`);
await p.waitForFunction("window.RESULT", { timeout: 900000, polling: 500 });
for (const l of await p.evaluate("window.RESULT")) console.log(l);
await browser.close();
server.close();
"""


def tier_chrome(doc, args, a):
    with tempfile.TemporaryDirectory() as tmp:
        page = Path(tmp) / "index.html"
        page.write_text(CHROME_PAGE)
        drv = Path(tmp) / "drive.mjs"
        drv.write_text(CHROME_DRIVER)
        r = run(["node", str(drv), str(ROOT / "tools/websim/wasi.js"), str(BUILD / "render.wasm"),
                 str(doc), str(page), str(a.reps), json.dumps(args + ["--phases", str(a.frames)])],
                env={**os.environ, "CHROME": os.environ.get("CHROME", "/opt/tinylab/chrome/chrome")})
    rows = [json.loads(m) for m in re.findall(r"^@@PHASES (\{.*\})$", r.stdout, re.M)]
    if not rows:
        raise SystemExit(f"rendercost: chrome: {r.stdout[-400:]} {r.stderr[-800:]}")
    return wall_ms(rows)


def record_row(ph):
    """One tier's phases as history counts: open, patch with its settle frames, the mean steady frame."""
    row = {k: int(ph[k]) for k in ("parse", "build", "draw")}
    row.update(open=sum(row.values()), patch=int(ph.get("patch", 0)) + int(ph.get("settle", 0)),
               steady=int(round(ph.get("steady_per_frame", 0))))
    return row


def cmd_record(a):
    sys.path.insert(0, str(ROOT / "tools"))
    from patbench import meta   # the same commit/PR columns as pattern-history.csv
    m = meta(pr=a.pr or "")
    new = not HISTORY.exists()
    run_a = argparse.Namespace(frames=RECORD_FRAMES, reps=1)
    n = 0
    with open(HISTORY, "a", newline="") as f:
        w = csv.DictWriter(f, RECORD_COLUMNS)
        if new:
            w.writeheader()
        for name in a.docs or RECORDED:
            for size in a.sizes.split(","):
                doc, args = doc_args(name, size)
                for t in a.tiers.split(","):
                    row = {**m, "tier": t, "doc": name, "size": size, "tool_version": RECORD_VERSION,
                           **record_row(TIERS[t](doc, args, run_a))}
                    w.writerow(row)
                    f.flush()
                    print(json.dumps({k: row[k] for k in RECORD_COLUMNS[4:-1]}), flush=True)
                    n += 1
    print(f"rendercost: {n} rows appended to {HISTORY.name}")
    return 0


INVAL_SUM = ("raw", "raw_union_px", "areas", "area_px", "bands", "changed_px", "changed_bbox_px")


def inval_summary(rows, ph):
    """The patch's settle refreshes (phase 2) summed, and the stale pixels a full redraw found after them."""
    s = [r for r in rows if r["phase"] == 2]
    out = {k: sum(r[k] for r in s) for k in INVAL_SUM}
    out.update(refreshes=len(s), stale_px=ph["stale_px"], stale_off_edge=ph["stale_off_edge"])
    return out


def cmd_inval(a):
    print("| doc | refreshes | raw | areas | area px | per refresh | bands | changed px | changed bbox | stale (off edge) |")
    print("|---|---|---|---|---|---|---|---|---|---|")
    missed = 0
    for name in a.docs or list(DOCS):
        doc, args = doc_args(name)
        extra = ["--band-lines", str(a.band_lines)] if a.band_lines is not None else []
        r = run([str(NATIVE), *args, *extra, "--doc", str(doc), "--phases", "2", "--inval"], env=ENV)
        rows = [json.loads(m) for m in re.findall(r"^@@INV (\{.*\})$", r.stderr, re.M)]
        t = inval_summary(rows, phases_line(r.stdout))
        w, h = (int(v) for v in args[args.index("--size") + 1].split("x"))
        print(f"| {name} | {t['refreshes']} | {t['raw']} | {t['areas']} | {t['area_px']} | "
              f"{100 * t['area_px'] / max(1, t['refreshes']) / (w * h):.1f}% | {t['bands']} | {t['changed_px']} | {t['changed_bbox_px']} | "
              f"{t['stale_px']} ({t['stale_off_edge']}) |", flush=True)
        missed += t["stale_off_edge"]
    return 1 if missed else 0


def pixel_keys(phases):
    """The pixel meter's figures of one @@PHASES line, flat: the first draw's overdraw (raster_px over the screen), its kinds,
    and a patch's redraw against the area it flushed. None when the binary has no meter (MEA-8)."""
    meter = phases.get("pixel_meter")
    if not meter:
        return None
    first = meter["first"]
    out = {"screen_px": meter["screen_px"], "draws": meter["draws"], **{key: first[key] for key in PIXEL_KEYS}}
    redraw = phases.get("pixel_meter_patch")
    if redraw:
        out["patch"] = {key: redraw[key] for key in PIXEL_KEYS}
    return out


def tier_pixels(doc, args, options):
    """One run: the engine counts pixels, so the figures are the same on every run and every machine."""
    keys = pixel_keys(run_native(doc, args, options.frames))
    if keys is None:
        raise SystemExit("rendercost: the renderer was built without the pixel meter (LUMILANG_PIXEL_METER)")
    return keys


TIERS = {"native": tier_native, "callgrind": tier_callgrind, "wamr": tier_wamr,
         "meter": tier_meter, "node": tier_node, "chrome": tier_chrome, "pixels": tier_pixels}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("docs", nargs="*")
    r.add_argument("--reps", type=int, default=5)
    r.add_argument("--frames", type=int, default=60)
    r.add_argument("--tiers", default=",".join(TIERS))
    r.add_argument("--size", help="one geometry for every document instead of each one's own")
    r.add_argument("--json")
    r.add_argument("--message", action="store_true", help="patch as a board does: the changed key merged into the state held")
    sub.add_parser("list")
    rec = sub.add_parser("record")
    rec.add_argument("docs", nargs="*", help=f"default: {' '.join(RECORDED)}")
    rec.add_argument("--sizes", default=RECORD_SIZES)
    rec.add_argument("--tiers", default="callgrind,meter", help="callgrind and/or meter: the count tiers")
    rec.add_argument("--pr")
    inv = sub.add_parser("inval")
    inv.add_argument("docs", nargs="*")
    inv.add_argument("--band-lines", type=int, help="--partial's band height (40); 0 the whole frame")
    a = ap.parse_args(argv)
    if a.cmd == "list":
        print("\n".join(DOCS))
        return 0
    if not (BUILD / "render.wasm").exists():   # wasmsim's build also readies the LVGL tree NATIVE compiles
        raise SystemExit(f"rendercost: no {BUILD / 'render.wasm'}, so nothing can be measured. "
                         "Run `python3 tools/wasmsim/wasmsim.py build`.")
    import metercal  # noqa: E402  builds NATIVE from this tree, incrementally: never a stale binary
    metercal.build_native()
    if a.cmd == "inval":
        return cmd_inval(a)
    if a.cmd == "record":
        if set(a.tiers.split(",")) - {"callgrind", "meter"}:
            raise SystemExit("rendercost: record keeps counts only: --tiers callgrind,meter")
        return cmd_record(a)
    out = {}
    for name in a.docs or list(DOCS):
        doc, args = doc_args(name, a.size, a.message)
        out[name] = {}
        for t in a.tiers.split(","):
            out[name][t] = TIERS[t](doc, args, a)
            print(json.dumps({"doc": name, "tier": t, **out[name][t]}), flush=True)
    if a.json:
        Path(a.json).write_text(json.dumps(out, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
