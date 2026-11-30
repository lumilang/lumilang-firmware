"""Shared corpus-priming helper for this tree's libFuzzer harnesses.

Each `fuzz_*.py` driver (panel/test/fuzz_luminode.py,
plugin/test/fuzz_samsung_proto.py, plugin/test/fuzz_ws_wire.py) needs the
same two kinds of seed: the tree's own real documents/fixtures, and
deliberate truncations of them at every offset - issue #258's own list asks
for "truncation at every offset of a valid document" rather than trusting
random mutation to find the boundary.

Truncations are NOT committed: a 2 KB document truncated at every offset is
~2,000 near-duplicate one-byte-shorter files, which is corpus noise, not a
corpus. They are generated into a scratch directory each run instead, which
is exactly as repeatable (the real documents they are truncated from ARE
committed, in the tree they already live in) and does not bloat git with a
few hundred KB of redundant bytes per fuzz target.

The hand-written adversarial cases (empty key, duplicate keys, embedded NUL,
...) are NOT generated here - those are committed directly, one file each, in
each target's own `fuzz_*_seeds/` directory, because each one is a distinct,
meaningful case worth reading by name rather than a mechanical derivative of
another file.
"""
import argparse
import shutil
from pathlib import Path

# A truncated prefix of a file longer than this is truncated at every offset
# up to this cap, then at a coarser stride - so a handful of tiny fixtures
# still get complete per-byte coverage (the case #258 actually asks for)
# without one large fixture alone generating tens of thousands of files.
DENSE_CAP = 4096
COARSE_STRIDE = 17


def prime_corpus(scratch_dir, seed_dirs, whole_files, truncate_files=()):
    """Populate `scratch_dir` (created if needed) with:

      - a copy of every file in every directory in `seed_dirs` (the
        committed, hand-written adversarial cases)
      - a copy of every file in `whole_files` (the tree's own documents,
        used whole - most of a fixture's value is in its full shape)
      - a truncated prefix of every file in `truncate_files`, at every
        offset up to DENSE_CAP bytes and every COARSE_STRIDE'th offset
        beyond that. Keep this list to one or two representative,
        reasonably small documents: truncating a whole corpus at every
        offset is thousands of near-duplicate files for no more signal
        than a handful of well-chosen ones give.

    Returns `scratch_dir` as a `Path`, meant to be passed to the fuzz binary
    as its (writable) first corpus argument - libFuzzer reads every
    directory given to it but only ever writes new finds to the first one.
    """
    scratch_dir = Path(scratch_dir)
    scratch_dir.mkdir(parents=True, exist_ok=True)

    n = 0
    for d in seed_dirs:
        d = Path(d)
        if not d.is_dir():
            continue
        for f in sorted(d.iterdir()):
            if f.is_file():
                shutil.copy(f, scratch_dir / f"seed_{n}_{f.name}")
                n += 1

    for f in whole_files:
        f = Path(f)
        if f.is_file():
            shutil.copy(f, scratch_dir / f"real_{n}_{f.name}")
            n += 1

    t = 0
    for f in truncate_files:
        f = Path(f)
        if not f.is_file():
            continue
        data = f.read_bytes()
        stop = min(len(data), DENSE_CAP)
        offsets = list(range(0, stop)) + list(range(stop, len(data), COARSE_STRIDE))
        for off in offsets:
            (scratch_dir / f"trunc_{t}_{off}_{f.name}").write_bytes(data[:off])
            t += 1

    return scratch_dir


def real_docs(root, patterns):
    """Every file under `root` matching any of `patterns` (glob, recursive)."""
    root = Path(root)
    out = []
    for pat in patterns:
        out.extend(sorted(root.rglob(pat)))
    return out


def argument_parser(description, default_runs):
    """A driver's options: a budget (--time or --runs) and --corpus-dir; it may add its own."""
    parser = argparse.ArgumentParser(description=description, formatter_class=argparse.RawDescriptionHelpFormatter)
    limits = parser.add_mutually_exclusive_group()
    limits.add_argument("--time", type=int, help="wall-clock seconds")
    limits.add_argument("--runs", type=int, default=default_runs, help=f"iterations (default {default_runs})")
    parser.add_argument("--corpus-dir", type=Path, help="durable corpus directory")
    return parser


def budget(arguments):
    """libFuzzer's flags for the budget argument_parser() read."""
    return [f"-max_total_time={arguments.time}" if arguments.time is not None else f"-runs={arguments.runs}"]


def run_options(arguments, default_runs):
    """libFuzzer's budget from `--time` or `--runs`, and `--corpus-dir`'s directory or None."""
    options = argument_parser(None, default_runs).parse_known_args(arguments)[0]
    return budget(options), options.corpus_dir
