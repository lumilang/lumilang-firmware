#!/usr/bin/env python3
# @req CI-42
"""A derived value kept between processes of one checkout, so the tools that generate it on demand (CI-42) do not each parse the same sources again.

    derived_cache.cached(name, paths, make)   the value `make()` returns, reused while every file under `paths` keeps its size and time

The file lives in a private directory of the temp directory, named by a hash of the inputs: a changed source is a new name, never a stale hit.
"""
import hashlib
import os
import pickle
import tempfile
from pathlib import Path


def stamp(paths):
    """A hash of the path, size and modification time of every file under `paths` (files or directories)."""
    digest = hashlib.sha256()
    for root in paths:
        for path in sorted([Path(root)] if Path(root).is_file() else Path(root).rglob("*")):
            if path.is_file():
                info = path.stat()
                digest.update(f"{path}\0{info.st_size}\0{info.st_mtime_ns}\n".encode())
    return digest.hexdigest()[:20]


def directory():
    found = Path(tempfile.gettempdir()) / f"df-derived-{os.getuid()}"
    found.mkdir(mode=0o700, exist_ok=True)
    if found.stat().st_uid != os.getuid():
        raise SystemExit(f"{found} belongs to another user")
    return found


def cached(name, paths, make):
    target = directory() / f"{name}-{stamp(paths)}.pickle"
    if target.exists():
        return pickle.loads(target.read_bytes())
    value = make()
    scratch = target.with_name(f"{target.name}.{os.getpid()}")
    scratch.write_bytes(pickle.dumps(value))
    scratch.replace(target)
    for old in target.parent.glob(f"{name}-*.pickle"):
        if old != target:
            old.unlink(missing_ok=True)
    return value
