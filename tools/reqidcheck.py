#!/usr/bin/env python3
"""Runs lumilang-interfaces' tools/reqidcheck.py: the register tools every LumiLang repository shares, pinned as a submodule."""
import os
import sys
from pathlib import Path

_SHARED = Path(__file__).resolve().parent.parent / "lumilang-interfaces" / "tools" / "reqidcheck.py"
if not _SHARED.is_file():
    sys.exit(f"{_SHARED} is missing: git submodule update --init lumilang-interfaces")
sys.path.insert(1, str(_SHARED.parent))
if os.environ.get("CI_HEAD_REF"):   # a gate's lane is detached: without its branch, its own pull request reads as another's (REG-3)
    os.environ.setdefault("GITHUB_HEAD_REF", os.environ["CI_HEAD_REF"])
__file__ = str(_SHARED)
exec(compile(_SHARED.read_text(), __file__, "exec"))
