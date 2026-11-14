#!/usr/bin/env python3
"""Calibrate the metered renderer's count against host callgrind.

    metercal.py [--write]

For every scenario in meter-calibration.json, runs host_render.c's
`--bracket-ms` measurement (one retarget, then that many ms of frames) twice:
tools/wasmsim/build/render.wasm metered by wasmmeter.py under node, and the
same sources and flags compiled for this machine under callgrind
(`--toggle-collect=tick_bracket`). Prints Ir per wasm instruction per
scenario, the midpoint and the half-spread; --write records them as the
file's `result`, which mkwebsim.py publishes and the docs pages estimate from.

@req MEA-3
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import wasmmeter  # noqa: E402
import wasmsim  # noqa: E402

CALIBRATION = HERE / "meter-calibration.json"


def build_native():
    """render.wasm's sources and flags, compiled for this machine instead."""
    harness = wasmsim.harness
    units = harness.lvgl_units(wasmsim.LVGL)   # LVGL's patches and the assert hook, as render.wasm links
    units += [(s, s.stem) for s in dict.fromkeys(wasmsim.app_sources())]
    flags = ([wasmsim.OPT, "-std=gnu17", "-w", "-pthread"] + wasmsim.SOURCE_FLAGS
             + [f"-I{p}" for p in wasmsim.app_includes() if p.exists()] + wasmsim.lv_flags())
    exe = wasmsim.BUILD / "native" / "render"
    objs, _ = harness.compile_all(units, flags, exe.parent, "native")
    harness.link(objs, exe, extra=["-pthread", "-lm", "-Wl,--gc-sections", *wasmsim.HEAP_WRAP])   # cmp_heap.c, as the module counts its heap
    return exe


def callgrind_ir(exe, argv, doc, tmp):
    path = Path(tmp) / "doc.lumi.json"
    path.write_text(doc)
    out = Path(tmp) / "cg.out"
    out.unlink(missing_ok=True)
    args = [str(path) if a == "/doc.lumi.json" else a for a in argv[1:]]
    r = subprocess.run(["valgrind", "--tool=callgrind", "--toggle-collect=tick_bracket",
                        f"--callgrind-out-file={out}", str(exe)] + args,
                       capture_output=True, text=True,
                       env={**os.environ, "LUMILANG_THEME": "hearth-dark"})
    m = re.search(r"^(?:totals|summary): (\d+)", out.read_text() if out.exists() else "", re.M)
    if r.returncode or not m or not int(m.group(1)):
        raise SystemExit(f"metercal: callgrind counted nothing ({r.returncode}): "
                         f"{r.stderr[-400:]}")
    return int(m.group(1))


def wasm_counts(tmp):
    plain = wasmsim.BUILD / "render.wasm"
    metered = Path(tmp) / "render.meter.wasm"
    metered.write_bytes(wasmmeter.meter(plain.read_bytes())[0])
    (Path(tmp) / "render.wasm").symlink_to(plain)
    r = subprocess.run(["node", str(HERE.parent / "websim" / "test_meter.js"), "--json",
                        str(metered)], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f"metercal: test_meter.js --json failed: {r.stderr.strip()}")
    return json.loads(r.stdout)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--write", action="store_true", help=f"record into {CALIBRATION.name}")
    a = ap.parse_args(argv)
    exe = build_native()
    rows = {}
    with tempfile.TemporaryDirectory() as tmp:
        for name, w in wasm_counts(tmp).items():
            wasm = w["scopes"]["tick_bracket"]
            ir = callgrind_ir(exe, w["argv"], w["doc"], tmp)
            rows[name] = {"wasm": wasm, "ir": ir, "ratio": round(ir / wasm, 3)}
            print(f"{name:12} wasm {wasm:>13,}  Ir {ir:>13,}  Ir/wasm {ir / wasm:.3f}")
    lo, hi = min(v["ratio"] for v in rows.values()), max(v["ratio"] for v in rows.values())
    mid = (lo + hi) / 2
    spread = round(100 * (hi - lo) / 2 / mid, 1)
    cc = subprocess.run([os.environ.get("HOSTCC", "cc"), "--version"], check=True,
                        capture_output=True, text=True).stdout.splitlines()[0]
    print(f"Ir/wasm {mid:.3f} +/- {spread}% across {len(rows)} scenarios")
    if a.write:
        cal = json.loads(CALIBRATION.read_text())
        cal["result"] = {"ratio": round(mid, 3), "spread_pct": spread,
                         "premise": f"x86-64 callgrind Ir, {cc} {wasmsim.OPT}, against the "
                                    "same sources in wasm32; not Xtensa, not cycles",
                         "scenarios": rows}
        CALIBRATION.write_text(json.dumps(cal, indent=1, ensure_ascii=False) + "\n")
        print(f"wrote {CALIBRATION.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
