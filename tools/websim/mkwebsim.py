#!/usr/bin/env python3
"""Assemble the browser panel simulator: the renderer as wasm, plus a page.

What this produces is a directory that is served as static files and nothing
else - no server, no worker on the other end, no npm. It contains:

    render.wasm    tools/wasmsim's module, stripped. The panel's renderer:
                   lumilang/engine/lumilang.c, the theme, and every LVGL source,
                   compiled for wasm32-wasip1; with the python capability, so a
                   document's `script` runs (PLG-103). That needs wasm's
                   exception handling, which browsers have and wasmsim's WAMR
                   runner does not, so the module the checks run is its twin
                   without it, tools/wasmsim/build/render.wasm.
    render-2x.wasm the same with LUMILANG_DENSITY (lumilang.h): --density 2, which
                   render.wasm and its metered twin refuse. docs/'s "2x pixels"
                   switch fetches it; the virtual panel's bundle does not carry it.
    render-2x-list.wasm  under `--list` alone: render-2x.wasm at 32-bit colour with the frame list (CAP-15), beside the
                   painter and the shaders that draw it with WebGL2 (lumilang/frame_list/), copied to frame_list/.
    render.meter.wasm  the same module counting its own instructions
                   (tools/wasmsim/wasmmeter.py); docs.json's `meter` is its
                   calibration.
    render_ref32.wasm  the same sources at LV_COLOR_DEPTH=32 (no target this
                   project ships is ever anything but 16) - docs/'s own
                   colour-depth comparison toggle, never the module any
                   fidelity claim above rests on. `--no-ref32` skips it.
                   Each published module but the metered and the debug one carries the
                   statics a context of it owns as its section lumilang.contexts,
                   which contexts.js reads: no other module's table can meet it.
    contexts.js    many live documents in one instance: the one place that switches
                   between them (WEB-23).
    pictures.js    the frames of the link images a panel names, fetched and lent to the module (WEB-133).
    wasi.js        the fifteen WASI calls that module imports, implemented
                   against a Map of Uint8Arrays. See its header.
    render.ctx.json  render.wasm's lumilang.contexts as a file of its own, for a page that still reads that.
    lumilang-widget.js  <lumilang-widget>: any number of documents on a page through
                   one instance of render.wasm; widget.html shows a few.
    sim.js         the page: pick a document, pick a panel, run the module,
                   put the PNG it wrote on the glass.
    theme_ui.js    its theme picker, over lumilang-theme/ (lumilang-tools'
                   @lumilang/theme, copied).
    docs.json      what the picker offers, generated from the tree.
    docs/          the documents themselves, copied verbatim.

The module is the same artefact `wasmsim.py check` holds against the native
build - byte-identical PNGs over every fixture render - so a screen on this
page is the screen the panel draws, and not a second renderer's opinion of it. That
property is the entire point and it is the thing to protect: nothing here
parses a LumiLang document or lays anything out in JavaScript. render_ref32.wasm
carries no such check - it is a debug/comparison aid, built from the same
sources at another depth, not a second opinion of what the panel shows.

    tools/websim/mkwebsim.py [OUTDIR]        (default tools/websim/build/sim)
    tools/websim/mkwebsim.py --no-build      reuse tools/wasmsim/build/render.wasm
    tools/websim/mkwebsim.py --no-ref32      skip the colour-depth reference module
    tools/websim/mkwebsim.py --no-2x         skip render-2x.wasm (a pull request whose docs editor job will not run)
    tools/websim/mkwebsim.py --bundle FW     only pack OUTDIR's render.wasm into virtual-panel-FW.tgz

@req CI-3
@req WEB-1
@req WEB-18
@req WEB-20
"""
import argparse
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent

# The module and how it is built are wasmsim's, not this file's. Importing it
# rather than repeating its compiler flags is the same bargain wasmsim itself
# makes with harness.py: one build, re-pointed, never a second one that can
# drift. Nothing in wasmsim.py runs on import.
sys.path.insert(0, str(HERE.parent / "wasmsim"))


def geometries():
    """The panels, read out of lumilang/TOUCH.md section 13.

    TOUCH.md is the design authority - UI-1 in the register makes it binding -
    so the table there is the list, and this parses it rather than carrying a
    copy that goes stale the day a sixth panel is added. Rows that name the
    same glass twice (the bench and the small panel are both 320x240) become
    one entry with both names, because they are one thing to look at.
    """
    text = (ROOT / "lumilang" / "TOUCH.md").read_text()
    body = text.split("## 13. The panels we design for", 1)
    if len(body) != 2:
        raise SystemExit("TOUCH.md has no section 13 - this tool reads the "
                         "panel table out of it")
    rows, seen = [], {}
    for line in body[1].splitlines():
        if not line.startswith("|"):
            if rows:
                break
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) < 6:
            continue
        name = re.sub(r"[*★]", "", cells[0]).strip()
        m = re.match(r"^(\d+)x(\d+)$", cells[1])
        if not m:
            continue
        w, h = int(m.group(1)), int(m.group(2))
        shape = cells[5]
        key = (w, h, shape)
        if key in seen:
            seen[key]["name"] += f" / {name}"
            continue
        entry = {"id": f"{w}x{h}", "w": w, "h": h, "shape": shape,
                 "dpi": int(cells[3]), "diagonal": cells[2],
                 "name": name, "starred": "★" in cells[0]}
        seen[key] = entry
        rows.append(entry)
    if not rows:
        raise SystemExit("section 13's table did not parse - see geometries()")

    # The cross-check that makes reading a table safe: wasmsim renders a fixed
    # set of geometries in CI, and a page offering a panel that set does not
    # cover would be showing screens nothing verifies. If the two ever
    # disagree, that is a real disagreement and it stops here.
    import wasmsim
    a = {(g, s) for g, s in wasmsim.SHIPPED}
    b = {(r["id"], r["shape"]) for r in rows}
    if a != b:
        raise SystemExit(
            "TOUCH.md section 13 and wasmsim.SHIPPED name different panels:\n"
            f"  only in wasmsim: {sorted(a - b)}\n"
            f"  only in TOUCH.md: {sorted(b - a)}\n"
            "One of them has moved. Fix that before publishing a page that "
            "offers a geometry CI does not render.")
    return rows


# Where a document comes from, and what to call that group on the page. The
# fixtures are first because they are the ones written to exercise layout;
# examples must come before the bare "lumilang" prefix or they fall into it.
GROUPS = (("lumilang/fixtures", "Layout fixtures"),
          ("lumilang/examples", "Worked examples"),
          ("lumilang", "Screens"),
          ("plugin/plugins", "Plugin documents"))


def documents():
    """Every LumiLang document in the tree, with its sibling state if it has one.

    The same globs wasmsim.documents() renders in CI, so the picker
    cannot offer a document the check does not cover.
    """
    import wasmsim
    out = []
    for path in wasmsim.documents():
        relative = path.relative_to(ROOT)
        group = next((label for prefix, label in GROUPS
                      if str(relative).startswith(prefix)), "Other")
        state = path.with_name(path.name.replace(".lumi.json", ".state.json"))
        out.append({
            "id": str(relative),
            # `--state` takes the JSON itself on the command line, not a path,
            # so the state travels in this index rather than as a file.
            "state": state.read_text() if state.exists() else None,
            "group": group,
            "name": path.name.replace(".lumi.json", ""),
            "file": str(relative).replace("/", "__"),
            "bytes": path.stat().st_size,
        })
    return out


def build_meter(dest):
    """Metered from the unstripped module: scopes are found by name. @req MEA-3"""
    import wasmsim
    import wasmmeter
    data, _ = wasmmeter.meter((wasmsim.BUILD / "render.wasm").read_bytes())
    dest.write_bytes(data)
    return len(data)


def with_contexts(module, table):
    """MODULE's bytes with TABLE, its build's ctx.json, as the custom section contexts.js reads. @req WEB-23"""
    def leb(n):
        out = bytearray()
        while n > 0x7f:
            out.append(n & 0x7f | 0x80)
            n >>= 7
        return bytes(out) + bytes([n])
    name = b"lumilang.contexts"
    body = leb(len(name)) + name + json.dumps(json.loads(table)["blocks"], separators=(",", ":")).encode()
    return module + b"\0" + leb(len(body)) + body


def build_wasm(rebuild=True, depth=None, debug=False, density=False, python=False, frame_list=False):
    """The real module, or - with `depth` - the full-colour-depth reference
    twin docs/'s comparison toggle loads (docs/src/lib/lumilang.js's
    REF32_WASM_URL). Same build, same stripping, a different LV_COLOR_DEPTH
    (wasmsim.build_module()'s own `depth` argument)."""
    import wasmsim
    if rebuild:
        wasmsim.build_module(mapfile=True, depth=depth, debug=debug, density=density, python=python, frame_list=frame_list)
    suffix = wasmsim.module_suffix(depth, "-2x" if density else "", debug, python, frame_list)
    src = wasmsim.BUILD / f"render{suffix}.wasm"
    if not src.exists():
        raise SystemExit(f"no module at {src} - drop --no-build, or run "
                         f"tools/wasmsim/wasmsim.py build"
                         + (f" --depth {depth}" if depth else ""))
    # Stripped, because the name and debug sections are a third of the file
    # and a browser reads none of them. wasmsim.py size prints the figures.
    out = wasmsim.BUILD / f"render{suffix}.web.wasm"
    strip = wasmsim.WASI / "bin" / "llvm-strip"
    if strip.exists():
        with wasmsim.SLOTS:
            subprocess.run([str(strip), "-o", str(out), str(src)], check=True)
    else:
        print("no llvm-strip here; publishing the unstripped module", file=sys.stderr)
        shutil.copy2(src, out)
    # Last, because stripping drops custom sections and keeps the data segment where the map put it.
    table = wasmsim.BUILD / f"render{suffix}.ctx.json"
    if table.exists():
        out.write_bytes(with_contexts(out.read_bytes(), table.read_text()))
    return out


# What the virtual panel ships, and what render.wasm links besides the theme's fonts.
ENGINES = ("wasi.js", "contexts.js")


def harness_web(name):
    """A browser-host script, from the engine that owns it. @req WEB-7"""
    return ROOT / "lumilang-engine" / "web" / "js" / name


BUNDLE = ("render.wasm", "wasi.js", "contexts.js", "pictures.js", "panel.js", "bundle.json", "LICENSES")
SITE_ONLY = ("render-2x.wasm",)   # named in LICENSES because the docs site publishes it; the panel bundle does not
LINKED = ("LVGL", "Montserrat", "LwJSON", "wasi-libc", "compiler-rt", "MicroPython")


def font_families():
    """Each face the theme compiles in, named by the `--font` its generator read."""
    import wasmsim
    out = set()
    for src in wasmsim.harness.theme_sources():
        for ttf in re.findall(r"--font (\S+\.ttf)", src.read_text(errors="replace")):
            out.add(re.match(r"[A-Za-z]+", Path(ttf).name).group())
    return out


def unnamed_parts(rows):
    parts = [r[1].replace(" ", "").lower() for r in rows if len(r) == 3 and r[0] == "render.wasm"]
    return [f"render.wasm links {n} and no line names it"
            for n in (*LINKED, *sorted(font_families()))
            if not any(n.lower() in p for p in parts)]


def licence_findings(text):
    """Every reason LICENSES does not account for the bundle. Empty is a pass."""
    rows = [[c.strip() for c in line.split("|")] for line in text.splitlines()
            if line.strip() and not line.startswith("#")]
    out = [f"not `file | part | licence`: {' | '.join(r)}" for r in rows
           if len(r) != 3 or not all(r)]
    named = {r[0] for r in rows}
    out += [f"{f} maps to no line" for f in BUNDLE if f not in named]
    out += [f"{f} is named but not bundled" for f in sorted(named - set(BUNDLE) - set(SITE_ONLY))]
    return out + unnamed_parts(rows)


def bundle(sim, fw):
    """virtual-panel-<fw>.tgz beside the site. @req WEB-18"""
    import gzip
    import hashlib
    import io
    import tarfile
    if not re.fullmatch(r"[0-9A-Za-z.+-]{1,31}", fw):
        raise SystemExit(f"mkwebsim: --bundle {fw!r} is not a firmware version")
    if not (sim / "render.wasm").exists():
        raise SystemExit(f"mkwebsim: no {sim / 'render.wasm'} to bundle - build the site first")
    licences = (HERE / "LICENSES").read_text()
    problems = licence_findings(licences)
    if problems:
        raise SystemExit("mkwebsim: LICENSES refuses this bundle:\n  " + "\n  ".join(problems))
    commit = subprocess.check_output(["git", "-C", str(ROOT), "rev-parse", "HEAD"], text=True).strip()
    files = {"render.wasm": (sim / "render.wasm").read_bytes(),
             "wasi.js": (harness_web("wasi.js")).read_bytes(),
             "contexts.js": (harness_web("contexts.js")).read_bytes(),
             "pictures.js": (HERE / "pictures.js").read_bytes(),
             "panel.js": (HERE / "panel.js").read_bytes(),
             "LICENSES": licences.encode()}
    meta = {"fw": fw, "commit": commit, "files": {
        n: {"sha256": hashlib.sha256(b).hexdigest(), "bytes": len(b),
            "gzip": len(gzip.compress(b, 9, mtime=0))} for n, b in files.items()}}
    files["bundle.json"] = (json.dumps(meta, indent=1) + "\n").encode()
    tar = io.BytesIO()
    with tarfile.open(fileobj=tar, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for n in BUNDLE:
            info = tarfile.TarInfo(n)
            info.size, info.mode = len(files[n]), 0o644
            t.addfile(info, io.BytesIO(files[n]))
    tgz = sim.parent / f"virtual-panel-{fw}.tgz"
    tgz.write_bytes(gzip.compress(tar.getvalue(), 9, mtime=0))
    for n, m in meta["files"].items():
        print(f"  {n:<12} {m['bytes']:>9,} B, {m['gzip']:>9,} B gzip -9")
    print(f"wrote {tgz} - {tgz.stat().st_size:,} B")


def published_variants(args):
    """{name: build_wasm flags} of the modules this run publishes; --no-2x and --no-ref32 leave theirs out."""
    variants = {"py": {"python": True}, "debug": {"debug": True}, "2x": {"density": True}, "ref32": {"depth": 32}}
    for name, left_out in (("2x", args.no_two_x), ("ref32", args.no_ref32)):
        if left_out:
            del variants[name]
    if args.list:
        variants["2x-list"] = {"density": True, "frame_list": True}
    return variants


def place_list(future, out):
    """render-2x-list.wasm and the browser files that draw its list into OUT, or none without --list."""
    (out / "render-2x-list.wasm").unlink(missing_ok=True)
    shutil.rmtree(out / "frame_list", ignore_errors=True)
    if future is None:
        return
    shutil.copy2(future.result(), out / "render-2x-list.wasm")
    (out / "frame_list").mkdir()
    source = ROOT / "lumilang" / "frame_list"
    for path in (source / "webgl" / "frame_list_painter.js", source / "shaders" / "frame_list.vert.glsl", source / "shaders" / "frame_list.frag.glsl"):
        shutil.copy2(path, out / "frame_list" / path.name)


def place_two_x(future, out):
    """render-2x.wasm into OUT from its build, or none at all under --no-2x (never one left from an earlier build); its bytes."""
    (out / "render-2x.wasm").unlink(missing_ok=True)
    if future is None:
        print("mkwebsim: render-2x.wasm not built (--no-2x)")
        return None
    two_x = future.result()
    print(f"mkwebsim: render-2x.wasm rebuilt from the current sources ({two_x.stat().st_size:,} B)")
    shutil.copy2(two_x, out / "render-2x.wasm")
    return two_x.stat().st_size


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bundle", metavar="FW",
                        help="only pack OUT's render.wasm into virtual-panel-FW.tgz beside OUT (WEB-18)")
    parser.add_argument("out", nargs="?", default=str(HERE / "build" / "sim"))
    parser.add_argument("--no-build", action="store_true",
                        help="reuse the checks' twin, render.wasm, in tools/wasmsim/build (the published variants are always rebuilt)")
    parser.add_argument("--no-ref32", action="store_true",
                        help="skip the full-colour-depth reference module")
    parser.add_argument("--no-2x", dest="no_two_x", action="store_true",
                        help="skip render-2x.wasm, which only the docs site and its editor check load")
    parser.add_argument("--list", action="store_true",
                        help="also render-2x-list.wasm and frame_list/, for a page that draws with WebGL2 (CAP-15)")
    args = parser.parse_args()
    out = Path(args.out).resolve()
    if args.bundle is not None:
        bundle(out, args.bundle)
        return 0

    out.mkdir(parents=True, exist_ok=True)
    (out / "docs").mkdir(exist_ok=True)

    if not args.no_build:
        build_wasm(rebuild=True)   # the checks' twin, which render.meter.wasm is metered from
    # Rebuilt even with --no-build: CI parks tools/wasmsim/build (CI-12), so a module there can predate the sources. @req PLG-103 @req WEB-20
    variants = published_variants(args)
    with concurrent.futures.ThreadPoolExecutor(max_workers=len(variants)) as pool:
        built = {name: pool.submit(build_wasm, rebuild=True, **flags) for name, flags in variants.items()}
    shutil.copy2(built["py"].result(), out / "render.wasm")
    import wasmsim
    shutil.copy2(wasmsim.BUILD / "render-py.ctx.json", out / "render.ctx.json")
    # Not in BUNDLE. A failure stops the publish. @req WEB-20
    two_x_bytes = place_two_x(built.get("2x"), out)
    place_list(built.get("2x-list"), out)
    meter_bytes = build_meter(out / "render.meter.wasm")
    # Beside the site, never in it: pages copies OUT only (UI-65).
    debug = out.parent / f"{out.name}-debug"
    debug.mkdir(parents=True, exist_ok=True)
    shutil.copy2(built["debug"].result(), debug / "render-debug.wasm")
    for name in ("index.html", "sim.js", "theme_ui.js", "wasi.js", "contexts.js", "lumilang-widget.js", "widget.html"):
        shutil.copy2(harness_web(name) if name in ENGINES else HERE / name, out / name)   # the names in tools/websim re-export the engine's
    (out / "lumilang-theme").mkdir(exist_ok=True)
    for name in ("theme.js", "data.js"):   # @lumilang/theme, as a page imports it: no npm (UI-46)
        shutil.copy2(ROOT / "lumilang-tools" / "packages" / "lumilang-theme" / name, out / "lumilang-theme" / name)

    ref32_bytes = None
    if "ref32" in variants:
        # Failure here costs docs/'s colour-depth toggle only: lumilang.js treats a missing render_ref32.wasm as not offered.
        try:
            shutil.copy2(built["ref32"].result(), out / "render_ref32.wasm")
            ref32_bytes = (out / "render_ref32.wasm").stat().st_size
        except Exception as e:
            print(f"mkwebsim: colour-depth reference module not built ({e}) - "
                  "publishing without it", file=sys.stderr)

    docs = documents()
    with tempfile.TemporaryDirectory() as scratch:
        for d in docs:
            text = wasmsim.sent_path(ROOT / d["id"], scratch).read_text()
            (out / "docs" / d["file"]).write_text(text)
            d["bytes"] = len(text.encode())

    geos = geometries()
    # The documents the wasm32 build refuses (WORD_SIZE_VERDICTS) and the page each refuses; test_websim holds them to that.
    refused = {doc: page for doc, (build, page) in wasmsim.WORD_SIZE_VERDICTS.items() if build == "wasm32"}
    index = {
        "commit": os.environ.get("GITHUB_SHA", "")[:7],
        "wasm_bytes": (out / "render.wasm").stat().st_size,
        "wasm_2x_bytes": two_x_bytes,
        "wasm_ref32_bytes": ref32_bytes,
        "wasm_meter_bytes": meter_bytes,
        "meter": json.loads((HERE.parent / "wasmsim" / "meter-calibration.json")
                            .read_text()).get("result"),
        "geometries": geos,
        "documents": docs,
        "refused_by_wasm": refused,
    }
    # The panels, themes and examples the documentation site offers, from the files the panel reads. @req WEB-8
    (out / "docs.json").write_text(json.dumps(index, indent=1) + "\n")

    total = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    print(f"wrote {out} - {len(docs)} documents, {len(geos)} panels, "
          f"{(out / 'render.wasm').stat().st_size:,} B of renderer"
          + (f", {ref32_bytes:,} B of colour-depth reference" if ref32_bytes else "")
          + f", {total:,} B in all")
    return 0


if __name__ == "__main__":
    sys.exit(main())
