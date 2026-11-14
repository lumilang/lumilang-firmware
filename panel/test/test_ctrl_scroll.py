#!/usr/bin/env python3
"""Build and run test_ctrl_scroll.c: the control channel's SCROLL and SCROLLTO through lumilang_node_reveal, on the records build.

    python3 panel/test/test_ctrl_scroll.py            build and run
    python3 panel/test/test_ctrl_scroll.py --help     this text

The two verbs' arms of handle_line() and run_scroll() are cut out of panel/main/ctrl_channel.c, which needs the IDF to
build whole, and run over a document on the records rig: an offset held to the content, a row brought into view and an
unknown id refused.

@req LAB-13
@req LAB-1
"""
import re
import sys
from pathlib import Path

from lumilang_cc import _cache, run

SOURCE = Path(__file__).resolve().parents[2] / "panel" / "main" / "ctrl_channel.c"
PIECES = {
    "state": re.compile(r"^static char s_scroll_id\[64\];\n.*?^static volatile bool s_scroll_pending;\n", re.S | re.M),
    "run": re.compile(r"^static void run_scroll\(void\)\n\{\n.*?^\}\n", re.S | re.M),
    "arms": re.compile(r'^    \} else if \(sscanf\(line, "SCROLLTO .*?(?=^    \} else if \((?!sscanf\(line, "SCROLL))', re.S | re.M),
}


def cut():
    """The include test_ctrl_scroll.c reads: the verbs' state, run_scroll() and scroll_line(), handle_line()'s two arms."""
    text = SOURCE.read_text()
    found = {name: pattern.search(text) for name, pattern in PIECES.items()}
    missing = [name for name, match in found.items() if not match]
    if missing:
        sys.exit(f"test_ctrl_scroll: {', '.join(missing)} not found in {SOURCE}")
    folder = _cache() / "ctrl_scroll"
    folder.mkdir(exist_ok=True)
    body = (found["state"].group(0) + found["run"].group(0) + "static void scroll_line(char *line)\n{\n    int x = 0;\n"
            "    if (false) {\n" + found["arms"].group(0) + "    }\n}\n")
    target = folder / "ctrl_scroll_cut.inc"
    if not target.exists() or target.read_text() != body:
        target.write_text(body)
    return folder


if __name__ == "__main__":
    flags = () if {"-h", "--help", "--where"} & set(sys.argv[1:]) else (f"-I{cut()}",)
    sys.exit(run("test_ctrl_scroll", __doc__, cflags=flags, records=True))
