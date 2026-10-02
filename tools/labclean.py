#!/usr/bin/env python3
"""labclean - drop the parts of managed lvgl that no build or CI step reads.

    python3 tools/labclean.py

panel/managed_components/lvgl__lvgl is 204 MB, of which tests, docs, scripts and most of
env_support are never compiled. examples/ and demos/ are emptied (the directories stay, esp.cmake
names them as include dirs) once panel/sdkconfig.defaults builds neither. Idempotent; deleting
panel/managed_components makes the next build re-resolve lvgl and restores everything.
"""
import os
import shutil
from pathlib import Path

PANEL = Path(__file__).parents[1] / "panel"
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
            freed += size(d)
            shutil.rmtree(d)
        d.mkdir(exist_ok=True)
    for rel in LVGL_PRUNE:
        if (base / rel).exists():
            freed += size(base / rel)
            shutil.rmtree(base / rel)
    return freed


if __name__ == "__main__":
    print(f"freed {prune_lvgl() / 1e6:.1f} MB")
