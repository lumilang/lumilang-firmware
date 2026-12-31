#!/usr/bin/env python3
"""A release without its licences is not laid out (tools/release_parts.py), and this tree holds them, each linked library's
among them (tools/thirdparty_notices.py). @req CI-60 @req LIC-3"""
import json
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
    release_parts.lay_out(artifacts, out)
    sums = (out / "SHA256SUMS").read_text()
    for name in ("LICENSE", "NOTICE", "LICENSES/GPL-3.0.txt", "lumilang-engine/NOTICE"):
        assert f"  {name}\n" in sums, f"SHA256SUMS lacks {name}"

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

# from-list: another product's file, in a form findings() reads; an item that names no copyright is refused.
with tempfile.TemporaryDirectory() as temporary:
    folder = Path(temporary)
    (folder / "b.txt").write_text("Copyright (c) 2001 Someone\n")
    listed = {"intro": ["What the page holds."], "items": [{"name": name, "version": "1.2", "licence": "MIT", "source": "https://example.com", "texts": ["b.txt"]} for name in ("b", "a")]}
    (folder / "list.json").write_text(json.dumps(listed))
    assert thirdparty_notices.main(["from-list", str(folder / "list.json"), str(folder / "out.txt")]) == 0
    out = (folder / "out.txt").read_text()
    assert out.startswith("What the page holds.\n") and thirdparty_notices.HEADING.findall(out) == [("a", "1.2"), ("b", "1.2")], out
    (folder / "b.txt").write_text("MIT\n")
    (folder / "out.txt").unlink()
    assert thirdparty_notices.main(["from-list", str(folder / "list.json"), str(folder / "out.txt")]) == 1 and not (folder / "out.txt").exists()
print("release notices: ok")
