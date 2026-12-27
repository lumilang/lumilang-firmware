#!/usr/bin/env python3
"""release_parts - lay out a release: every file a published install or update writes, made here once, with SHA256SUMS.

    python3 tools/release_parts.py ARTIFACTS OUT

ARTIFACTS holds this run's downloaded panel-* and probe-* artifacts. OUT gets them as built, plus the parts the first
flash makes from them (tools/firstflash.py: the per-flash-size bootloader and otadata; the probe's app cut from its merged
image), so whatever signs and publishes a release only re-signs: it never makes an image byte. SHA256SUMS lists every
file of OUT. Exit 0 done, 1 refused, 2 usage.

@req CI-60 @req WEB-39
"""
import hashlib
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import firstflash  # noqa: E402


def lay_out(artifacts, out):
    for path in sorted(p for p in artifacts.rglob("*") if p.is_file()):
        target = out / path.relative_to(artifacts)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
    made = 0
    for arguments in sorted(out.rglob("flasher_args.json")):
        panel = arguments.parent
        target = panel.name[len("panel-"):] if panel.name.startswith("panel-") else None
        probes = [p for p in out.rglob("probe-*.bin") if target and p.stem in (f"probe-{target}", f"probe-{target.split('-')[0]}")]
        if not probes or not firstflash.sizes(panel):
            continue
        probe = sorted(probes, key=lambda p: len(p.stem), reverse=True)[0].read_bytes()
        for size in firstflash.sizes(panel):
            for _offset, name, data, is_made in firstflash.compose(panel, probe, size):
                if is_made:
                    destination = out / f"first-{target}" / name
                    destination.parent.mkdir(parents=True, exist_ok=True)
                    if destination.exists() and destination.read_bytes() != data:
                        raise SystemExit(f"release_parts: first-{target}/{name} differs between flash sizes")
                    destination.write_bytes(data)
                    made += 1
    files = sorted(p for p in out.rglob("*") if p.is_file() and p.name != "SHA256SUMS")
    (out / "SHA256SUMS").write_text("".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(out).as_posix()}\n" for p in files))
    return len(files), made


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    artifacts, out = Path(sys.argv[1]), Path(sys.argv[2])
    if not artifacts.is_dir() or not any(artifacts.iterdir()):
        print(f"release_parts: {artifacts} holds nothing", file=sys.stderr)
        return 1
    out.mkdir(parents=True, exist_ok=True)
    try:
        count, made = lay_out(artifacts, out)
    except firstflash.Refused as reason:
        print(f"release_parts: {reason}", file=sys.stderr)
        return 1
    print(f"release_parts: {count} files in {out}, {made} first-flash parts made; SHA256SUMS lists them")
    return 0


if __name__ == "__main__":
    sys.exit(main())
