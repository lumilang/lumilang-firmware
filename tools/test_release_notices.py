#!/usr/bin/env python3
"""A release without its licences is not laid out (tools/release_parts.py), and this tree holds them, each linked library's
among them (tools/thirdparty_notices.py). @req CI-60 @req LIC-3"""
import shutil
import tempfile
from pathlib import Path

import firstflash
import release_parts
import thirdparty_notices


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
assert thirdparty_notices.main(["check"]) == 0, "LICENSES/third-party.txt is not this tree's"
held = f"{thirdparty_notices.RULE}\nlwip\nversion: v1\nlicence: BSD-3-Clause\n\nCopyright (c) 2001 Someone\n"
for wanted, said in (({"lwip": ("part", {}, "v1")}, []), ({"lwip": ("part", {}, "v2")}, ["lwip at v1"]), ({}, ["no image holds"]),
                     ({"lwip": ("part", {}, "v1"), "acme": ("component", {}, None)}, ["no section for acme"])):
    found = thirdparty_notices.findings(held, wanted)
    assert len(found) == len(said) and all(text in line for text, line in zip(said, found)), (said, found)
bare = thirdparty_notices.findings(held.replace("Copyright", ""), {"lwip": ("part", {}, "v1")})
assert len(bare) == 1 and "neither a copyright line for lwip" in bare[0], bare
print("release notices: ok")
