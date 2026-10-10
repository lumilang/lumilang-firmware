#!/usr/bin/env python3
"""partgraph shown able to fail: an upward call, a part missing from the table, a stale baseline entry,
and the two false positives (a comment, a local variable named like a function). @req CI-31"""
import io
import sys
import tempfile
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import partgraph  # noqa: E402

TABLE = """| # | layer | parts |
|---|---|---|
| 0 | low | `lumilang_a.inc` |
| 1 | high | `lumilang_b.inc` `lumilang.c` |
"""
LOW = "static int low_work(int x) { return x; }\n"
HIGH = "static int high_work(int x) { return x + 1; }\nstatic int use(int x) { return low_work(x); }\n"


def run(files, baseline=""):
    """(exit code, output) of `check` over a scratch renderer with `files`."""
    with tempfile.TemporaryDirectory() as scratch:
        main = Path(scratch)
        for file_name, text in files.items():
            (main / file_name).write_text(text)
        (main / "CLAUDE.md").write_text(TABLE)
        (main / "base.txt").write_text(baseline)
        partgraph.MAIN, partgraph.LAYER_DOCUMENT, partgraph.BASELINE = main, main / "CLAUDE.md", main / "base.txt"
        captured = io.StringIO()
        with redirect_stdout(captured):
            code = partgraph.command_check()
        return code, captured.getvalue()


def expect(name, got, code, text=""):
    if got[0] != code or text not in got[1]:
        sys.exit(f"FAIL {name}: exit {got[0]} (want {code}), output {got[1]!r}")
    print("ok", name)


def main():
    base = {"lumilang_a.inc": LOW, "lumilang_b.inc": HIGH, "lumilang.c": ""}
    expect("downward call is free", run(base), 0)
    up = dict(base, **{"lumilang_a.inc": LOW + "static int up(int x) { return high_work(x); }\n"})
    expect("upward call fails", run(up), 1, "NEW upward call: lumilang_a.inc -> lumilang_b.inc: high_work")
    expect("baselined upward call passes", run(up, "lumilang_a.inc -> lumilang_b.inc: high_work\n"), 0)
    expect("stale baseline entry fails", run(base, "lumilang_a.inc -> lumilang_b.inc: high_work\n"), 1, "GONE")
    expect("part missing from the table", unlisted_part_result(base), 1, "not in the Layers table")
    comment = dict(base, **{"lumilang_a.inc": LOW + "/* high_work(x) is called by nobody */\n"})
    expect("a comment makes no edge", run(comment), 0)
    local = dict(base, **{"lumilang_a.inc": LOW + "static int f(int high_work) { return high_work; }\n"})
    expect("a local named like a function makes no edge", run(local), 0)
    prototype_part = dict(base, **{"lumilang_a.inc": "static int high_work(int x);\n" + LOW})
    expect("a prototype makes no edge, but is a forward declaration", run(prototype_part), 1, "NEW forward declaration: forward: high_work")
    expect("a baselined forward declaration passes", run(prototype_part, "forward: high_work\n"), 0)
    callback = dict(base, **{"lumilang_a.inc": LOW + "static void g(void) { reg(1, high_work, 2); }\n"})
    expect("a bare callback argument is an edge", run(callback), 1, "high_work")


def unlisted_part_result(base):
    try:
        return run(dict(base, **{"lumilang_c.inc": ""}))
    except SystemExit as refusal:
        return (1, str(refusal))


if __name__ == "__main__":
    main()
