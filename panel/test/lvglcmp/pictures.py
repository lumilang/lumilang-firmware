#!/usr/bin/env python3
"""pictures.py - one PNG per widget scenario: the lumilang arm, the stock arm and where they differ, side by side.

    python3 panel/test/lvglcmp/pictures.py <build_directory> <output_directory> [scenario ...]

For each scenario in scenarios.json that carries `pixels`, runs both arms to the end of the scenario (after the gesture, for a
touch one) and writes <output_directory>/<id>.png: lumilang | stock | the pixels that differ in red over a dimmed copy of the stock arm.
The differing pixel count is suite.py's `diff_px`; this is the same two frame buffers, to look at. Host tier, no valgrind.
"""
import struct
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import suite  # noqa: E402

WIDTH, HEIGHT, GUTTER = 480, 320, 8


def png(path, width, height, rgb):
    """Write RGB bytes (three a pixel, top row first) as a PNG."""
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))
    rows = b"".join(b"\0" + rgb[row * width * 3:(row + 1) * width * 3] for row in range(height))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b""))


def side_by_side(lumilang, stock):
    """Three panels a row: lumilang, stock, and the stock arm dimmed with the pixels that differ in red."""
    different = bytearray()
    for at in range(0, len(stock), 3):
        different += b"\xff\x20\x20" if lumilang[at:at + 3] != stock[at:at + 3] else bytes(value // 3 for value in stock[at:at + 3])
    gutter = b"\x40\x40\x40" * GUTTER
    panels = (lumilang, bytes(stock), bytes(different))
    row_bytes = WIDTH * 3
    return b"".join(gutter.join(panel[row * row_bytes:(row + 1) * row_bytes] for panel in panels) for row in range(HEIGHT))


def main():
    if len(sys.argv) < 3 or sys.argv[1] in ("-h", "--help"):
        sys.exit(__doc__)
    build_directory, output_directory, only = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:]
    output_directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="lvglcmp-pictures.") as scratch:
        for scenario in suite.json.loads(suite.SCENARIOS.read_text())["scenarios"]:
            if not scenario.get("pixels") or (only and scenario["id"] not in only):
                continue
            frames = {}
            for arm in ("lumilang", "stock"):
                frame = f"{scratch}/{scenario['id']}.{arm}.fb"
                _, error, status = suite.sh(suite.argv_for(scenario, build_directory / f"cmp.{arm}.os", scratch, frame))
                if status:
                    sys.exit(f"{scenario['id']} {arm}: {error.strip()[-300:] or status}")
                frames[arm] = Path(frame).read_bytes()
            png(output_directory / f"{scenario['id']}.png", 3 * WIDTH + 2 * GUTTER, HEIGHT, side_by_side(frames["lumilang"], frames["stock"]))
            print(output_directory / f"{scenario['id']}.png")


if __name__ == "__main__":
    main()
