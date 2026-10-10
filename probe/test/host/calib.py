#!/usr/bin/env python3
"""Turn probe/test/runs/*.jsonl into the frames the backtest's world model is
calibrated against: for every answer a person gave, what the probe was
driving at that moment, as far as the transcript says.

One line per answer, tab-separated: file, index, question id, recorded
answer, and a ;-joined state (blink=, pull=, panel=, roles=, timing=, init=,
verdict=, fix=, pattern=). `backtest calib` replays each frame through the
world model and the operator and compares. Stdlib only.
"""
import json
import sys
from pathlib import Path

RUNS = Path(__file__).resolve().parent.parent / "runs"

PATTERN = {
    "rgb.saw": "bars", "discover.saw": "bars", "rgb.colour": "bars",
    "rgb.colour.ok": "bars", "rescue.seen": "bars", "bl.hold": "bars",
    "refine.red": "red", "refine.edges": "corners", "refine.edges.again": "corners",
    "panel.corner": "tl", "panel.shape": "tl", "rgb.scan": "control",
}


def ints(v):
    return ",".join(str(int(x)) for x in v)


def frames(path):
    state = {}
    out = []
    lines = [json.loads(line) for line in path.read_text().splitlines() if line.strip()]
    head = lines[0] if lines and ("_expect" in lines[0] or "_note" in lines[0]) else {}
    for i, e in enumerate(lines):
        t = e.get("t")
        if t == "driving" and e.get("how") == "pull":
            state["pull"] = "up:%s|down:%s|driven:%s" % (
                ints(e.get("up", [])), ints(e.get("down", [])), ints(e.get("driven", [])))
        elif t == "driving":
            state["blink"] = "%s:%d" % (ints(e["pins"]), e.get("level", 1))
        elif t == "released":
            if e.get("what") == "colour-line pulls":
                state.pop("pull", None)
            else:
                state.pop("blink", None)
        elif t == "verdict" and "backlight" in e:
            state["verdict"] = "%d:%d" % (e["backlight"], 1 if e.get("active", "high") == "high" else 0)
        elif t == "trying":
            for k in ("roles", "timing", "panel", "init", "fix"):
                state.pop(k, None)
            state["cand"] = e.get("id", "")
        elif t == "roles":
            keys = ("de", "vsync", "hsync", "pclk", "backlight") if e["bus"] == "rgb" else (
                ("sck", "mosi", "miso", "cs", "dc", "rst", "backlight") if e["bus"] == "spi"
                else ("wr", "rd", "dc", "cs", "rst", "backlight"))
            sig = [e.get(k, -1) for k in keys]
            state["roles"] = "%s|%s|%s" % (e["bus"], ints(sig), ints(e.get("data", [])))
            state.pop("panel", None)
        elif t == "rgb_timing":
            state["timing"] = ints([e["h_res"], e["v_res"], e["hpw"], e["hbp"], e["hfp"],
                                    e["vpw"], e["vbp"], e["vfp"], e["pclk_hz"],
                                    e["hsync_idle_low"], e["vsync_idle_low"],
                                    e["de_idle_high"], e["pclk_neg"]])
        elif t == "panel" and e.get("up") and "board" in e and "roles" not in state:
            state["panel"] = e["board"]
            if "other edge" in e.get("msg", ""):
                state["fix"] = state.get("fix", "") + "edge,"
        elif t == "panel" and e.get("up") and "other edge" in e.get("msg", ""):
            state["fix"] = state.get("fix", "") + "edge,"
        elif t == "init":
            state["init"] = ints([e["cs"], e["sck"], e["sda"]])
        elif t == "fix" and e.get("apply") == "rgb_ele_order":
            state["fix"] = state.get("fix", "") + ("bgr," if e.get("to") == "BGR" else "rgb,")
        elif t == "fix" and e.get("apply") == "offset":
            state["fix"] = state.get("fix", "") + "dx%d," % e.get("dx", 0)
        elif t == "fix" and e.get("apply") == "data_order":
            state["fix"] = state.get("fix", "") + "order:%s," % e.get("why", "")
        elif t == "answer" and e.get("id"):
            qid = e["id"]
            if qid.endswith(".describe"):
                continue
            val = e.get("value")
            st = dict(state)
            st["pattern"] = PATTERN.get(qid, "lamp")
            out.append((path.name, i, qid, "null" if val is None else str(val),
                        ";".join("%s=%s" % kv for kv in sorted(st.items()))))
    return head, out


def main():
    target = sys.argv[1] if len(sys.argv) > 1 else None
    rows = []
    for p in sorted(RUNS.glob("*.jsonl")):
        head, fr = frames(p)
        note = head.get("_note", "")
        low = note.lower()
        grade = ("constructed" if note.startswith("CONSTRUCTED") else
                 "reconstructed" if "reconstruct" in low or "partially" in low
                 else "recorded")
        for f in fr:
            rows.append((grade,) + f)
    text = "".join("\t".join(str(c).replace("\t", " ") for c in r) + "\n" for r in rows)
    if target:
        Path(target).write_text(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
