#!/usr/bin/env python3
"""firmware_headers — write the firmware's derived headers in place, each only when its bytes change (CI-42).

    python3 tools/firmware_headers.py write [panel] [probe] [--list]   write those groups' headers (default: both);
                                                                       --list prints their absolute paths instead

None is committed (.gitignore): the panel's and the probe's image builds (tools/firmware_headers.cmake), the host
harness and CI's logic job run `write` before they compile. Both groups need the lumilang-tools submodule
(setup_fields.json), panel PyYAML too. An unchanged file keeps its mtime, so nothing recompiles. The probe's
i2c_ranked.h is tools/i2c_priors.py header's, the same way.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))


def panel_headers() -> dict[Path, str]:
    import boardgen
    import setupfields
    return {**boardgen.outputs(), **setupfields.outputs()}


def probe_headers() -> dict[Path, str]:
    import setupfields
    return {setupfields.SLOTS_OUT: setupfields.outputs()[setupfields.SLOTS_OUT]}


GROUPS = {"panel": panel_headers, "probe": probe_headers}


def headers(groups: list[str]) -> dict[Path, str]:
    """Every header of the named groups and its text, in memory."""
    out: dict[Path, str] = {}
    for group in groups:
        out.update(GROUPS[group]())
    return out


def write_changed(path: Path, text: str) -> bool:
    """Replace path atomically when its bytes differ; two builds writing at once both leave whole files."""
    data = text.encode()
    if path.exists() and path.read_bytes() == data:
        return False
    descriptor, temporary = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    with os.fdopen(descriptor, "wb") as stream:
        stream.write(data)
    os.chmod(temporary, 0o644)
    os.replace(temporary, path)
    return True


def write(groups: list[str]) -> list[Path]:
    """Write every header of the named groups; the paths that changed."""
    return [path for path, text in headers(groups).items() if write_changed(path, text)]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("write",))
    parser.add_argument("groups", nargs="*", help=f"any of {', '.join(GROUPS)} (default: all)")
    parser.add_argument("--list", action="store_true", help="print the absolute paths, write nothing (CMake's BYPRODUCTS)")
    arguments = parser.parse_intermixed_args(argv)
    groups = arguments.groups or list(GROUPS)
    unknown = [group for group in groups if group not in GROUPS]
    if unknown:
        parser.error(f"no group {', '.join(unknown)}; the groups are {', '.join(GROUPS)}")
    if arguments.list:
        print("\n".join(sorted(str(path) for path in headers(groups))))
        return 0
    changed = write(groups)
    print(f"firmware_headers: {len(changed)} written, the rest unchanged" + "".join(f"\n  {path.relative_to(ROOT)}" for path in changed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
