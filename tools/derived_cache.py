#!/usr/bin/env python3
# @req CI-42
"""A derived value kept between processes of one checkout, so the tools that generate it on demand (CI-42) do not each parse the same sources again.

    derived_cache.cached(name, paths, make)   the value `make()` returns, reused while every file under `paths` keeps its size and time
    derived_cache.shared(name, make)          under TREE_SHARE, the value `make()` returned to the first process of one harness run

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


def kept(target, make):
    if target.exists():
        return pickle.loads(target.read_bytes())
    value = make()
    scratch = target.with_name(f"{target.name}.{os.getpid()}")
    scratch.write_bytes(pickle.dumps(value))
    scratch.replace(target)
    return value


def share():
    """TREE_SHARE: a directory a test harness makes for one run over a tree it does not change and removes after, else None."""
    return Path(os.environ["TREE_SHARE"]) if os.environ.get("TREE_SHARE") else None


def shared(name, make):
    """`make()`, kept in TREE_SHARE for the harness run's later processes; without one, made every time. No input stamp: the harness's tree does not change."""
    return kept(share() / f"{name}.pickle", make) if share() else make()


def cached(name, paths, make):
    target = directory() / f"{name}-{stamp(paths)}.pickle"
    value = kept(target, make)
    for old in target.parent.glob(f"{name}-*.pickle"):
        if old != target:
            old.unlink(missing_ok=True)
    return value
