#!/usr/bin/env python3
"""Where the WebGL picture of a 3D scene differs from the CPU's: run.py's pictures, per document and frame.

    classify.py OUT [--antialias msaa|aliased]

A differing pixel is on an edge when any of its eight neighbours differs from it in the CPU picture or in the WebGL one;
the others are interior. An interior difference is a pixel the two paths fill differently, not one they antialias differently.
"""
import argparse
import re
from pathlib import Path

import numpy
from PIL import Image


def load(path):
    return numpy.asarray(Image.open(path).convert("RGB")).astype(int)


def edges(picture):
    padded = numpy.pad(picture, ((1, 1), (1, 1), (0, 0)), mode="edge")
    height, width = picture.shape[:2]
    found = numpy.zeros((height, width), bool)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            if dy or dx:
                found |= numpy.any(padded[1 + dy:height + 1 + dy, 1 + dx:width + 1 + dx] != picture, axis=2)
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out", type=Path)
    parser.add_argument("--antialias", default="msaa", choices=["msaa", "aliased"])
    args = parser.parse_args()
    print("document frame | differing | on an edge | interior (of them over 32) | worst edge level | mean edge level")
    for cpu_file in sorted(args.out.glob("*-frame*-cpu.png")):
        name, frame = re.match(r"(.+)-frame(\d+)-cpu\.png", cpu_file.name).groups()
        gpu_file = args.out / f"{name}-{args.antialias}-frame{frame}-webgl.png"
        if not gpu_file.exists():
            continue
        cpu, gpu = load(cpu_file), load(gpu_file)
        difference = numpy.abs(cpu - gpu).max(axis=2)
        differing = difference > 0
        near = edges(cpu) | edges(gpu)
        interior = differing & ~near
        edge_levels = difference[differing & near]
        print(f"{name} {frame:>3} | {differing.sum():6} | {(differing & near).sum():6} | {interior.sum():4} ({(interior & (difference > 32)).sum()}) | "
              f"{edge_levels.max() if edge_levels.size else 0:3} | {edge_levels.mean() if edge_levels.size else 0:5.1f}")


if __name__ == "__main__":
    main()
