#!/usr/bin/env python3
"""Runs the pinned engine's tools/lumilanggen.py against this tree, so the tables and their generator never drift apart.

ROOT stays this repository's, where lumilang-tools and the `lumilang` link to the engine live; `--help` lists the commands."""
import sys
from pathlib import Path

_ENGINE = Path(__file__).resolve().parent.parent / "lumilang-engine" / "tools" / "lumilanggen.py"
if not _ENGINE.is_file():
    sys.exit(f"{_ENGINE} is missing: git submodule update --init lumilang-engine")
# The word list and the schema cannot drift apart: one generator, the engine's. @req FMT-4
exec(compile(_ENGINE.read_text(), str(_ENGINE), "exec"))
