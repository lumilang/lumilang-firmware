#!/usr/bin/env python3
# @req LAB-22
"""espsim click scrolls the widget into view (#555), then taps where LVGL can hit:
sonos-remote's tree at aa9ff8ac (#562), btn_play overflowing its column.

    python3 panel/test/test_espsim_aim.py
"""
import importlib.util
from pathlib import Path

_SPEC = importlib.util.spec_from_file_location(
    "espsim", Path(__file__).resolve().parents[1] / "tools" / "espsim.py")
espsim = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(espsim)


def node(name, depth, x, y, w, h):
    return {"name": name, "type": "obj", "depth": depth, "x": x, "y": y, "w": w, "h": h,
            "cx": x + (w - 1) // 2, "cy": y + (h - 1) // 2, "text": "", "hidden": False}


TREE = [node("", 0, 0, 0, 320, 240), node("", 1, 26, 26, 268, 188),
        node("", 2, 29, 129, 262, 82), node("row", 3, 29, 189, 262, 46),
        node("btn_play", 4, 121, 189, 78, 46), node("gone", 4, 29, 215, 40, 20),
        node("", 0, 0, 0, 320, 240)]


def click(name):
    """The TAP cmd_click sends for `name` after its SCROLLTO, or None when it refuses."""
    sent = []
    espsim.fetch_tree = lambda: TREE
    espsim.send = sent.append
    espsim.log_size = lambda: 0
    espsim.wait_for = lambda *_a, **_k: "@@SCROLLTO {} @@TAPEND"
    try:
        espsim.cmd_click(type("A", (), {"name": name})())
    except SystemExit:
        return None
    if sent[:1] != [f"SCROLLTO {name}"]:
        return ("no SCROLLTO first", sent)
    return tuple(int(v) for v in sent[-1].split()[1:])


def inside(pt, n):
    return n["x"] <= pt[0] < n["x"] + n["w"] and n["y"] <= pt[1] < n["y"] + n["h"]


PT = click("btn_play")
FAILS = []
if PT is None or isinstance(PT[0], str) or not all(inside(PT, n) for n in TREE[:5]):
    FAILS.append(f"btn_play: tapped {PT}, outside what LVGL can hit (y 189..210), or not scrolled into view first")
if click("gone") is not None:
    FAILS.append("gone: wholly clipped, yet click tapped it")
print("".join(f"FAIL {f}\n" for f in FAILS) + ("FAILED" if FAILS else "ok") + ": espsim click aim, 2 checks")
raise SystemExit(int(bool(FAILS)))
