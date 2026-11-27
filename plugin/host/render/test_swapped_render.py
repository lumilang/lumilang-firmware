#!/usr/bin/env python3
"""@req HW-193 @req UI-95 - a byte-swapped RGB565 panel shows the picture a plain one shows, in every phase.

    python3 plugin/host/render/test_swapped_render.py

The host renderer draws each document twice, `--color rgb565` and `--color rgb565-swapped` (LVGL's
RGB565_SWAPPED display, flushed back as the panel reads it), and the picture hash over every frame of every phase must match: a swapped
fill, mix, span or copy that rounds or orders one pixel differently fails here. The set (DOCUMENTS) is the pixel set's
blend and 3D documents and translucent fills, spans and layers, with the translucent cover fixtures. Sizes 480x480 and 320x240, `--partial` 51-line bands, as lvbase measures.
"""
import json
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402

SIZES = ("480x480", "320x240")
FORMATS = ("rgb565", "rgb565-swapped")


DOCUMENTS = [   # the pixel set's blend and 3D documents (benchmarks/pixel-set.json) and translucent fills, spans and layers
    "lumilang/examples/parking_tennis/parking_tennis.lumi.json", "lumilang/examples/stone/stone-marble.lumi.json",
    "lumilang/examples/stone/stone.lumi.json", "lumilang/examples/parking_apron/parking_apron.lumi.json",
    "lumilang/examples/composites/composites.lumi.json", "lumilang/examples/parking_chart/parking_chart.lumi.json",
    "lumilang/examples/parking_gauge/parking_gauge.lumi.json", "lumilang/examples/thermostat/thermostat.lumi.json",
    "lumilang/examples/turntable_house_v2/turntable_house_v2.lumi.json", "lumilang/examples/instrument_radar/instrument_radar.lumi.json",
    "lumilang/examples/voxel_house/voxel_house.lumi.json", "lumilang/examples/stone/stone-plaque.lumi.json",
    "lumilang/examples/ha_concepts/ha_concepts-glass-cluster.lumi.json", "lumilang/examples/window-blinds/window-blinds.lumi.json",
    "lumilang/fixtures/kernels/translucent_grain_flat.lumi.json", "lumilang/fixtures/kernels/translucent_rounded_ramp.lumi.json",
    "lumilang/fixtures/occlusion/occlusion_faded.lumi.json", "lumilang/test_template_break/nested_grid.lumi.json",
]


def documents():
    cover = sorted((ROOT / "lumilang" / "fixtures" / "cover").glob("*translucent*.lumi.json"))
    return [ROOT / name for name in DOCUMENTS] + cover


def hashes(renderer, document, size, colour):
    """The render's picture hash (`--phases-hash`: the whole panel folded in after every frame of every phase), or
    the reason there is none."""
    ran = subprocess.run([str(renderer), "--size", size, "--dpi", "150", "--partial", "--band-lines", "51", "--no-tree",
                          "--color", colour, "--doc", str(document), "--phases-hash", "--phases", "1"],
                         capture_output=True, text=True, timeout=600)
    line = next((text for text in (ran.stdout + ran.stderr).splitlines() if text.startswith("@@PHASES ")), None)
    if not line:
        return f"exit {ran.returncode}, no @@PHASES"
    return json.loads(line[len("@@PHASES "):]).get("hash") or "no hash"


def main():
    renderer = clock_faces_render_binary(ROOT, "480x480")
    cases = [(document, size) for document in documents() for size in SIZES]
    with ThreadPoolExecutor(4) as pool:
        found = list(pool.map(lambda case: [hashes(renderer, *case, colour) for colour in FORMATS], cases))
    failures = 0
    for (document, size), (plain, swapped) in zip(cases, found):
        name = document.relative_to(ROOT)
        if plain != swapped or plain in ("no hash",) or plain.startswith("exit"):
            failures += 1
            print(f"FAIL  {name} {size}: plain {plain} swapped {swapped}")
    print(f"{len(cases) - failures} of {len(cases)} document-sizes: the swapped panel shows the plain picture in every phase")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
