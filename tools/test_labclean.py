#!/usr/bin/env python3
"""tools/labclean.py held to a fixture tree: pruning is idempotent, keeps what a build reads, and does nothing in CI.

`python3 tools/test_labclean.py`

"""
from os import environ, makedirs, utime
from pathlib import Path
import sys, tempfile  # noqa: E401,I001

sys.path.append(str(Path(__file__).parent))
import labclean  # noqa: E402

KEEP = ("src/a.c", "include/lvgl.h", "env_support/cmake/esp.cmake", "env_support/kconfig/Kconfig.build")
DROP = ("env_support/rt-thread/x", "tests/t.c", "docs/d.rst", "scripts/s.py")
EX = ("examples/e.c", "demos/d.c")


def fixture(panel):
    base = panel / labclean.LVGL
    for rel in KEEP + DROP + EX:
        makedirs(base / rel.rsplit("/", 1)[0], exist_ok=True)
        (base / rel).write_text("x")
    return base


if __name__ == "__main__":
    environ.pop("CI", None)
    with tempfile.TemporaryDirectory() as tmp:
        panel = Path(tmp)
        base = fixture(panel)
        labclean.prune_lvgl(panel)
        assert not any((base / r).exists() for r in DROP) and all((base / r).exists() for r in KEEP)
        assert (base / EX[0]).exists(), "examples stay while the sdkconfig still builds them"
        (panel / "sdkconfig.defaults").write_text("CONFIG_LV_BUILD_EXAMPLES=n\nCONFIG_LV_BUILD_DEMOS=n\n")
        assert labclean.prune_lvgl(panel) > 0
        assert (base / "examples").is_dir() and not any((base / "examples").iterdir()), "include dir kept, empty"
        assert labclean.prune_lvgl(panel) == 0, "a second run frees nothing"
        environ["CI"] = "1"
        other = fixture(panel / "ci")
        assert labclean.prune_lvgl(panel / "ci") == 0 and (other / "tests").exists(), "CI prunes nothing"
        sets = panel / "sets"
        for i, (t, n) in enumerate([("s3", "old"), ("s3", "mid"), ("s3", "new"), ("c3", "only")]):
            makedirs(sets / t / n / "build")
            (sets / t / n / "build" / ".ninja_log").write_text("x")
            (sets / t / n / "sdkconfig").write_text("x")
            utime(sets / t / n / "build" / ".ninja_log", (1000 + i, 1000 + i))
        (panel / "build").symlink_to(sets / "s3" / "old" / "build")
        environ.pop("CI")
        left = {b.parent.name for b in labclean.stale_sets(1, sets, panel)}
        assert left == {"mid"}, "the newest and the activated set stay: " + str(left)
        labclean.trim_sets(1, sets, panel, say=lambda m: None)
        assert (sets / "s3" / "mid" / "sdkconfig").exists() and not (sets / "s3" / "mid" / "build").exists()
        assert (sets / "c3" / "only" / "build").exists() and labclean.stale_sets(2, sets, panel) == []
        environ["CI"] = "1"
        assert labclean.trim_sets(0, sets, panel, say=lambda m: None) == 0, "CI keeps every build"
        record, kept, gone = panel / "record", panel / "kept", panel / "gone"
        record.mkdir(), kept.mkdir(), gone.mkdir()
        (kept / ".git").write_text(f"gitdir: {record}\n"), (gone / ".git").write_text(f"gitdir: {panel / 'pruned'}\n")
        assert labclean.recorded(kept) and not labclean.recorded(gone) and not labclean.recorded(panel / "sets"), \
            "a lane some clone still records is kept from the orphan sweep; one without a record is not"
    print("ok  labclean")
