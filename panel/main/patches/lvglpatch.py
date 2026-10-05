#!/usr/bin/env python3
"""lvglpatch - lvgl/*.patch beside this file, over the LVGL tree a build already has.

    python3 panel/main/patches/lvglpatch.py <lvgl dir>

LVGL arrives pristine from the component manager (the board) or a read-only
mount (a tinylab), so the patches apply to copies of the files they touch, in
a tools/fetchdep.py cache directory keyed on those files' and the patches'
bytes. Prints that directory, then each patched path relative to it. A build
compiles each copy in place of its original, with -iquote at the original's
directory for its relative includes: units() for the Python tiers,
panel/main/CMakeLists.txt for the board. A patch that no longer applies exits
2, so bumping LVGL re-checks every patch.

@req REG-7
"""
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PATCHES = HERE / "lvgl"
sys.path.insert(0, str(HERE.parent.parent.parent / "tools"))
import fetchdep  # noqa: E402


class PatchError(Exception):
    pass


def patches():
    return sorted(PATCHES.glob("*.patch"))


def touched():
    """Every path the patches change, relative to the LVGL root, in first-seen order."""
    rels = {}
    for p in patches():
        for line in p.read_text().splitlines():
            if line.startswith("+++ b/"):
                rels[line[6:].split("\t")[0]] = None
    return list(rels)


def apply(lvgl):
    """(the directory holding the patched copies, their paths relative to it)."""
    lvgl, rels = Path(lvgl), touched()
    missing = [r for r in rels if not (lvgl / r).is_file()]
    if missing:
        raise PatchError(f"{lvgl} has no {', '.join(missing)} for the patches to apply to")
    h = hashlib.sha256()
    for f in patches() + [lvgl / r for r in rels]:
        h.update(f.read_bytes())

    def fill(tmp):
        for r in rels:
            (tmp / r).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(lvgl / r, tmp / r)
        # The ceiling stops git apply resolving paths against an enclosing repository.
        env = {**os.environ, "GIT_CEILING_DIRECTORIES": str(tmp.parent)}
        for p in patches():
            r = subprocess.run(["git", "apply", str(p)], cwd=tmp, env=env,
                               capture_output=True, text=True)
            if r.returncode:
                raise PatchError(f"{p.name} does not apply to {lvgl}:\n{r.stderr.strip()}")

    return fetchdep.cached(f"lvgl-patched-{h.hexdigest()[:12]}", fill), rels


def units(lvgl):
    """(source, object tag, extra flags) for every .c under src/, the set the
    ESP-IDF component compiles, with each patched file's copy in its place."""
    lvgl = Path(lvgl)
    out, rels = apply(lvgl)
    res, cut = [], len(lvgl.parts)
    for s in sorted(lvgl.glob("src/**/*.c")):
        rel = "/".join(s.parts[cut:])   # not relative_to(): that was half of a warm render's start-up
        tag = rel[4:].replace("/", "__")[:-2]
        if rel in rels:
            # A tag of its own and of this patch set: a cached copy keeps its first mtime,
            # so an object built from another set's copy would otherwise look current.
            res.append((out / rel, f"{tag}.patched-{out.name[-12:]}", [f"-iquote{s.parent}"]))
        else:
            res.append((s, tag, []))
    return res


if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] in ("-h", "--help"):
        sys.exit(__doc__)
    try:
        out, rels = apply(sys.argv[1])
    except (PatchError, OSError) as e:
        print(f"lvglpatch: {e}", file=sys.stderr)
        sys.exit(2)
    print("\n".join([str(out)] + rels))
