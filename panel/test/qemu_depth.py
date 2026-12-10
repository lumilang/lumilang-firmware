#!/usr/bin/env python3
"""A document nested past the LVGL task's bounds, refused in QEMU with the screen kept and the task alive.

Full lab (espsim boots the esp32c3 image):

    python3 panel/test/qemu_depth.py [--no-build]

- Four nested component instances of six boxes each: 53 JSON levels written out. Before the scopes
  walk was bounded it overflowed the LVGL task on QEMU esp32s3 and reset the panel; now F66.
- LUMILANG_MAX_DEPTH widget levels build; one more is refused (F108).
- A written-out depth of LUMINODE_MAX_DEPTH is walked; it is then refused for its widget depth, not its JSON.
After each refusal the panel answers `ALIVE` and the next document builds: it did not reset.

@req DEV-21
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402  - the emulator's own console helpers

MAX_DEPTH = int(re.search(r"#define LUMILANG_MAX_DEPTH (\d+)", (ROOT / "lumilang/include/lumilang.h").read_text())[1])
EXPR = "50 + 40 * sin(((((((i * 45)))))))"   # LUMIEXPR_MAX_DEPTH deep: the top, sin's argument, six parentheses
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        fails.append(what)


def box(kid):
    return {"type": "box", "width": "fill", "height": "fill", "padding": 1, "class": "lc", "children": [kid]}


def chain(k, b, leaf):
    """A box, then `k` nested instances, each rooted in `b` nested boxes; the last around `leaf`."""
    doc = {"lumilang": 1, "id": f"k{k}b{b}",
           "classes": {"lc": {"background-color": "surface-2", "border-radius": "2mm", "clip": True, "opacity": 90}},
           "components": {}}
    for i in range(k):
        inner = {"type": f"c{i + 1}", "id": f"i{i + 1}"} if i + 1 < k else leaf
        for _ in range(b):
            inner = box(inner)
        doc["components"][f"c{i}"] = {"root": inner}
    doc["root"] = box({"type": "c0", "id": "i0"})
    return doc


POLYGON = {"type": "polygon", "width": "fill", "height": "fill",
           "points": [[0, 100], {"repeat": {"count": 8, "x": "{i / (total - 1) * 100}", "y": "{" + EXPR + "}"}},
                      [100, 100]],
           "style": {"stroke-color": "accent", "fill-color": "accent", "stroke-width": 2}}


def push(doc, timeout=60.0):
    """LUMILANG `doc`; its @@LUMILANG reply as a dict, and the console text after it."""
    off = espsim.log_size()
    espsim.send("LUMILANG " + json.dumps(doc, separators=(",", ":")))
    said = espsim.wait_for(r"@@LUMILANG \{.*\}", off, timeout) or ""   # the whole line: the answer is read out of it
    m = re.search(r"@@LUMILANG (\{.*\})", said)
    return (json.loads(m[1]) if m else None), said


def alive():
    off = espsim.log_size()
    espsim.send("ALIVE")
    return bool(espsim.wait_for(r"@@HERE", off, 10.0))


def boot(description):
    """The launcher image built (unless --no-build) and booted in the emulator."""
    parser = argparse.ArgumentParser(description=description.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    if not parser.parse_args().no_build:
        subprocess.run(["espsim", "build", "launcher"], check=True)
    subprocess.run(["espsim", "stop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)   # none may be running
    subprocess.run(["espsim", "start"], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["espsim", "wait-boot", "--timeout", "120"], check=True, stdout=subprocess.DEVNULL)


def main():
    boot(__doc__)

    r, said = push(chain(4, 6, {"type": "polygon"}))
    check(r is not None and not r["ok"] and "F66" in said, "4 nested instances of 6 boxes are refused (F66), no overflow")
    check(alive(), "...and the panel still answers, not reset")

    k = (MAX_DEPTH - 2) // 2   # 1 + k * 2 + 1 levels with one box an instance; the expression leaf at the bottom
    r, said = push(chain(k, 1, POLYGON))
    check(r is not None and r["ok"] and r.get("depth") == MAX_DEPTH,
          f"{MAX_DEPTH} levels with an 8-deep expression at the bottom build ({r})")
    r, said = push(chain(k, 1, box(POLYGON)))
    check(r is not None and not r["ok"] and "F108" in said, f"{MAX_DEPTH + 1} levels are refused (F108)")
    check(alive(), "...and the panel still answers, not reset")

    r, said = push(chain(6, 2, {"type": "box", "style": {"x": {"y": {"z": 1}}}}))   # 32 written out
    check(r is not None and not r["ok"] and "F108" in said and "F66" not in said,
          "a document 32 JSON levels deep written out is walked, then refused for its widget depth")
    check(alive(), "...and the panel still answers, not reset")
    print(f"qemu_depth: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
