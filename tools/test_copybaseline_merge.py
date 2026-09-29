#!/usr/bin/env python3
"""
Two branches that each rewrite lines of tools/copy-baseline.json merge without
stopping, because .gitattributes says `merge=union` for it - and the same
scenario stops without that attribute, so the test is shown able to fail. The
merged file still reads as JSON, which is all `copycheck check` asks of it.
Plain asserts, needs only git: `python3 tools/test_copybaseline_merge.py`.

@req CI-10
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASELINE = "tools/copy-baseline.json"
KEYS = [f"{i:016x}" for i in range(0, 0x100, 0x10)]


def git(cwd, *args, check=True):
    r = subprocess.run(["git", "-C", str(cwd), *args], capture_output=True, text=True)
    if check and r.returncode:
        sys.exit(f"git {' '.join(args)}: {r.stderr.strip()}")
    return r


def baseline(counts):
    body = ",\n".join(f'    "{k}": {n}' for k, n in sorted(counts.items()))
    return '{\n  "version": 1,\n  "fingerprints": {\n' + body + "\n  }\n}\n"


def scenario(attributes):
    """Merge two branches that each changed neighbouring lines; return the result."""
    with tempfile.TemporaryDirectory() as tmp:
        repo = Path(tmp)
        git(repo, "init", "-q", "-b", "main")
        for k, v in (("user.name", "t"), ("user.email", "t@example.com")):
            git(repo, "config", k, v)
        (repo / "tools").mkdir()
        (repo / ".gitattributes").write_text(attributes)
        base = {k: 1 for k in KEYS}
        (repo / BASELINE).write_text(baseline(base))
        git(repo, "add", "-A")
        git(repo, "commit", "-q", "-m", "base")
        # one branch swaps KEYS[3] for a fingerprint that sorts right beside it,
        # the other does the same to KEYS[4]: hunks that touch, as in real life
        for name, old, new in (("a", KEYS[3], KEYS[3][:-1] + "1"), ("b", KEYS[4], KEYS[4][:-1] + "1")):
            git(repo, "checkout", "-q", "-b", name, "main")
            counts = dict(base)
            del counts[old]
            counts[new] = 1
            (repo / BASELINE).write_text(baseline(counts))
            git(repo, "commit", "-q", "-am", name)
        git(repo, "checkout", "-q", "a")
        merged = git(repo, "merge", "-q", "--no-edit", "b", check=False)
        text = (repo / BASELINE).read_text() if merged.returncode == 0 else None
        return merged.returncode, text


def main():
    attrs = (ROOT / ".gitattributes").read_text()
    have = git(ROOT, "check-attr", "merge", "--", BASELINE).stdout.strip()
    assert have.endswith(": merge: union"), f"{BASELINE} is not merge=union: {have!r}"

    rc, text = scenario(attrs)
    assert rc == 0, "two branches rewriting neighbouring baseline lines stopped on a conflict"
    got = json.loads(text)["fingerprints"]
    for k in (KEYS[3][:-1] + "1", KEYS[4][:-1] + "1"):
        assert k in got, f"{k} (one branch's fingerprint) is missing from the merge"
    print("ok    two branches' neighbouring rewrites merge, and the result reads as JSON")

    rc, _ = scenario("")
    assert rc != 0, "without the attribute the scenario merged cleanly, so it proves nothing"
    print("ok    the same two branches conflict without the attribute (able to fail)")


if __name__ == "__main__":
    main()
