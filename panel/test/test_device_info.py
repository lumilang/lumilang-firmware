#!/usr/bin/env python3
"""up/device's object for every board class: valid JSON, the fields each class
must say, bounded by DEVICE_INFO_MAX, and no stored byte that ends a string.

    python3 panel/test/test_device_info.py

@req DEV-28
@req OTA-15
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MAX = 1344   # device_info.h's DEVICE_INFO_MAX and mqtt-link's MQTT_LINK_DEVICE_MAX
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        fails.append(what)


def run():
    """{class: text} as the C half printed them; its own failures checked."""
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_device_info"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-o", str(exe),
                        str(HERE / "test_device_info.c"), str(HERE.parent / "main" / "device_info.c")],
                       check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True)
    for ln in out.stdout.splitlines():
        if ln.startswith("FAIL"):
            check(False, ln)
    check(out.returncode == 0, "the C half passed (bounds, short buffers)")
    return {k: v for k, v in (ln.split("\t", 1) for ln in out.stdout.splitlines() if "\t" in ln) if k != "FAIL"}


def parsed(lines):
    got = {}
    for name, text in lines.items():
        try:
            got[name] = json.loads(text)
        except ValueError as e:
            check(False, f"{name}: not JSON ({e}): {text}")
            continue
        check(len(text.encode()) < MAX, f"{name}: {len(text)} B, under {MAX}")
        check(got[name].get("v") == 1 and {"chip", "mem", "display", "backlight"} <= got[name].keys(),
              f"{name}: versioned, every section")
    return got


# (class, the fields it must carry, keys it must not, what that says)
EXPECT = [
    ("i80", {"display": {"render": "rgb565", "wire": "rgb666", "bits": 18, "bgr": True},
             "touch": {"ctrl": "FT6236", "kind": "capacitive", "points": 2}}, [],
     "i80 ILI9488: rendered rgb565, sent rgb666, bgr; FT6236 capacitive, two points"),
    ("amoled", {"backlight": "command"}, [], "an emissive controller says its brightness is a command (HW-198)"),
    ("i80", {"backlight": "switch"}, [], "a pin and no rate says switch"),
    ("widest", {"backlight": "pwm"}, [], "a pin under LEDC says pwm"),
    ("rgb", {"display": {"pclk": 14000000, "bb": 10, "rgbrst": True}}, [], "rgb: pixel clock and both DMA guards"),
    ("spi", {"display": {"render": "rgb565s", "swap": True}}, ["display.pclk", "display.bb", "display.invert", "display.check", "touch", "loader"],
     "spi: byte-swapped rgb565; no pclk, guards, unset flag, touch section or loader slot"),
    ("round", {"display": {"shape": "round", "inset": 35}}, [], "round: shape and its inset"),
    ("epd", {"display": {"refresh": "epd", "partials": 10, "wire": "bw", "bits": 1, "buf": "full",
                         "check": {"first": "none", "verdict": "no_refresh"}},
             "backlight": "none", "mem": {"emb": "psram"}}, ["touch"],
     "e-paper: 1 bit on the wire, full frames, ten partials between fulls, no backlight or touch, S3R8, its bring-up check (HW-133)"),
    ("c3", {"mem": {"psram_kb": 0, "psram": "none", "pool_kb": 32}, "chip": {"cores": 1},
            "touch": {"kind": "capacitive", "points": 1}, "loader": "board-probe", "loader_version": "v6.1-probe"}, [],
     "C3: no PSRAM, a 32 KB pool, one core, CST816S, the probe in its loader slot"),
    ("dsi", {"display": {"bus": "dsi", "pclk": 52000000, "rotation": 180, "rotate_by": "ppa",
                       "rotate_set": "auto", "rotate_modes": "auto,controller,cpu,ppa", "dsicopy": "ppa"}, "cfg": "stored"}, ["display.rotate_why"],
     "dsi: its DPI clock, turned 180 by the PPA under auto, with the modes it offers (HW-70)"),
    ("dsi", {"display": {"dpi": 169, "pxa": 1048, "pxby": "stretch"}}, ["display.pxby_why"],
     "dsi: a pixel wider than tall says its aspect and that rows are stretched (HW-95)"),
    ("bench", {"cfg": "bench", "display": {"buf": "direct"}}, ["board", "display.rotation", "display.rotate_set", "display.rotate_modes"],
     "bench: no board, direct into VRAM, no rotation said where none is up"),
]


def holds(obj, want):
    return all(holds(obj.get(k, {}), v) if isinstance(v, dict) else obj.get(k) == v for k, v in want.items())


def absent(obj, path):
    *outer, last = path.split(".")
    for k in outer:
        obj = obj.get(k, {})
    return last not in obj


def classes(got):
    for name, want, missing, what in EXPECT:
        check(holds(got[name], want) and all(absent(got[name], p) for p in missing), what)
    square = [name for name in ("i80", "rgb", "spi", "round", "epd", "c3", "bench")
              if got[name]["display"].get("pxa") != 1000]
    check(not square, f"a square panel states pxa 1000 (HW-95; not: {square})")


def keys(o):
    return set(o) | set().union(*(keys(v) for v in o.values() if isinstance(v, dict))) if isinstance(o, dict) else set()


def bounds(lines, got):
    src = (HERE.parent.parent / "plugin/plugins/mqtt-link/mqtt_link.c").read_text()
    check(f"#define MQTT_LINK_DEVICE_MAX {MAX}" in src, "mqtt-link's buffer is DEVICE_INFO_MAX")
    hostile = got["hostile"]
    check(hostile.get("board") == "a.b.c...." and hostile["display"]["ctrl"] == "IL.I.9341."
          and hostile["touch"]["ctrl"] == "GT9.11" and "kind" not in hostile["touch"],
          "stored strings: quote, backslash, control and high bytes become '.'")
    check("\\" not in lines["hostile"], "and nothing needed escaping")
    check(json.loads(lines["widest"])["display"].get("rotate_why") == "controller",
          "a choice that ran as another path says why (HW-70)")
    check(len(lines["widest"]) < MAX, f"widest object {len(lines['widest'])} B fits {MAX}")
    check(not set().union(*(keys(o) for o in got.values())) & {"mac", "ssid", "pass", "ip"},
          "no mac, ssid, pass or ip key in any object")


def main():
    lines = run()
    got = parsed(lines)
    classes(got)
    bounds(lines, got)
    print("sizes: " + ", ".join(f"{k} {len(v)}" for k, v in lines.items()))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
