#!/usr/bin/env python3
"""tools/pixelpool.py: every picture is found at its start, a contained or continuing one costs nothing, a bad layout is refused.

@req UI-177
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pixelpool  # noqa: E402


def test_layout_reads_every_picture_back():
    pictures = [bytes(range(1, 6)), bytes(range(3, 5)), bytes(range(5, 9)), b"", bytes(range(1, 6))]
    pool, starts = pixelpool.layout(pictures)
    assert pool == bytes(range(1, 9))
    assert [pool[start:start + len(picture)] for picture, start in zip(pictures, starts)] == pictures


def test_zero_runs_join():
    blank_ends, blank_starts = b"\x07" + bytes(5), bytes(4) + b"\x09"
    pool, _ = pixelpool.layout([blank_ends, blank_starts])
    assert len(pool) == len(blank_ends) + len(blank_starts) - 4


def test_no_picture_and_one_picture_lay_out():
    for thorough in (False, True):
        assert pixelpool.layout([], thorough) == (b"", []) and pixelpool.layout([b""], thorough) == (b"", [0])
        assert pixelpool.layout([b"ab"], thorough) == (b"ab", [0])


def test_the_result_is_the_same_every_run():
    pictures = [bytes((number * 7 + position) % 5 for position in range(12 + number % 4)) for number in range(40)]
    assert pixelpool.superstring(pictures, True) == pixelpool.superstring(list(reversed(pictures)), True)


def test_a_start_that_does_not_hold_is_refused():
    real = pixelpool.superstring
    pixelpool.superstring = lambda pictures, thorough: b"\x00"
    try:
        pixelpool.layout([b"\x01\x02\x03"])
    except ValueError:
        return
    finally:
        pixelpool.superstring = real
    raise AssertionError("a pool that lacks a picture was accepted")


if __name__ == "__main__":
    for name, test in sorted(globals().items()):
        if name.startswith("test_"):
            test()
            print(f"ok {name}")
