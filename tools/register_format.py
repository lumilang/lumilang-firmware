#!/usr/bin/env python3
"""Runs lumilang-interfaces' tools/register_format.py: the register tools every LumiLang repository shares, pinned as a submodule."""
import sys
from pathlib import Path

_SHARED = Path(__file__).resolve().parent.parent / "lumilang-interfaces" / "tools" / "register_format.py"
if not _SHARED.is_file():
    sys.exit(f"{_SHARED} is missing: git submodule update --init lumilang-interfaces")
sys.path.insert(1, str(_SHARED.parent))
__file__ = str(_SHARED)
exec(compile(_SHARED.read_text(), __file__, "exec"))
