#!/usr/bin/env python3
# @req UI-60
"""An icon's tint switched on the glass draws what a literal tint draws from the start.

    python3 plugin/host/render/test_tint_live.py

CHECKED: a class's `checked` body, BOUND: a `$` tint, COND: a conditional tint -
each switched by a state change is byte-identical to the document with that
tint as a literal, and is patched, not built again. THEME: a bound token under
a server's theme matches the theme drawn from the start. CONTROL: muted and
light draw different frames, so the comparisons can fail.
"""
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, render_binary  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import pick, read  # noqa: E402

SIZE = "320x240"
THEME = {"seed": "#03a9f4", "mode": "dark", "colors": {"light": "#ffc107", "muted": "#9b9b9b"}}
FAILS = []


def fail(msg):
    FAILS.append(msg)
    print(f"FAIL  {msg}")


def doc(**image):
    return {"lumilang": 1, "id": "tint",
            "classes": {"ic": {"tint": "muted", "while": [{"state": "checked", "tint": "light"}]}},
            "root": {"type": "col", "width": "fill", "height": "fill", "children": [
                {"type": "image", "id": "icon", "src": "mdi:lightbulb", "alt": "Lamp", "width": 48,
                 "height": 48, **image}]}}


def render(exe, d, *args):
    """The frame, and whether the last `--again` step built the screen again."""
    path = Path("/tmp/tint_live.json")
    path.write_text(json.dumps(d))
    r = subprocess.run([str(exe), "--size", SIZE, "--doc", str(path), "--raw", "/tmp/tint_live", "--no-tree", *args],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"render {args}: {r.returncode}\n{r.stderr}")
    again = [json.loads(ln.split(" ", 1)[1]) for ln in r.stdout.splitlines() if ln.startswith("@@AGAIN ")]
    return Path(f"/tmp/tint_live-{SIZE}.rgb").read_bytes(), bool(again and again[-1].get("rebuilt"))


def check_switch(exe, name, d, before, after, want):
    live, rebuilt = render(exe, d, "--state", json.dumps(before), "--again-state", json.dumps(after))
    literal, _ = render(exe, doc(tint=want))
    if live != literal:
        fail(f"{name}: switched on the glass is not `tint: {want}` drawn from the start")
    if rebuilt:
        fail(f"{name}: the screen was built again for a tint")


def main():
    exe = render_binary(ROOT, "clock-faces", SIZE)
    muted, _ = render(exe, doc(tint="muted"))
    light, _ = render(exe, doc(tint="light"))
    if muted == light:
        fail("control: muted and light draw one frame, so nothing below can fail")
    check_switch(exe, "checked", doc(**{"class": "ic", "checked": {"$": "on"}}), {"on": 0}, {"on": 1}, "light")
    check_switch(exe, "bound", doc(tint=read("t")), {"t": "muted"}, {"t": "light"}, "light")
    cond = pick(read("on", eq=1), "light", "muted")
    check_switch(exe, "condition", doc(tint=cond), {"on": 1}, {"on": 0}, "muted")
    msg = json.dumps(THEME)
    live, _ = render(exe, doc(tint=read("t")), "--state", '{"t":"light"}', "--again-theme-msg", msg)
    fresh, _ = render(exe, doc(tint=read("t")), "--state", '{"t":"light"}', "--theme-msg", msg)
    if live != fresh:
        fail("theme: a bound token re-themed on the glass is not the theme drawn from the start")
    print("FAILED" if FAILS else "all passed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
