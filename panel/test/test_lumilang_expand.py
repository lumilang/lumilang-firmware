#!/usr/bin/env python3
"""Build and run test_lumilang_expand.c: UI-58's components, LVGL faked.

    python3 panel/test/test_lumilang_expand.py            build and run everything
    python3 panel/test/test_lumilang_expand.py --measure  also state each fixture's tree bytes
    python3 panel/test/test_lumilang_expand.py --help     this text

The C checks: two instances bind, patch and emit apart; a nested one reads
`a.p.v`. Then every `lumilang/fixtures/components_*.lumi.json`, written out
by lumilang.c and by lumilang/lumilangexpand.js, is the `.expanded.json` beside it,
member order included, and draws the same pixels as it with
lumilang/render_harness (real LVGL; `python3 lumilang/render_harness/build.py`
first). Exits non-zero on any difference.

@req UI-58
"""
import json
import subprocess
import sys
from pathlib import Path
from tempfile import mkdtemp

from lumilang_cc import ROOT, run

FIXTURES = sorted((ROOT / "lumilang" / "fixtures").glob("components_*.lumi.json"))
RENDER = ROOT / "lumilang" / "render_harness" / "build" / "render_harness"
JS = f"""import fs from "node:fs";
import {{ expand }} from "{ROOT / 'lumilang' / 'lumilangexpand.js'}";
const schema = JSON.parse(fs.readFileSync("{ROOT / 'lumilang' / 'lumilang.schema.json'}"));
const core = new Set(schema.$defs.node.properties.type.enum);
for (const f of process.argv.slice(2)) console.log(JSON.stringify(expand(JSON.parse(fs.readFileSync(f)), core).doc));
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


def main():
    tmp = Path(mkdtemp(prefix="expand-"))
    env = {"LUMILANG_FIXTURES": ":".join(map(str, FIXTURES)), "LUMILANG_OUT": str(tmp),
           "LUMILANG_MEASURE": "1" if "--measure" in sys.argv else ""}
    if run("test_lumilang_expand", __doc__, env) or {"-h", "--help", "--where"} & set(sys.argv):
        return 1
    (tmp / "x.mjs").write_text(JS)
    js = subprocess.run(["node", str(tmp / "x.mjs"), *map(str, FIXTURES)], capture_output=True, text=True, check=True)
    bad = []
    for f, by_js in zip(FIXTURES, js.stdout.splitlines()):
        want = json.dumps(json.loads(written_out(f).read_text()))
        by_c = json.dumps(json.loads((tmp / f.name).read_text()))
        verdict(by_c == want == json.dumps(json.loads(by_js)), f"{f.name}: lumilang.c and lumilangexpand.js write the .expanded.json", bad)
        verdict(RENDER.exists() and pixels(f, tmp / "a.png") == pixels(written_out(f), tmp / "b.png"),
                f"{f.name}: instance and written out draw the same pixels (render_harness)", bad)
    print(f"expand: {len(FIXTURES)} fixture(s), {len(bad)} failed")
    return int(bool(bad))


if __name__ == "__main__":
    sys.exit(main())
