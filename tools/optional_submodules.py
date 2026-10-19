#!/usr/bin/env python3
"""optional_submodules.py - the submodules `.gitmodules` marks `update = none`: fetched on request, never by default. @req PLAB-40

    python3 tools/optional_submodules.py [ROOT]     print "<path> <url>" for each

A default `git submodule update --init [--recursive]` skips them; this is how the tools that walk `.gitmodules`
(post-checkout, pre-push, pinstale, localgate, subpin, labctl) know to skip them too.
"""
import subprocess
import sys
from pathlib import Path


def optional_modules(root="."):
    """{path: url} of each submodule with `update = none`."""
    listing = subprocess.run(["git", "config", "-f", ".gitmodules", "--get-regexp", r"^submodule\..*\.(path|url|update)$"],
                             cwd=root, capture_output=True, text=True)
    if listing.returncode not in (0, 1):  # 1 is "no match"; anything else is a .gitmodules git could not read
        raise RuntimeError(f"cannot read .gitmodules in {root}: {listing.stderr.strip()}")
    fields = {}
    for line in listing.stdout.splitlines():
        key, _, value = line.partition(" ")
        name, _, field = key[len("submodule."):].rpartition(".")
        fields.setdefault(name, {})[field] = value
    return {each["path"]: each.get("url", "") for each in fields.values() if each.get("update") == "none" and "path" in each}


if __name__ == "__main__":
    for path, url in optional_modules(sys.argv[1] if sys.argv[1:] else Path.cwd()).items():
        print(path, url)
