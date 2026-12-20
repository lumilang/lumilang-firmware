#!/usr/bin/env python3
"""Fuzz this tree's C parsers that take untrusted bytes, under ASan+UBSan.

    python3 tools/fuzzcheck.py                    every target, default budget
    python3 tools/fuzzcheck.py luminode               one target by name
    python3 tools/fuzzcheck.py luminode ws_wire       more than one, not all
    python3 tools/fuzzcheck.py --runs 5000000      a specific iteration count
    python3 tools/fuzzcheck.py --time 300          a wall-clock budget instead,
                                                   per target (not split across them)
    python3 tools/fuzzcheck.py --where             what each target needs, nothing built
    python3 tools/fuzzcheck.py --corpus-root /some/durable/dir
                                                   persist discoveries across runs,
                                                   one subdirectory per target
                                                   (see k8s/ci-runners/fuzz-runner.yml)

One command over independent libFuzzer harnesses, the way
`lumilangcheck.js`/`glyphcheck.py`/`complexcheck.py` are the one entry point for
their own checks rather than a file someone has to know to look for:

    luminode           panel/test/fuzz_luminode.py           lumilang/engine/luminode.c -
                    the lumilang document parser (issue #258)
    samsung_proto   plugin/test/fuzz_samsung_proto.py  plugin/plugins/samsung-proto/
                    samsung_proto.c - bytes off a real network device
    ws_wire         plugin/test/fuzz_ws_wire.py         plugin/caps/cap_ws/ws_wire.c -
                    the websocket wire format test_ws_wire.c exercises
    json_stream     plugin/test/fuzz_json_stream.py     panel/components/json_stream/ -
                    the streaming JSON query reader; named only, never in the
                    default set (fuzz.yml's `targets` input runs it)
    python          plugin/test/fuzz_python.py          a document's script through
                    MicroPython's compiler and VM and cap_python's `lumilang` module;
                    named only, 64-bit here (`fuzz_python.py` alone builds 32-bit)
    ssdp_reply, player_reply, ble_report, setup_line, wifi_form
                    plugin/test/fuzz_outside_text.py   the readers of text from
                    outside the panel - named only; CI replays them in seconds
                    (that file's own `--help`)
    lumilang_doc, lumilang_state, lumilang_image, lumilang_scene3d, lumilang_expr
                    lumilang/fuzz/fuzz_lumilang.py            the renderer itself, lumilang.c on
                    the real host LVGL at 480x480 - named only, never in the
                    default set (each is a separate, slower build)

Each is independently runnable and documented (its own `--help`); this wraps
`build_and_run()` from each rather than reimplementing them, so there is
exactly one place that knows how to compile and seed each target.

AUTONOMOUSLY REPEATABLE, BY CONSTRUCTION. Every target is libFuzzer:
coverage-guided, so a run explores inputs a person did not write by mutating
whatever already increased coverage, and it needs no oracle beyond the
sanitizers - a crash is ASan or UBSan aborting the process, not a comparison
against an expected output. Re-running this costs nothing but CPU: it builds
fresh each time (a few seconds), seeds from the committed `fuzz_*_seeds/`
corpus plus the tree's own real documents/fixtures, and reports clean or not.

By default each run gets a fresh scratch corpus directory, discarded on
exit, so two runs a week apart explore independently rather than picking up
where the last left off. Pass `--corpus-root` to change that: it makes each
target's discoveries durable across runs, at `<root>/<target>/` - see
`k8s/ci-runners/fuzz-runner.yml`, which points it at a mounted volume so a
scheduled run keeps what an earlier one found.

NOT A SCHEDULED JOB ITSELF. This is a command a person or a CI job runs; it
does not install one. `.github/workflows/fuzz.yml` is that job, running this
on a schedule against the volume `fuzz-runner.yml` provisions.

Needs clang (libFuzzer is a clang feature). `samsung_proto` and `json_stream`
also need lwjson (fetched at its pin, as plugin/test/host_tests.sh does);
`luminode` and `ws_wire` need nothing beyond the tree itself.

Does NOT run fuzz_luminode.py's `--no-gencheck`-guarded staleness check on
`lumilang/engine/generated/` (that needs gperf, which this file's target image
does not carry, and which `python3 tools/lumilanggen.py --check` already
verifies elsewhere in CI) - this file calls each target's `build_and_run()`
directly rather than its `main()`, so that check never runs from here.
"""
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "plugin" / "test"))

sys.path.insert(0, str(ROOT / "lumilang" / "fuzz"))
import fuzz_lumilang          # noqa: E402
import fuzz_json_stream    # noqa: E402
import fuzz_python         # noqa: E402
import fuzz_luminode          # noqa: E402
import fuzz_outside_text   # noqa: E402
import fuzz_samsung_proto  # noqa: E402
import fuzz_ws_wire        # noqa: E402

TARGETS = ("luminode", "samsung_proto", "ws_wire")
# The renderer's own targets (lumilang/fuzz/fuzz_lumilang.py): named only, so the nightly job's budget is a choice.
LUMILANG_TARGETS = tuple(f"lumilang_{t}" for t in fuzz_lumilang.TARGETS)
# Named only: both fuzz runners are busy from about 02:37 to 06:06 UTC already.
TEXT_TARGETS = tuple(fuzz_outside_text.TARGETS)
NAMED_TARGETS = ("json_stream", "python") + TEXT_TARGETS + LUMILANG_TARGETS
DEFAULT_RUNS = 3_000_000


def where():
    print("-- luminode --")
    print(f"clang   {fuzz_luminode.clang()}")
    for s in fuzz_luminode.SOURCES:
        print(f"src     {s} ({'present' if s.exists() else 'MISSING'})")
    print(f"seeds   {fuzz_luminode.SEED_DIRS[0]} "
          f"({len(list(fuzz_luminode.SEED_DIRS[0].iterdir()))} files)")

    print("-- samsung_proto --")
    print(f"clang   {fuzz_samsung_proto.clang()}")
    try:
        print(f"lwjson  {fuzz_samsung_proto.harness.lwjson_dir()}")
    except SystemExit as e:
        print(f"lwjson  MISSING ({e})")
    for s in fuzz_samsung_proto.SOURCES:
        print(f"src     {s} ({'present' if s.exists() else 'MISSING'})")

    print("-- text from outside --")
    print(f"targets {', '.join(TEXT_TARGETS)} (plugin/test/fuzz_outside_text.py)")

    print("-- lumilang_* --")
    print(f"targets {', '.join(LUMILANG_TARGETS)} (lumilang/fuzz/fuzz_lumilang.py --where for the rest)")

    print("-- json_stream --")
    print(f"src     {', '.join(str(source) for source in fuzz_json_stream.SOURCES)}")

    print("-- python --")
    print(f"src     MicroPython's embed package at {fuzz_python.ROOT / 'plugin' / 'caps' / 'cap_python' / 'micropython.json'}")

    print("-- ws_wire --")
    print(f"clang   {fuzz_ws_wire.clang()}")
    for s in fuzz_ws_wire.SOURCES:
        print(f"src     {s} ({'present' if s.exists() else 'MISSING'})")


def run_one(name, budget, corpus_root=None):
    corpus_dir = Path(corpus_root) / name if corpus_root else None
    print(f"== {name} ==")
    t0 = time.time()
    with tempfile.TemporaryDirectory(prefix=f"fuzzcheck-{name}-") as tmp:
        tmp = Path(tmp)
        if name == "luminode":
            exit_code = fuzz_luminode.build_and_run(tmp, budget, corpus_dir)
        elif name == "ws_wire":
            exit_code = fuzz_ws_wire.build_and_run(tmp, budget, corpus_dir)
        elif name == "json_stream":
            exit_code = fuzz_json_stream.build_and_run(tmp, budget, corpus_dir)
        elif name == "python":
            exit_code = fuzz_python.build_and_run(tmp, budget, corpus_dir, bits=64)
        elif name in TEXT_TARGETS:
            exit_code = fuzz_outside_text.build_and_run(tmp, budget, corpus_dir, name)
        elif name in LUMILANG_TARGETS:
            exit_code = fuzz_lumilang.build_and_run(tmp, budget, corpus_dir, name[len("lumilang_"):])
        elif name == "samsung_proto":
            exit_code = fuzz_samsung_proto.build_and_run(tmp, budget, corpus_dir)
        else:
            raise ValueError(name)
    dt = time.time() - t0
    print(f"== {name}: {'ok' if exit_code == 0 else 'FAILED'} ({dt:.1f}s wall) ==")
    return exit_code


def parse_args(args):
    """Manual parsing, matching this tree's other fuzz_*.py drivers: no
    positional argument is a flag's value, so `--runs 5000` never gets its
    `5000` mistaken for a target name."""
    named, runs, secs, corpus_root = [], None, None, None
    show_where = show_help = False
    i = 0
    while i < len(args):
        a = args[i]
        if a in ("-h", "--help"):
            show_help = True
        elif a == "--where":
            show_where = True
        elif a == "--runs":
            i += 1
            runs = int(args[i])
        elif a == "--time":
            i += 1
            secs = int(args[i])
        elif a == "--corpus-root":
            i += 1
            corpus_root = args[i]
        elif a.startswith("-"):
            sys.exit(f"unknown flag {a!r}")
        else:
            if a not in TARGETS + NAMED_TARGETS:
                sys.exit(f"unknown target {a!r}; choose from {', '.join(TARGETS + NAMED_TARGETS)}")
            named.append(a)
        i += 1
    return named, runs, secs, corpus_root, show_where, show_help


def main():
    named, runs, secs, corpus_root, show_where, show_help = parse_args(sys.argv[1:])
    if show_help:
        print(__doc__)
        return 0
    if show_where:
        where()
        return 0

    targets = named or list(TARGETS)
    if secs is not None:
        budget = [f"-max_total_time={secs}"]
    else:
        budget = [f"-runs={runs if runs is not None else DEFAULT_RUNS}"]

    exit_code = 0
    for name in targets:
        exit_code |= run_one(name, budget, corpus_root) or 0
    return 1 if exit_code else 0


if __name__ == "__main__":
    sys.exit(main())
