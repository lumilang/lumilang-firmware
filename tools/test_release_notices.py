#!/usr/bin/env python3
"""A release without its licences is not laid out (tools/release_parts.py), and this tree holds them. @req CI-60"""
import shutil
import tempfile
from pathlib import Path

import firstflash
import release_parts


def refused(root, out):
    try:
        release_parts.copy_notices(root, out)
    except firstflash.Refused:
        return True
    return False


with tempfile.TemporaryDirectory() as temporary:
    folder = Path(temporary)
    artifacts, out = folder / "artifacts", folder / "out"
    (artifacts / "probe-esp32s3").mkdir(parents=True)
    (artifacts / "probe-esp32s3" / "probe-esp32s3.bin").write_bytes(b"probe")
    for dev in ("panel-esp32s3/panel-ota-esp32s3-dev.bin", "panel-esp32s3/flash-parts/panel-esp32s3-dev/panel.bin"):
        (artifacts / dev).parent.mkdir(parents=True, exist_ok=True)
        (artifacts / dev).write_bytes(b"dev")
    (artifacts / "panel-esp32s3" / "panel-ota-esp32s3.bin").write_bytes(b"panel")
    release_parts.lay_out(artifacts, out)
    sums = (out / "SHA256SUMS").read_text()
    for name in ("LICENSE", "NOTICE", "LICENSES/GPL-3.0.txt", "lumilang-engine/NOTICE"):
        assert f"  {name}\n" in sums, f"SHA256SUMS lacks {name}"

    assert "  panel-esp32s3/panel-ota-esp32s3.bin\n" in sums and "-dev" not in sums, "the release carries a dev channel's image"

    tree = folder / "tree"
    release_parts.copy_notices(release_parts.ROOT, tree)
    assert not refused(tree, folder / "whole")
    for count, missing in enumerate((*release_parts.NOTICES, "LICENSES/Apache-2.0.txt")):
        broken = folder / f"broken{count}"
        shutil.copytree(tree, broken)
        target = broken / missing
        shutil.rmtree(target) if target.is_dir() else target.unlink()
        assert refused(broken, folder / f"out{count}"), f"a release without {missing} was laid out"
print("release notices: ok")
