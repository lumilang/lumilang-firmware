#!/usr/bin/env python3
"""screenpack - the panel's own screen documents as one FMT-14 bundle, each entry minified and deflated.

    python3 panel/main/screens/screenpack.py <outdir>   write <outdir>/builtin_docs.inc
    python3 panel/main/screens/screenpack.py --cached   print a cached directory holding it, for the host tiers

Every <name>.lumi.json beside this file becomes the entry <name>; builtin_doc.c includes the .inc (the bundle as C
bytes) and inflates one entry at load through the port's ops (the ROM's tinfl on a chip). Exit 0 wrote or printed,
2 could not (a file that is not JSON is named). @req FMT-31
"""
import hashlib
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(ROOT / "tools" / "lumilangpack"), str(ROOT / "tools")]
import fetchdep  # noqa: E402
from lumilangpack import minified  # noqa: E402
from lumibundle import Entry, pack  # noqa: E402

OUT = "builtin_docs.inc"


def documents():
    return sorted(HERE.glob("*.lumi.json"))


def bundle() -> bytes:
    entries = []
    for path in documents():
        try:
            text = minified(json.loads(path.read_text(encoding="utf-8")))
        except ValueError as e:
            raise OSError(f"{path.relative_to(ROOT)} is not JSON: {e}") from None
        entries.append(Entry(path.name.removesuffix(".lumi.json"), "document", text, "deflate"))
    return pack(entries)


def generate(outdir) -> None:
    data = bundle()
    lines = (", ".join(str(b) for b in data[i:i + 24]) for i in range(0, len(data), 24))
    Path(outdir).mkdir(parents=True, exist_ok=True)
    (Path(outdir) / OUT).write_text(",\n".join(lines) + "\n")


def cached():
    h = hashlib.sha256()
    for path in (Path(__file__).resolve(), ROOT / "tools" / "lumilangpack" / "lumibundle.py", *documents()):
        h.update(path.read_bytes())
    return fetchdep.cached(f"screenpack-{h.hexdigest()[:12]}", generate)


def main(argv):
    if argv[:1] in (["-h"], ["--help"]):
        print(__doc__)
        return 0
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        print(cached()) if argv[0] == "--cached" else generate(argv[0])
    except (fetchdep.FetchError, OSError) as e:
        print(f"screenpack: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
