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


def patches(also=()):
    """The firmware's patches, and `also`: patches a test tier applies on top that the firmware does not carry."""
    return sorted([*PATCHES.glob("*.patch"), *also], key=lambda path: path.name)


def touched(also=()):
    """Every path the patches change, relative to the LVGL root, in first-seen order."""
    paths = {}
    for patch in patches(also):
        for line in patch.read_text().splitlines():
            if line.startswith("+++ b/"):
                paths[line[6:].split("\t")[0]] = None
    return list(paths)


def apply(lvgl, also=()):
    """(the directory holding the patched copies, their paths relative to it)."""
    lvgl, relative = Path(lvgl), touched(also)
    missing = [path for path in relative if not (lvgl / path).is_file()]
    if missing:
        raise PatchError(f"{lvgl} has no {', '.join(missing)} for the patches to apply to")
    digest = hashlib.sha256()
    for source in patches(also) + [lvgl / path for path in relative]:
        digest.update(source.read_bytes())

    def fill(tmp):
        for path in relative:
            (tmp / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(lvgl / path, tmp / path)
        # The ceiling stops git apply resolving paths against an enclosing repository.
        env = {**os.environ, "GIT_CEILING_DIRECTORIES": str(tmp.parent)}
        for patch in patches(also):
            result = subprocess.run(["git", "apply", str(patch)], cwd=tmp, env=env,
                                    capture_output=True, text=True)
            if result.returncode:
                raise PatchError(f"{patch.name} does not apply to {lvgl}:\n{result.stderr.strip()}")

    return fetchdep.cached(f"lvgl-patched-{digest.hexdigest()[:12]}", fill), relative


def units(lvgl, also=()):
    """(source, object tag, extra flags) for every .c under src/, the set the
    ESP-IDF component compiles, with each patched file's copy in its place."""
    lvgl = Path(lvgl)
    out, relative = apply(lvgl, also)
    found, cut = [], len(lvgl.parts)
    for source in sorted(lvgl.glob("src/**/*.c")):
        path = "/".join(source.parts[cut:])   # not relative_to(): that was half of a warm render's start-up
        tag = path[4:].replace("/", "__")[:-2]
        if path in relative:
            # A tag of its own and of this patch set: a cached copy keeps its first mtime,
            # so an object built from another set's copy would otherwise look current.
            found.append((out / path, f"{tag}.patched-{out.name[-12:]}", [f"-iquote{source.parent}"]))
        else:
            found.append((source, tag, []))
    return found


if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] in ("-h", "--help"):
        sys.exit(__doc__)
    try:
        out, rels = apply(sys.argv[1])
    except (PatchError, OSError) as e:
        print(f"lvglpatch: {e}", file=sys.stderr)
        sys.exit(2)
    print("\n".join([str(out)] + rels))
