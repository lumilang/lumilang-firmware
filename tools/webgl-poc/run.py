#!/usr/bin/env python3
"""WebGL proof of concept: build LumiLang to wasm with its polygons (shape_sink.c) or a 3D scene (lumilang_scene3d.inc's
LUMILANG_SCENE_SINK) handed to the page, then measure it in headless Chrome.

Run in a tinylab (wasi-sdk, $CHROME, puppeteer-core). OUT/site is the page, OUT gets report.json and the PNGs. A 3D scene
document is named `--scene NAME=FILE` and given its state with `--state-of NAME=FILE`; `--turn NAME=KEY:DEGREES` writes
KEY = frame x DEGREES into its state every frame, and `--frames NAME=N` is how many frames the instruction count runs.

    tools/webgl-poc/run.py [--document NAME=FILE ...] [--scene NAME=FILE ...] [--state JSON] [--out DIR] [--serve PORT]
"""
import argparse
import functools
import http.server
import json
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE.parent / "wasmsim"))
import wasmmeter                                             # noqa: E402
import wasmsim                                               # noqa: E402

DEFAULT_DOCUMENT = ROOT / "lumilang" / "examples" / "excavator" / "excavator.lumi.json"
SCOPES = ("lumilang_patch", "lv_timer_handler", "lumilang_refresh_now", "flush_cb")   # flush_cb: the RGB565 to RGBA copy, every path's
EXTRA_SCOPES = ("s3_update", "s3_order_run", "s3_fill", "line_seg", "scene_sink_export", "scene_sink_frame", "scene_sink_snapshot")   # a name an optimised build inlined is left out


def build_module():
    """wasmsim's module plus shape_sink.c, with rast_fill()'s hook compiled in."""
    sources = wasmsim.app_sources
    wasmsim.app_sources = lambda more=(): sources(more) + [HERE / "shape_sink.c"]
    wasmsim.SOURCE_FLAGS.extend(["-DLUMILANG_SHAPE_SINK=1", "-DLUMILANG_SCENE_SINK=1"])
    wasmsim.BUILD = ROOT / "tools" / "wasmsim" / "build" / "webgl-poc"
    return wasmsim.build_module()


def scopes_in(module):
    """SCOPES and the EXTRA_SCOPES this build kept as functions of their own."""
    names = set(wasmmeter.func_names(wasmmeter.sections(module.read_bytes())).values())
    return SCOPES + tuple(name for name in EXTRA_SCOPES if name in names)


def build_site(site, documents, state, per=None):
    module = build_module()
    (site / "documents").mkdir(parents=True, exist_ok=True)
    shutil.copy2(module, site / "render.wasm")
    scopes = scopes_in(module)
    metered, _ = wasmmeter.meter(module.read_bytes(), scopes)
    print("metered scopes:", ", ".join(scopes))
    (site / "render.meter.wasm").write_bytes(metered)
    for name in ("index.html", "page.js", "renderer.js", "scene_painter.js"):
        shutil.copy2(HERE / name, site / name)
    shutil.copytree(HERE / "shaders", site / "shaders", dirs_exist_ok=True)
    for name in ("wasi.js", "meter.js"):
        shutil.copy2(HERE.parent / "websim" / name, site / name)
    for name, source in documents:
        (site / "documents" / f"{name}.lumi.json").write_text(wasmsim.libdoc.resolved_text(Path(source).resolve()))
    for name in per or {}:
        per[name].setdefault("state", state)
    (site / "documents.json").write_text(json.dumps({"names": [name for name, _ in documents], "state": state, "per": per or {}}))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--document", action="append", metavar="NAME=FILE", help="repeatable; default the excavator example")
    parser.add_argument("--scene", action="append", default=[], metavar="NAME=FILE", help="repeatable; a 3D scene document, drawn by webgl3d")
    parser.add_argument("--state-of", action="append", default=[], metavar="NAME=FILE", help="a document's own state JSON file")
    parser.add_argument("--turn", action="append", default=[], metavar="NAME=KEY:DEGREES", help="write KEY = frame x DEGREES into NAME's state each frame")
    parser.add_argument("--frames", action="append", default=[], metavar="NAME=N", help="frames of NAME's instruction count (default 60)")
    parser.add_argument("--taps", action="append", default=[], metavar="NAME=FRAME:SPACING[:PATH]", help="at FRAME, tap NAME on a grid SPACING px apart and report what each tap reached")
    parser.add_argument("--state", help="state JSON every document gets")
    parser.add_argument("--out", type=Path, default=ROOT / "tmp" / "webgl-poc")
    parser.add_argument("--serve", type=int, metavar="PORT", help="build, then serve the live page instead of measuring")
    args = parser.parse_args()
    scenes = [entry.split("=", 1) for entry in args.scene]
    documents = [entry.split("=", 1) for entry in args.document or ([] if scenes else [f"excavator={DEFAULT_DOCUMENT}"])] + scenes
    per = {name: {"paths": ["cpu-partial", "cpu-full", "webgl3d"]} for name, _ in scenes}
    for entry in args.state_of:
        name, file = entry.split("=", 1)
        per.setdefault(name, {})["state"] = json.dumps(json.loads(Path(file).read_text()))
    for entry in args.turn:
        name, setting = entry.split("=", 1)
        key, degrees = setting.split(":")
        per.setdefault(name, {})["turn"] = {"key": key, "degrees": float(degrees)}
    for entry in args.taps:
        name, setting = entry.split("=", 1)
        frame, spacing, *path = setting.split(":")
        per.setdefault(name, {})["taps"] = {"frame": int(frame), "spacing": int(spacing), "path": path[0] if path else None}
    for entry in args.frames:
        name, count = entry.split("=", 1)
        per.setdefault(name, {})["meteredFrames"] = int(count)
    out = args.out.resolve()
    site = out / "site"
    build_site(site, documents, args.state, per)
    if args.serve:
        handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(site))
        print(f"http://127.0.0.1:{args.serve}/?doc={documents[0][0]}")
        http.server.ThreadingHTTPServer(("127.0.0.1", args.serve), handler).serve_forever()
    subprocess.run(["node", str(HERE / "measure.js"), str(site), str(out)], check=True)
    print(f"wrote {out}/report.json and the PNGs")


if __name__ == "__main__":
    main()
