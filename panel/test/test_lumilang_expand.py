#!/usr/bin/env python3
"""Build and run test_lumilang_expand.c: UI-58's instances on the records build.

    python3 panel/test/test_lumilang_expand.py            every check
    python3 panel/test/test_lumilang_expand.py --help     this text

The C checks: siblings bind, patch, tap and emit apart, a nested one reads
`a.p.v`, and a repeat of instances makes repeat_count copies. Then every
`lumilang/fixtures/components_*.lumi.json` written out by @lumilang/check's
lumilangexpand.js is the `.expanded.json` beside it, member order included, and
draws the same pixels as the instance document in lumilang.c, with
lumilang/render_harness (real LVGL; `python3 lumilang/render_harness/build.py`
first). A difference fails the run.

@req UI-76 @req UI-58
"""
import json
import subprocess

import lumilang_cc as fc

FIXTURES = sorted((fc.ROOT / "lumilang" / "fixtures").glob("components_*.lumi.json"))
RENDER = fc.ROOT / "lumilang" / "render_harness" / "build" / "render_harness"
JS = fc.EXPAND_JS + """for (const f of process.argv.slice(1)) console.log(JSON.stringify(expand(JSON.parse(fs.readFileSync(f)), core).doc));
"""


def written_out(f):
    return f.with_name(f.name.replace(".lumi.json", ".expanded.json"))


def verdict(ok, what, bad):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        bad.append(what)


def pixels(doc, png):
    subprocess.run([str(RENDER), "--doc", str(doc), "--size", "800x480", "--out", str(png)], check=True, capture_output=True)
    return png.read_bytes()


def compare():
    tmp, bad = fc.tmpdir("expand-"), []
    for f, by_js in zip(FIXTURES, fc.node(JS, *FIXTURES).splitlines()):
        want = json.dumps(json.loads(written_out(f).read_text()))
        verdict(want == json.dumps(json.loads(by_js)), f"{f.name}: lumilangexpand.js writes the .expanded.json", bad)
        verdict(RENDER.exists() and pixels(f, tmp / "a.png") == pixels(written_out(f), tmp / "b.png"),
                f"{f.name}: instance and written out draw the same pixels (render_harness)", bad)
        flat = f.with_name(f.name.replace(".lumi.json", ".flat.json"))   # the same look, every class flat and uniquely named. @req UI-69
        if flat.exists():
            verdict(RENDER.exists() and pixels(f, tmp / "a.png") == pixels(flat, tmp / "c.png"),
                    f"{f.name}: scoped classes draw what the flat, unscoped equivalent draws (render_harness)", bad)
    print(f"expand: {len(FIXTURES)} fixture(s), {len(bad)} failed")
    return bad


if __name__ == "__main__":
    raise SystemExit(fc.run_then("test_lumilang_expand", __doc__, compare, records=True))
