#!/usr/bin/env python3
"""labclean - report and remove what a lab regenerates under panel/ (all gitignored, rebuilt by plugc).

    python3 tools/labclean.py report                 sizes, nothing removed
    python3 tools/labclean.py clean [--dry-run] [--keep-sets N] [--managed]
    python3 tools/labclean.py prune-lvgl             only the unread parts of managed lvgl

clean keeps the newest LAB_KEEP_SETS (default 1) builds per target and the one panel/build points at, drops
build.* dirs, dead worktree records and orphaned localgate checkouts, and prunes lvgl; --managed also drops
managed_components (the next build re-resolves it and restores lvgl). It never touches a source file, a set
sdkconfig or its components/. Scratch checkouts go to $LAB_PANEL_TMP, else /workspace/.tmp, else the system temp dir.
"""
import os, shutil, subprocess, sys, tempfile, time  # noqa: E401,I001
from pathlib import Path

PANEL = Path(__file__).parents[1] / "panel"
ROOT = PANEL.parent
LVGL = "managed_components/lvgl__lvgl"
LVGL_PRUNE = ("tests", "docs", "scripts", "zephyr", "sbom", "env_support/cmsis-pack",
              "env_support/debian", "env_support/pikascript", "env_support/qnx",
              "env_support/rt-thread")
LVGL_EMPTY = ("examples", "demos")


def size(p):
    p = Path(p)
    if p.is_symlink() or not p.exists():
        return 0
    if p.is_file():
        return p.stat().st_size
    return sum(f.lstat().st_size for f in p.rglob("*") if f.is_file() and not f.is_symlink())


def rm(p):
    """Delete a tree, return the bytes it held."""
    n = size(p)
    shutil.rmtree(p, ignore_errors=True)
    return n


def mb(n):
    return f"{n / 1e6:.1f} MB"


def examples_off(panel=PANEL):
    """True when panel/sdkconfig.defaults builds neither lvgl examples nor demos."""
    try:
        lines = (Path(panel) / "sdkconfig.defaults").read_text().splitlines()
    except OSError:
        return False
    return all(f"CONFIG_LV_BUILD_{w}=n" in lines for w in ("EXAMPLES", "DEMOS"))


def prune_lvgl(panel=PANEL):
    """Remove what no build reads from managed lvgl; returns bytes freed. CI keeps its cached copy whole."""
    if os.environ.get("CI"):
        return 0
    base = Path(panel) / LVGL
    if not (base / "src").is_dir():
        return 0
    freed = 0
    for rel in LVGL_EMPTY if examples_off(panel) else ():
        d = base / rel
        if d.is_dir() and any(d.iterdir()):
            freed += rm(d)
        d.mkdir(exist_ok=True)
    for rel in LVGL_PRUNE:
        if (base / rel).exists():
            freed += rm(base / rel)
    return freed


def keep_sets_default():
    try:
        return max(0, int(os.environ.get("LAB_KEEP_SETS", "1")))
    except ValueError:
        return 1


def scratch_dir():
    """Where throwaway checkouts go: off the pod overlay when the lab has a volume for it, else None (system temp)."""
    d = os.environ.get("LOCALGATE_TMPDIR") or os.environ.get("LAB_PANEL_TMP") or ("/workspace/.tmp" if os.path.isdir("/workspace") else None)
    if d:
        try:
            os.makedirs(d, exist_ok=True)
        except OSError:
            return None
    return d


def set_builds(sets=None):
    """[(target, set name, build dir, mtime)] for every built set."""
    out = []
    for b in Path(sets or PANEL / "sets").glob("*/*/build"):
        if b.is_dir() and not b.is_symlink():
            log = b / ".ninja_log"
            out.append((b.parent.parent.name, b.parent.name, b, (log if log.exists() else b).stat().st_mtime))
    return out


def active_build(panel=PANEL):
    link = Path(panel) / "build"
    return Path(os.path.realpath(link)) if link.is_symlink() else None


def stale_sets(keep, sets=None, panel=PANEL):
    """Builds beyond the newest `keep` per target, never the one panel/build points at."""
    act = active_build(panel)
    by_target = {}
    for t, _, b, m in set_builds(sets):
        by_target.setdefault(t, []).append((m, b))
    out = []
    for items in by_target.values():
        items.sort(key=lambda x: x[0], reverse=True)
        out += [b for _, b in items[keep:] if Path(os.path.realpath(b)) != act]
    return out


def trim_sets(keep=None, sets=None, panel=PANEL, say=print):
    """Remove older sets build/ trees and say so; returns bytes freed. CI uploads from build/, so it keeps all."""
    keep = keep_sets_default() if keep is None else keep
    old = [] if os.environ.get("CI") else stale_sets(keep, sets, panel)
    freed = sum(size(b) for b in old)
    for b in old:
        shutil.rmtree(b, ignore_errors=True)
    if old:
        say(f"labclean: removed build/ of {len(old)} older set(s), {mb(freed)} (kept {keep} per target, "
            "LAB_KEEP_SETS=N keeps more): " + ", ".join(f"{b.parent.parent.name}/{b.parent.name}" for b in old))
    return freed


def dead_records(repo=ROOT):
    """Worktree records whose checkout directory is gone."""
    out = []
    for d in (Path(repo) / ".git" / "worktrees").glob("*"):
        gd = d / "gitdir"
        if d.is_dir() and not (gd.exists() and Path(gd.read_text().strip()).parent.exists()):
            out.append(d)
    return out


def recorded(tree):
    """True when `tree` is a worktree some repository still records: a kept localgate lane of any clone on this pod."""
    try:
        return Path((Path(tree) / ".git").read_text().split(":", 1)[1].strip()).is_dir()
    except (OSError, IndexError):
        return False


def orphan_trees(repo=ROOT):
    """localgate checkouts older than ten minutes that no live worktree record owns."""
    r = subprocess.run(["git", "-C", str(repo), "worktree", "list", "--porcelain"], capture_output=True, text=True, check=True)
    live = [ln.split(" ", 1)[1] for ln in r.stdout.splitlines() if ln.startswith("worktree ")]
    where = {scratch_dir() or tempfile.gettempdir(), tempfile.gettempdir()}
    return [d for w in where for d in Path(w).glob("localgate-*")
            if d.is_dir() and time.time() - d.stat().st_mtime > 600 and not any(x.startswith(str(d.resolve())) for x in live)
            and not recorded(d)]


def prune_worktrees(repo=ROOT):
    """git worktree prune, then delete orphaned localgate trees; returns bytes freed."""
    freed = sum(size(d) for d in dead_records(repo))
    subprocess.run(["git", "-C", str(repo), "worktree", "prune"], capture_output=True)
    return freed + sum(rm(d) for d in orphan_trees(repo))


def report():
    rows = [("panel/managed_components", size(PANEL / "managed_components")),
            ("  of which lvgl prunable", sum(size(PANEL / LVGL / r) for r in LVGL_PRUNE + (LVGL_EMPTY if examples_off() else ())))]
    rows += [(f"panel/{p.name}", size(p)) for p in sorted(PANEL.glob("build*")) if not p.is_symlink()]
    rows += [(f"panel/sets/{t}/{n}/build", size(b)) for t, n, b, _ in sorted(set_builds())]
    rows.append((f".git/worktrees dead records ({len(dead_records())})", sum(size(d) for d in dead_records())))
    rows.append((f"localgate-* orphans ({len(orphan_trees())})", sum(size(d) for d in orphan_trees())))
    for name, n in rows:
        print(f"{mb(n):>10}  {name}")
    print(f"{mb(sum(n for name, n in rows if not name.startswith( ))):>10}  regenerable in total")


def clean(keep, dry_run, managed):
    if dry_run:
        for b in stale_sets(keep):
            print(f"would remove {mb(size(b))}  {b.relative_to(ROOT)}")
    else:
        trim_sets(keep)
    act = active_build()
    for p in sorted(PANEL.glob("build.*")):
        if p.is_symlink() or (act and Path(os.path.realpath(p)) == act):
            continue
        print(("would remove " if dry_run else "removed ") + f"{mb(size(p))}  panel/{p.name}")
        if not dry_run:
            shutil.rmtree(p, ignore_errors=True)
    if dry_run:
        print(f"would forget {len(dead_records())} dead worktree record(s), {len(orphan_trees())} orphan tree(s)")
        return
    print(f"worktrees: pruned, {mb(prune_worktrees())} freed")
    if managed:
        shutil.rmtree(PANEL / "managed_components", ignore_errors=True)
        print("removed panel/managed_components (the next build re-resolves it)")
    else:
        print(f"lvgl extras pruned: {mb(prune_lvgl())}")


if __name__ == "__main__":
    a = sys.argv[1:]
    if a == ["report"]:
        report()
    elif a == ["prune-lvgl"]:
        print(f"freed {mb(prune_lvgl())}")
    elif a[:1] == ["clean"] and set(a[1:]) <= {"--dry-run", "--managed", "--keep-sets"} | set("0123456789"):
        n = int(a[a.index("--keep-sets") + 1]) if "--keep-sets" in a else keep_sets_default()
        clean(n, "--dry-run" in a, "--managed" in a)
    else:
        sys.exit(__doc__)
