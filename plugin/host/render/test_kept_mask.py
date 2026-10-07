"""@req UI-94 - a scaled A8 picture drawn outside a cached surface keeps its transformed mask, and draws the same pixels.

    python3 plugin/host/render/test_kept_mask.py

room_glass's lamp throws its light as a 64x64 A8 glow scaled to its box (#1703): every repaint of it was a transform.
patches/lvgl/0005 lets LumiLang keep the mask once made (lumilang_cache.inc kept_mask()). Switching the lamp off and on
again must leave nothing stale and equal a fresh build (patch_step()), with the masks held in the cache's PSRAM
beside the wall's own copy (307,256 B at 480x320).
"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, patch_step, step_verdict, verdicts  # noqa: E402

sys.path.insert(0, str(ROOT / "lumilang"))
import libdoc  # noqa: E402

WALL = 307256   # the cached wall's copy alone
EX = ROOT / "lumilang" / "examples" / "room_glass"


def main():
    exe = clock_faces_render_binary(ROOT, "480x320")
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        doc = libdoc.resolved_path(EX / "room_glass.lumi.json", Path(tmp))
        state = json.loads((EX / "room_glass.state.json").read_text())
        for n, on in enumerate((0, 1)):
            ph, area, same = patch_step(exe, doc, 480, 320, dict(state, **{"lamp.on": 1 - on}),
                                        dict(state, **{"lamp.on": on}), tmp, n)
            kept = ph.get("cache_bytes", 0) - WALL
            fails += step_verdict(f"lamp {1 - on} -> {on}, {kept} B of masks kept", ph, area, same, kept > 0)
    return verdicts(2, fails)


if __name__ == "__main__":
    sys.exit(main())
