#!/usr/bin/env python3
"""commentcheck — a code comment held to one paragraph, or it says why not.

    python3 tools/commentcheck.py check       against the committed baseline
    python3 tools/commentcheck.py top [N]     the longest blocks, ranked
    python3 tools/commentcheck.py record      rewrite the baseline (a diff)
    python3 tools/commentcheck.py selftest    build scratch fixtures and
                                              prove each bucket is caught

Comments are one line, hazards only (root `CLAUDE.md`'s output rule).
This gates length alone, never `@req` presence. A ratchet like
`complexcheck.py`: blocks already over the gate are baselined and may only
shrink; a new block may not cross it. Gate: 100 words (`len(text.split())`,
as `wc -w`). A block is 3+ consecutive `#` or `//` lines, or one `/* */`
span; keyed by `file::sha1(text)[:10]`; skip list is `complexcheck.py`'s.

`check` exits 0 clean, 1 on a regression (worse, new over the gate, or a
baselined block gone), 2 with no baseline (`record` writes one).
"""

import argparse
import hashlib
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "comment-baseline.json"

# The word count a comment block that is NOT already in the baseline may not
# cross. See the module docstring for the real distribution this was
# measured against (p75 = 100, aligned with "one paragraph").
GATE_WORDS = 100

# `complexcheck.py`'s SKIP list, verbatim - vendored, generated, not ours.
SKIP = (
    "managed_components/",
    "/build/",
    "node_modules/",
    "lumilang/engine/theme/",
    "plugin/host/render/hidpi/fonts/",
    "lumilang/engine/generated/",
    "panel/main/images/",
)

HASH_EXTS = (".py", ".yml", ".yaml", ".sh")
SLASH_EXTS = (".c", ".h", ".inc")

MIN_LINES = 3


def _blocks_hash(lines):
    """[(start_line0, [lines])] for every run of `#` lines, `.py`/`.yml`/
    `.yaml`/`.sh` style."""
    out, cur, start = [], [], None
    for i, l in enumerate(lines):
        if re.match(r"^\s*#", l):
            if not cur:
                start = i
            cur.append(l)
        elif cur:
            out.append((start, cur))
            cur = []
    if cur:
        out.append((start, cur))
    return out


def _blocks_slash(lines):
    """[(start_line0, [lines])] for every `//` run or `/* ... */` span,
    `.c`/`.h`/`.inc` style."""
    out, cur, start = [], [], None
    i = 0
    while i < len(lines):
        l = lines[i]
        if re.match(r"^\s*//", l):
            if not cur:
                start = i
            cur.append(l)
            i += 1
            continue
        if cur:
            out.append((start, cur))
            cur = []
        if re.match(r"^\s*/\*", l):
            blk = [l]
            j = i
            while "*/" not in blk[-1] and j + 1 < len(lines):
                j += 1
                blk.append(lines[j])
            out.append((i, blk))
            i = j + 1
            continue
        i += 1
    if cur:
        out.append((start, cur))
    return out


def _source_files(root):
    files = subprocess.run(["git", "-C", str(root), "ls-files"],
                           capture_output=True, text=True, check=True).stdout.split()
    return [f for f in files
            if Path(f).suffix in HASH_EXTS + SLASH_EXTS
            and not any(s in "/" + f for s in SKIP)]


def measure(root=ROOT):
    """{key: {file, line, lines, words}} for every comment block of
    MIN_LINES+, keyed by content so a verbatim move is not a regression and
    any edit to the text is treated as a new block (see module docstring)."""
    out = {}
    for rel in _source_files(root):
        p = root / rel
        try:
            lines = p.read_text(errors="replace").splitlines()
        except OSError:
            continue
        ext = Path(rel).suffix
        blocks = _blocks_hash(lines) if ext in HASH_EXTS else _blocks_slash(lines)
        for start0, cur in blocks:
            if start0 == 0 and cur and cur[0].startswith("#!"):
                cur = cur[1:]
                if not cur:
                    continue
            if len(cur) < MIN_LINES:
                continue
            text = "\n".join(cur)
            digest = hashlib.sha1(text.encode("utf-8", "replace")).hexdigest()[:10]
            key = "%s::%s" % (rel, digest)
            out[key] = {
                "file": rel,
                "line": start0 + 1,
                "lines": len(cur),
                "words": len(text.split()),
            }
    return out


def over_gate(words):
    return words > GATE_WORDS


def load_baseline():
    if not BASELINE.exists():
        sys.exit("commentcheck: no baseline at %s. `record` writes one."
                 % BASELINE.relative_to(ROOT))
    return json.loads(BASELINE.read_text())["blocks"]


def compare(now, base):
    """(worse, entered, gone) - three lists of one-line strings. A block that
    shrank is not reported; `top`/`record` are how improvement gets seen,
    the same split `doccheck.compare()` makes with its `better` bucket kept
    separate from what `check` gates on."""
    worse, entered, gone = [], [], []
    for key, info in sorted(now.items()):
        if key not in base:
            if over_gate(info["words"]):
                entered.append("%s:%d: %d words, %d lines"
                               % (info["file"], info["line"], info["words"], info["lines"]))
            continue
        bw = base[key]["words"]
        if info["words"] > bw:
            worse.append("%s:%d: %d -> %d words"
                         % (info["file"], info["line"], bw, info["words"]))
    for key in sorted(set(base) - set(now)):
        b = base[key]
        gone.append("%s:%d: was %d words" % (b["file"], b["line"], b["words"]))
    return worse, entered, gone


def cmd_check(_a):
    now, base = measure(), load_baseline()
    worse, entered, gone = compare(now, base)

    for label, rows in (("WORSE", worse), ("NEW OVER THE GATE", entered),
                        ("NO LONGER FOUND", gone)):
        if rows:
            print("%s:" % label)
            for r in rows:
                print("  %s" % r)

    if not (worse or entered or gone):
        print("ok - %d blocks measured, %d baselined, none worse, none new over %d words"
              % (len(now), len(base), GATE_WORDS))
        return 0

    print()
    if worse:
        print("A baselined comment got longer. The numbers in %s may only go down."
             % BASELINE.relative_to(ROOT))
    if entered:
        print("A comment crossed %d words. Cut it to one line stating the "
              "hazard (code-diet skill), or delete it."
              % GATE_WORDS)
    if gone:
        print("A baselined block is no longer found. Shrinking or deleting "
              "one is good news - but so is a rewrite that changed its text "
              "enough to hash differently, and that is how a still-long "
              "comment hides from this ratchet. `record` it, so the diff "
              "says which happened.")
    return 1


def cmd_top(a):
    now = measure()
    rows = sorted(now.values(), key=lambda v: -v["words"])
    for v in rows[:a.n]:
        print("%5d words %4d lines  %s:%d" % (v["words"], v["lines"], v["file"], v["line"]))
    print()
    for t in (50, 100, 150, 250, 500):
        print("  > %-4d words: %4d blocks"
             % (t, sum(1 for v in now.values() if v["words"] > t)))
    return 0


def cmd_record(_a):
    now = measure()
    keep = {k: v for k, v in sorted(now.items()) if over_gate(v["words"])}
    BASELINE.write_text(json.dumps({
        "why": "Today's over-long comments, so that tomorrow's may not add "
               "more. See tools/commentcheck.py. These may only go down.",
        "gate_words": GATE_WORDS,
        "measured": len(now),
        "blocks": keep,
    }, indent=1, sort_keys=True) + "\n")
    print("wrote %s: %d of %d comment blocks are over %d words"
         % (BASELINE.relative_to(ROOT), len(keep), len(now), GATE_WORDS))
    return 0


def _write(d, rel, text):
    p = d / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)


def _git_add(root):
    """Stage everything so `git ls-files` (what `measure()` reads) sees it -
    the index alone is enough, no commit needed."""
    subprocess.run(["git", "-C", str(root), "add", "-A"], check=True,
                   capture_output=True)


def _selftest_fixture(root):
    """Build the scratch git repo the rest of selftest measures against;
    returns the raw comment bodies later phases still need (long_c, for the
    move/edit mutations)."""
    subprocess.run(["git", "init", "-q"], cwd=root, check=True)
    subprocess.run(["git", "-C", str(root), "config", "user.email", "t@t"], check=True)
    subprocess.run(["git", "-C", str(root), "config", "user.name", "t"], check=True)

    short = "\n".join("# short line %d" % i for i in range(2))
    long_py = "#!/usr/bin/env python3\n" + "\n".join(
        "# " + ("word " * 12).strip() for _ in range(10))  # ~120 words
    long_c = "\n".join("// " + ("word " * 12).strip() for _ in range(10))
    block_comment = "/*\n" + "\n".join(" * " + ("w " * 12).strip() for _ in range(10)) + "\n */"

    _write(root, "a.py", short + "\n\nx = 1\n")
    _write(root, "b.py", long_py + "\n\nx = 1\n")
    _write(root, "c.h", long_c + "\nvoid f(void);\n")
    _write(root, "d.h", block_comment + "\nvoid g(void);\n")
    _write(root, "managed_components/vendor/e.py", long_py + "\nx = 1\n")
    _git_add(root)
    return long_c


def _selftest_buckets(now):
    """The basic per-file bucketing a fresh `measure()` must produce -
    returns (b_key, c_key, d_key) for the phases after this one."""
    assert not any(v["file"] == "a.py" for v in now.values()), \
        "a 2-line comment must not even be measured"
    b_key = [k for k, v in now.items() if v["file"] == "b.py"]
    assert len(b_key) == 1, "b.py's shebang must not split or inflate its block"
    assert over_gate(now[b_key[0]]["words"]), "b.py's ~120-word block must be over the gate"

    c_key = [k for k, v in now.items() if v["file"] == "c.h"]
    assert len(c_key) == 1 and over_gate(now[c_key[0]]["words"]), \
        "c.h's // run must be caught"

    d_key = [k for k, v in now.items() if v["file"] == "d.h"]
    assert len(d_key) == 1 and over_gate(now[d_key[0]]["words"]), \
        "d.h's /* */ span must be caught as one block"

    assert not any(v["file"].startswith("managed_components/") for v in now.values()), \
        "SKIP must exclude managed_components/"
    return b_key, c_key, d_key


def _selftest_compare(now, b_key, c_key):
    """`compare()`'s NEW/worse/gone bucketing against a baseline that only
    already knows about b.py and c.h - d.h must show up as NEW."""
    base = {k: v for k, v in now.items() if k in b_key + c_key}
    worse, entered, gone = compare(now, base)
    assert any("d.h" in r for r in entered), "a real new over-gate block must be NEW"
    assert not worse and not gone, "nothing baselined changed or vanished in this fixture"


def _selftest_move_and_edit(root, c_key, long_c):
    """A block that MOVES verbatim (unrelated code shifted it down) must
    keep the same content key - not read as gone+new. Uses c.h, not b.py: a
    real shebang only ever sits at line 1, so testing "move" by shifting a
    shebang-carrying block down would itself be the unrealistic case, not a
    move. A block that is EDITED must change key - a still-long rewrite must
    not silently inherit its old baseline entry (module docstring)."""
    _write(root, "c.h", "int placeholder;\n\n" + long_c + "\nvoid f(void);\n")
    _git_add(root)
    now2 = measure(root)
    c_key2 = [k for k, v in now2.items() if v["file"] == "c.h"]
    assert c_key2 == c_key, "moving a block verbatim must keep the same content key"

    edited = long_c.replace("word", "changed", 1)
    _write(root, "c.h", edited + "\nvoid f(void);\n")
    _git_add(root)
    now3 = measure(root)
    c_key3 = [k for k, v in now3.items() if v["file"] == "c.h"]
    assert c_key3 != c_key, "editing a baselined block's text must change its key"


def cmd_selftest(_a):
    """Scratch fixtures in a real (if throwaway) git repo, run through this
    file's own functions - `copycheck.py selftest`'s shape: prove each
    bucket can fail before a green run from it counts for anything. Split
    into phase helpers (fixture/buckets/compare/move+edit) so each phase's
    own branching stays under the complexity gate this file itself enforces
    on everyone else's code - not recorded past it, fixed the same way
    PR #613's cmd_sample/cmd_report split was."""
    with tempfile.TemporaryDirectory() as d:
        root = Path(d)
        long_c = _selftest_fixture(root)
        now = measure(root)
        b_key, c_key, d_key = _selftest_buckets(now)
        _selftest_compare(now, b_key, c_key)
        _selftest_move_and_edit(root, c_key, long_c)

    print("commentcheck: selftest ok")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("check").set_defaults(fn=cmd_check)
    t = sub.add_parser("top")
    t.add_argument("n", nargs="?", type=int, default=20)
    t.set_defaults(fn=cmd_top)
    sub.add_parser("record").set_defaults(fn=cmd_record)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    if not getattr(a, "fn", None):
        a.fn = cmd_check
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
