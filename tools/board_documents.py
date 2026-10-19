#!/usr/bin/env python3
"""
board_documents — the `documents:` links of every board, checked offline.

@req HW-114 @req HW-156

    python3 tools/board_documents.py check     # exit 1 on a malformed link, an unknown board or an unpinned GitHub URL

Every board's links are in boards/documents.yaml under `boards: {<id>: [...]}`, which no generator writes, so a harvest
never touches a curated link (the .yaml suffix keeps it out of every boards/*.yml glob).

Links only: no document is copied into the repository. A file that is kept lives in the private specs repository
(submodule `specs/`, PLAB-40) and is listed under the top-level `specs: {<id>: [{path, kind, sha256, source_url,
retrieved}]}`; `tools/stored_documents_check.py --specs <checkout>` holds that list against the files. Whether a link still answers is a network question this check
does not ask; `verified` and `retrieved` record the last time somebody did.
"""
import argparse
import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
KINDS = ("schematic", "datasheet", "pinout", "wiki", "example")
PARTS = ("board", "panel", "controller", "touch", "module", "other")
MATCHES = ("exact", "family", "likely", "nearest_revision", "other_revision", "revision_mismatch", "variant_unclear",
           "revision_unclear")
SOURCE_CLASSES = ("vendor", "vendor_repo", "community_mirror", "reseller")
LICENCE = "link only"
REQUIRED = ("kind", "url", "retrieved", "verified", "licence", "source_class", "match")
OPTIONAL = ("title", "revision", "applies_to", "part", "lang", "archive_url", "note")
DATE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
STORED_KINDS = ("schematic", "layout", "3d", "datasheet", "image", "doc")
STORED_KEYS = ("path", "kind", "sha256", "source_url", "retrieved")
STORED_PATH = re.compile(r"^(?:boards/[a-z0-9][a-z0-9_.-]*/[a-z0-9][a-z0-9_.-]*/(?:schematics|layout|3d|datasheets|images|docs)/\S+"
                       r"|parts/[a-z0-9][a-z0-9_.-]*/[^/\s]+)$")
SHA256 = re.compile(r"^[0-9a-f]{64}$")
COMMIT_PINNED = re.compile(r"^https://(?:github\.com/[^/]+/[^/]+/(?:blob|tree|raw)/[0-9a-f]{40}(?:/|$)"
                           r"|raw\.githubusercontent\.com/[^/]+/[^/]+/[0-9a-f]{40}/)")


def one_of(allowed):
    return lambda value: value in allowed


# key -> (valid, message); a key an item lacks is not judged here (REQUIRED says so)
VALUE_CHECKS = {
    "kind": (one_of(KINDS), f"is not one of {', '.join(KINDS)}"),
    "part": (one_of(PARTS), f"is not one of {', '.join(PARTS)}"),
    "match": (one_of(MATCHES), f"is not one of {', '.join(MATCHES)}"),
    "source_class": (one_of(SOURCE_CLASSES), f"is not one of {', '.join(SOURCE_CLASSES)}"),
    "retrieved": (lambda value: bool(DATE.match(str(value))), "is not YYYY-MM-DD"),
    "verified": (lambda value: isinstance(value, bool), "is not true or false"),
    "licence": (lambda value: value == LICENCE, f"is not {LICENCE!r}"),
}


def url_problems(who, url):
    if not url.startswith("https://"):
        return [f"{who}: url {url!r} is not https"]
    if ("github.com/" in url or "githubusercontent.com/" in url) and not COMMIT_PINNED.match(url):
        return [f"{who}: GitHub url {url} is not pinned to a commit"]
    return []


def item_problems(who, item):
    """What is wrong with one link."""
    if not isinstance(item, dict):
        return [f"{who}: {item!r} is not a mapping"]
    out = [f"{who}: no `{key}`" for key in REQUIRED if key not in item]
    out += [f"{who}: unknown key `{key}`" for key in item if key not in REQUIRED + OPTIONAL]
    out += url_problems(who, str(item.get("url", "")))
    out += [f"{who}: {key} {item[key]!r} {message}" for key, (valid, message) in VALUE_CHECKS.items()
            if key in item and not valid(item[key])]
    if item.get("verified") is False and not item.get("note"):
        out.append(f"{who}: an unverified link says why in `note`")
    revisions = item.get("applies_to", [])
    if not (isinstance(revisions, list) and all(isinstance(value, str) for value in revisions)):
        out.append(f"{who}: applies_to is a list of board revisions")
    return out


def stored_problems(who, item):
    """What is wrong with one link to a file in the specs repository."""
    if not isinstance(item, dict):
        return [f"{who}: {item!r} is not a mapping"]
    out = [f"{who}: no `{key}`" for key in STORED_KEYS if key not in item]
    out += [f"{who}: unknown key `{key}`" for key in item if key not in STORED_KEYS]
    path = str(item.get("path", ""))
    if "path" in item and (not STORED_PATH.match(path) or ".." in path.split("/")):
        out.append(f"{who}: path {path!r} is not boards/<vendor>/<board_id>/<schematics|layout|3d|datasheets|images|docs>/<file> or parts/<part>/<file>")
    checks = (("kind", lambda value: value in STORED_KINDS, f"is not one of {', '.join(STORED_KINDS)}"),
              ("sha256", lambda value: bool(SHA256.match(str(value))), "is not 64 lowercase hex digits"),
              ("retrieved", lambda value: bool(DATE.match(str(value))), "is not YYYY-MM-DD"))
    out += [f"{who}: {key} {item[key]!r} {message}" for key, valid, message in checks if key in item and not valid(item[key])]
    return out + (url_problems(who, str(item["source_url"])) if "source_url" in item else [])


def stored_list_problems(board, items):
    """A board's links to stored files, each well formed and none listed twice."""
    if not isinstance(items, list):
        return [f"{board}: specs is not a list"]
    out = [problem for index, item in enumerate(items) for problem in stored_problems(f"{board}.specs[{index}]", item)]
    paths = [item["path"] for item in items if isinstance(item, dict) and "path" in item]
    return out + [f"{board}.specs: {path} is listed twice" for path in sorted({each for each in paths if paths.count(each) > 1})]


def stored_links(root=ROOT):
    """{board id: [link, ...]} of the stored files boards/documents.yaml names."""
    return (yaml.safe_load((root / "boards" / "documents.yaml").read_text()) or {}).get("specs") or {}


def list_problems(board, items):
    """A board's links, each well formed."""
    if not isinstance(items, list):
        return [f"{board}: documents is not a list"]
    return [problem for index, item in enumerate(items) for problem in item_problems(f"{board}.documents[{index}]", item)]


def board_ids(root):
    """Ids of boards/*.yml, which carry no `documents:` of their own."""
    out = {}
    for path in sorted((root / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        out[board.get("id") or path.stem] = board
    return out


def problems(root=ROOT):
    """Every problem with the links of boards/documents.yaml and the stray `documents:` of a board file."""
    hand = board_ids(root)
    out = [f"boards/{ident}.yml: documents belong in boards/documents.yaml" for ident, board in hand.items()
           if "documents" in board]
    sidecar = yaml.safe_load((root / "boards" / "documents.yaml").read_text()) or {}
    out += [f"documents.yaml: unknown top-level key `{key}`" for key in sidecar if key not in ("boards", "specs")]
    sys.path.insert(0, str(Path(__file__).resolve().parent / "harvest_boards"))
    import store
    corpus = store.load_corpus(root / "boards" / "reference")["boards"]
    known = {entry["id"] for entry in corpus} | set(hand)
    for ident, items in (sidecar.get("boards") or {}).items():
        if ident not in known:
            out.append(f"documents.yaml: {ident} is no board of the corpus or of boards/")
        out += list_problems(ident, items)
    for ident, items in (sidecar.get("specs") or {}).items():
        if ident not in known:
            out.append(f"documents.yaml: specs of {ident}, which is no board of the corpus or of boards/")
        out += stored_list_problems(ident, items)
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.strip().split("\n\n")[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    parser.add_argument("command", choices=("check",))
    parser.parse_args(argv)
    found = problems()
    for problem in found:
        print(problem)
    print(f"{len(found)} problem(s) in board documents")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
