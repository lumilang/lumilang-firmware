#!/usr/bin/env python3
"""UI-65's accepts through render_harness --dump: with tools/lumilangdump linked the
overflowing fixture is flagged and correct examples are not; without it, no
judgement appears at all.  python3 tools/lumilangdump/test_lumilangdump.py [--records]  @req UI-65
(--records: the same accepts on the records-only build, UI-157)"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path[:0] = [str(ROOT / "lumilang" / "render_harness"), str(ROOT / "lumilang")]
import build  # noqa: E402
import libdoc  # noqa: E402  a `use` inlined as the product sends it (FMT-5); records draw no `ticks`/`needle` key

JUDGEMENTS = ("clip", "starved", "off", "glyph_gap")
CLEAN = ("thermostat", "clock-face", "slider", "carousel")


def dump(exe, doc, out):
    doc = libdoc.resolved_path(doc, out)
    subprocess.run([str(exe), "--doc", str(doc), "--size", "320x240", "--out", str(out / "r.png"),
                    "--dump", str(out / "d.json")], check=True, capture_output=True)
    return {n.get("name") or f"#{i}": n for i, n in enumerate(json.loads((out / "d.json").read_text())["nodes"])}


def main():
    records = 1 if "--records" in sys.argv[1:] else None
    suffix = "-records1" if records else ""
    build.main(extra_srcs=[HERE / "lumilangdump.c"], variant="-lumilangdump", records=records)
    build.main(records=records)
    internal = build.BUILD / f"render_harness-lumilangdump{suffix}"
    shipped = build.BUILD / f"render_harness{suffix}"
    fixture = HERE / "light-brightness.lumi.json"
    fails = []

    def check(ok, what):
        print(f"{'ok  ' if ok else 'FAIL'} {what}")
        if not ok:
            fails.append(what)

    with tempfile.TemporaryDirectory() as t:
        out = Path(t)
        n = dump(internal, fixture, out)
        check(all(n[k].get("clip") and n[k].get("off") for k in ("ob_label", "ob_button")),
              "light-brightness: the label and button pushed off the bottom are clip+off")
        for name in CLEAN:
            flagged = [f"{k}:{j}" for k, v in dump(internal, ROOT / f"lumilang/examples/{name}/{name}.lumi.json", out).items()
                       for j in JUDGEMENTS if j in v]
            check(not flagged, f"{name}: no {'/'.join(JUDGEMENTS)} flags {flagged or ''}")
        leaked = [k for v in dump(shipped, fixture, out).values() for k in (*JUDGEMENTS, "grab") if k in v]
        check(not leaked, f"render_harness without tools/lumilangdump carries no judgement {leaked or ''}")
    print(f"UI-65: {len(fails)} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
