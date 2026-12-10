#!/usr/bin/env python3
"""A document past the heap's headroom, refused in QEMU with the screen kept and the task alive.

Full lab or tinylab (espsim boots the esp32c3 image); a lab check, not a CI step:

    python3 panel/test/qemu_headroom.py [--no-build]

- A small document builds.
- 20,000 labels from two nested repeats, under the record limit, are refused where one allocation would cut into
  LUMINODE_HEAP_RESERVE (F110, with the bytes asked and the bytes free then), no document costed beforehand.
- The small document is put back (F6), the panel answers `ALIVE`, a second refusal leaves the heap where the first
  left it, and the next document builds: it did not reset.

@req DEV-24 @req CAP-1
"""
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import qemu_depth  # noqa: E402  - the emulator's console helpers: boot, push, alive, check
from qemu_depth import espsim  # noqa: E402

SMALL = {"lumilang": 1, "id": "small", "root": {"type": "col", "children": [{"type": "label", "id": "before", "text": "before"}]}}
LABEL = {"type": "label", "text": "{i}"}
BIG = {"lumilang": 1, "id": "big", "root": {"type": "col", "children": [
    {"type": "repeat", "count": 200, "children": [
        {"type": "row", "children": [{"type": "repeat", "count": 99, "children": [LABEL]}]}]}]}}


def heap_free():
    """The panel's free internal heap and its lowest since boot, from HEALTH; (None, None) when it does not answer."""
    off = espsim.log_size()
    espsim.send("HEALTH")
    reply = re.search(r"@@HEALTH (\{.*\})", espsim.wait_for(r"@@HEALTH \{.*\}", off, 10.0) or "")
    answer = json.loads(reply[1]) if reply else {}
    return answer.get("heap_int"), answer.get("heap_min")


def refused_at_headroom():
    """BIG pushed: whether F110 refused it with its bytes, and whether the small document went back up."""
    reply, said = qemu_depth.push(BIG, 120.0)
    numbers = re.search(r"F110\x1f(\d+)\x1f(\d+)\x1f(\d+)", said)
    if numbers:
        print(f"        F110: {numbers[1]} B asked, {numbers[2]} B reserve, {numbers[3]} B free then")
    return reply is not None and not reply["ok"] and numbers is not None, "F6\x1f" in said


def main():
    qemu_depth.boot(__doc__)
    reply, _ = qemu_depth.push(SMALL)
    qemu_depth.check(reply is not None and reply["ok"], f"the small document builds ({reply})")
    before, _ = heap_free()
    refused, restored = refused_at_headroom()
    qemu_depth.check(refused, "20,000 labels are refused at the heap's headroom (F110), with the bytes asked and free")
    qemu_depth.check(restored, "the small document is put back (F6)")
    qemu_depth.check(qemu_depth.alive(), "the panel still answers, not reset")
    after, _ = heap_free()
    refused, _ = refused_at_headroom()
    again, lowest = heap_free()
    print(f"        internal heap free: {before} B before, {after} B after one refusal, {again} B after two; lowest {lowest} B")
    qemu_depth.check(refused and after is not None and again == after, "a second refusal leaves the heap where the first left it")
    reply, _ = qemu_depth.push(SMALL)
    qemu_depth.check(reply is not None and reply["ok"], "and the next document builds")
    print(f"qemu_headroom: {len(qemu_depth.fails)} failed")
    return 1 if qemu_depth.fails else 0


if __name__ == "__main__":
    sys.exit(main())
