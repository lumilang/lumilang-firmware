#!/usr/bin/env python3
"""A `_` member is a note: no report, no node, no pixel. @req FMT-6

Every example document and its state is rendered as written and again with
`"_doc"` inside every object, the document's own and its state's. The
`@@LUMILANG` report (nodes, ignored_props, truncated) and the frame must be
identical. Needs the host LVGL harness. lumilangcheck's half is
lumilang/test_lumilangcheck.mjs; the parser's is lumilang-engine/host/test/test_luminode.c.
"""
import json
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_raw  # noqa: E402

W, H = 800, 480
NOTE = "why this is 62%"


def noted(v):
    if isinstance(v, dict):
        return {"_doc": NOTE, **{k: noted(x) for k, x in v.items()}}
    return [noted(x) for x in v] if isinstance(v, list) else v


def count(v):
    """The objects in `v`: one note each."""
    kids = v.values() if isinstance(v, dict) else v if isinstance(v, list) else ()
    return isinstance(v, dict) + sum(map(count, kids))


def render(binary, where, name, doc, state):
    """(the @@LUMILANG record, the frame) of one render."""
    path = Path(where) / f"{name}.lumi.json"
    path.write_text(json.dumps(doc))
    log = []
    extra = ["--state", json.dumps(state)] if state is not None else []
    frame = render_raw(binary, where, name, path, W, H, ["--tick", "1000"] + extra, log)
    lumilang = next((json.loads(l[len("@@LUMILANG "):]) for l in log[0].splitlines() if l.startswith("@@LUMILANG ")), None)
    if not lumilang or not lumilang.get("ok"):
        sys.exit(f"render {name}: refused: {lumilang}")
    return {k: lumilang.get(k) for k in ("nodes", "unknown_types", "ignored_props", "truncated")}, frame


def check(binary):
    docs = [p for p in sorted((ROOT / "lumilang" / "examples").glob("*/*.lumi.json")) if "use" not in json.loads(p.read_text())]
    if not docs:
        sys.exit("no example document to hold a note against")
    bad = []
    with TemporaryDirectory() as where:
        for p in docs:
            doc = json.loads(p.read_text())
            sp = p.with_name(p.name.replace(".lumi.json", ".state.json"))
            state = json.loads(sp.read_text()) if sp.exists() else None
            want = render(binary, where, "plain", doc, state)
            got = render(binary, where, "noted", noted(doc), noted(state))
            if got != want:
                bad.append(f"{p.relative_to(ROOT)}: {count(doc)} note(s) changed {want[0]} to {got[0]}"
                           f"{'' if got[1] != want[1] else ' (the frame is the same)'}")
    print(f"notes ignored: {len(docs)} document(s), {len(bad)} failure(s)")
    if bad:
        sys.exit("\n".join(bad))


if __name__ == "__main__":
    check(clock_faces_render_binary(ROOT, f"{W}x{H}"))
