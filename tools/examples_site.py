#!/usr/bin/env python3
"""Publish lumilang/examples as files a panel's Examples app lists and runs (WEB-95, PLG-115).

@req WEB-95

  examples_site.py build OUT [--examples DIR] [--commit SHA]   documents as a panel gets them, one class file per glass
  examples_site.py publish OUT ROOT                            into <published tree>/<store>/examples, in place
  examples_site.py readback [URL_ROOT [COMMIT]]                from outside, with no token; default: the store's origin

Layout, version 1, under the store origin (the panel reads nothing else):
  examples/index.json          {"v":1,"commit":SHA,"classes":{"320x240-colour":{"file":NAME,"bytes":N,"count":N}}}
  examples/<NAME>.json         a class file {"class":KEY,"items":[{"id","title","doc","bytes","state","state_bytes"}]}
                               or a document or state, named by the first 16 hex digits of its sha256 (immutable)
  examples/skipped.json        every document left out, with the reason
Additions older panels never read (the index keeps "v":1): the index also names "topics":{"file","bytes","count"} and
gives each class a "bit". The topics file is {"topics":[{"title","file","bytes","count"}]} in the order of the website's
examples pages (docs/src/groups.js); a topic file is {"topic":TITLE,"items":[{"id","title","doc","bytes","state",
"state_bytes","c"[,"no"]}]} of every example in the topic: "c" is the hex mask of the classes (their bits) it is checked
for, "no" a code (1 over the file limit, 2 links a picture over http, 3 not resolvable) for a document left out, whose
"doc" is empty. A glass with no class entry has no bit: every example is unchecked for it.
A class is "<w>x<h>[r]-<colour|grey|mono>", read from renders.conf (r: round). index.json is written last, so a
reader never meets a name that is not there; the files of the previous index stay one publish longer.
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from mklib import fetch  # noqa: E402
NAME_DIGITS = 16
DOCUMENT_LIMIT = 256 * 1024    # SEC-21's file limit
CLASS_FILE_LIMIT = 16 * 1024   # the panel reads a class file whole into its table
CLASS_ITEMS_LIMIT = 96
CLASS_BITS_LIMIT = 32          # a panel reads an example's mask as 32 bits
TOPICS_LIMIT = 64              # a panel holds the topics
TOPIC_ITEMS_LIMIT = 64         # LumiLang's most rows an `each` holds, and what a panel holds of one topic
TITLE_LIMIT = 35
GROUPS_JS = ROOT / "docs" / "src" / "groups.js"
PAGES = (("GROUPS", ""), ("HA_GROUPS", "HA: "), ("ART_GROUPS", "Art: "))   # the site's pages, and what names a topic of each
UNGROUPED_PER_TOPIC = 40       # examples a topic takes when there are no website topics: under both topic limits
OTHER_TOPIC = "More examples"   # a directory the site's groups do not name
NO_FILE, NO_HTTP, NO_OTHER = 1, 2, 3
CLASS_PATTERN = re.compile(r"^\d+x\d+r?$")
DISPLAYS = ("colour", "grey", "mono")


class Refused(Exception):
    pass


def name_of(blob):
    return hashlib.sha256(blob).hexdigest()[:NAME_DIGITS]


def compact(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False).encode()


def render_lines(directory):
    """(class key, document suffix, state case) per drawing line of a directory's renders.conf."""
    found = []
    for line in (directory / "renders.conf").read_text().splitlines():
        fields = line.split()
        if len(fields) < 2 or fields[0].startswith("#") or not CLASS_PATTERN.match(fields[0]):
            continue
        if fields[1] not in DISPLAYS:
            raise Refused(f"refused: {directory.name}/renders.conf names the display {fields[1]!r}: one of {DISPLAYS}")
        padded = fields + ["-"] * (7 - len(fields))
        found.append((f"{fields[0]}-{fields[1]}", None if padded[5] == "-" else padded[5],
                      None if padded[4] == "-" else padded[4]))
    return found


def heading(directory):
    notes = directory / "NOTES.md"
    first = notes.read_text().splitlines()[0] if notes.is_file() else ""
    return first.lstrip("# ").strip() or directory.name


def inlined(document, scratch, library):
    """The document as a panel is sent it: `use` resolved by lumilanglib (FMT-5)."""
    if '"use"' not in document.read_text():
        return document
    done = subprocess.run(["node", "--no-warnings", str(ROOT / "node_modules" / ".bin" / "lumilanglib"), "resolve",
                           str(document), "--lib", str(library)], capture_output=True, text=True)
    if done.returncode:
        raise Refused(f"unresolved use: {done.stderr.strip().splitlines()[-1] if done.stderr.strip() else 'lumilanglib'}")
    path = scratch / f"{document.parent.name}--{document.name}"
    path.write_text(done.stdout)
    return path


def sent_form(document, scratch, library):
    """The bytes a panel gets for `document`: use inlined, paint moved into `style`, compact."""
    sys.path.insert(0, str(ROOT / "lumilang"))
    import panelformat
    resolved = inlined(document, scratch, library)
    return compact(json.loads(panelformat.emitted(resolved).read_text()))


def left_out(blob):
    """(code, why) a document is not offered on a panel, or None."""
    if len(blob) > DOCUMENT_LIMIT:
        return NO_FILE, f"{len(blob)} B is over the {DOCUMENT_LIMIT} B file limit"
    if re.search(rb'"https?://', blob):
        return NO_HTTP, "it links a picture over http(s)"
    return None


def topics_of(groups):
    """[(title, [directory])] of the website's pages in its order: what docs/src/groups.js says, a topic of the
    Home Assistant page or the art page titled by its page, the text after a colon dropped. The website lives in lumilang-web:
    without its groups.js here every example goes to the one catch-all topic, and the build says so."""
    if not Path(groups).is_file():
        print(f"examples_site: no {groups} (the website is lumilang-web's): the examples are cut into topics by name")
        return []
    done = subprocess.run(["node", "--input-type=module", "-e",
                           "import(process.argv[1]).then(m=>console.log(JSON.stringify(process.argv.slice(2).map(k=>m[k]))))",
                           Path(groups).resolve().as_uri(), *[page for page, _ in PAGES]], capture_output=True, text=True)
    if done.returncode:
        raise Refused(f"refused: {groups} is not readable: {done.stderr.strip().splitlines()[-1] if done.stderr.strip() else 'node'}")
    found = []
    for (_, prefix), groups_of_page in zip(PAGES, json.loads(done.stdout)):
        for group in groups_of_page:
            found.append(((prefix + group["title"].split(":")[0].strip())[:TITLE_LIMIT],
                          [name for entry in group["names"] for name in (entry if isinstance(entry, list) else [entry])]))
    return found


def ungrouped(by_directory):
    """With no website topics: the examples by name, cut into topics a panel can hold, titled by their first letters."""
    cuts = [[]]
    for name in sorted(by_directory):
        if cuts[-1] and sum(len(by_directory[held]) for held in cuts[-1]) + len(by_directory[name]) > UNGROUPED_PER_TOPIC:
            cuts.append([])
        cuts[-1].append(name)
    return [(f"Examples {cut[0][0].upper()}-{cut[-1][0].upper()}", [i for name in cut for i in by_directory[name]]) for cut in cuts]


class Build:
    """One build's files in `out`: the documents and states offered, what was left out, the items per class."""

    def __init__(self, out, library):
        self.every, self.reached = {}, {}   # identity -> (directory name, item, code); identity -> the class keys checked
        self.out, self.library = Path(out), library
        self.out.mkdir(parents=True, exist_ok=True)
        self.scratch = self.out / "scratch"
        self.scratch.mkdir(exist_ok=True)
        self.sent, self.skipped, self.held = {}, [], {}   # document -> (bytes, name) or None; class key -> [item]

    def keep(self, blob):
        name = name_of(blob)
        target = self.out / f"{name}.json"
        if target.exists() and target.read_bytes() != blob:
            raise Refused(f"refused: two different files share the name {name}")
        target.write_bytes(blob)
        return name

    def offer(self, document, identity):
        """(bytes, name, 0) of the document as a panel is sent it, or (0, "", code) when it is left out (and listed)."""
        if document not in self.sent:
            try:
                blob = sent_form(document, self.scratch, self.library)
                refused = left_out(blob)
            except Refused as why:
                blob, refused = None, (NO_OTHER, str(why))
            if refused:
                self.skipped.append({"id": identity, "why": refused[1]})
            self.sent[document] = (0, "", refused[0]) if refused else (len(blob), self.keep(blob), 0)
        return self.sent[document]

    def add(self, directory, title, key, suffix, case):
        stem = f"{directory.name}-{suffix}" if suffix else directory.name
        identity = stem + (f"-{case}" if case else "")
        document = directory / f"{stem}.lumi.json"
        if not document.is_file():
            raise Refused(f"refused: {directory.name}/renders.conf draws {document.name}, which is not there")
        offered = self.offer(document, identity)
        state_path = directory / (f"{directory.name}-{case}.state.json" if case else f"{directory.name}.state.json")
        state = compact(json.loads(state_path.read_text())) if state_path.is_file() and not offered[2] else b""
        label = title if identity == directory.name else f"{title}: {identity[len(directory.name) + 1:]}"
        item = {"id": identity, "title": label[:TITLE_LIMIT], "doc": offered[1], "bytes": offered[0],
                "state": self.keep(state) if state else "", "state_bytes": len(state)}
        self.every.setdefault(identity, (directory.name, item, offered[2]))
        self.reached.setdefault(identity, set())
        if key:
            self.reached[identity].add(key)
        if key and not offered[2]:
            self.held.setdefault(key, []).append(item)

    def classes(self):
        """The class files, one per glass key, and the index entry of each."""
        classes = {}
        for key, items in sorted(self.held.items()):
            unique = list({item["id"]: item for item in items}.values())
            blob = compact({"class": key, "items": unique})
            if len(unique) > CLASS_ITEMS_LIMIT or len(blob) > CLASS_FILE_LIMIT:
                raise Refused(f"refused: class {key} holds {len(unique)} examples in {len(blob)} B, over "
                              f"{CLASS_ITEMS_LIMIT} examples or {CLASS_FILE_LIMIT} B: split it")
            classes[key] = {"file": self.keep(blob), "bytes": len(blob), "count": len(unique)}
        return classes

    def topic_file(self, title, found, bits):
        """The file of one topic's examples, and its entry in the topics file."""
        items = []
        for identity in found:
            _, item, code = self.every[identity]
            items.append({**item, "c": format(sum(1 << bits[key] for key in self.reached[identity]), "x"), **({"no": code} if code else {})})
        blob = compact({"topic": title, "items": items})
        if len(items) > TOPIC_ITEMS_LIMIT or len(blob) > CLASS_FILE_LIMIT:
            raise Refused(f"refused: topic {title} holds {len(items)} examples in {len(blob)} B, over "
                          f"{TOPIC_ITEMS_LIMIT} examples or {CLASS_FILE_LIMIT} B: split it")
        return {"title": title, "file": self.keep(blob), "bytes": len(blob), "count": len(items)}

    def placed(self, topics):
        """[(title, [identity])]: the examples of each topic in the order its names give, then those no topic names."""
        by_directory = {}
        for identity, (name, _, _) in self.every.items():
            by_directory.setdefault(name, []).append(identity)
        named = {name for _, names in topics for name in names}
        rest = [identity for name, found in by_directory.items() if name not in named for identity in found]
        if not topics:
            return ungrouped(by_directory)
        return [(title, [identity for name in names for identity in by_directory.get(name, [])]) for title, names in topics] + [(OTHER_TOPIC, rest)]

    def topics(self, topics):
        """The topics file of the website's topics, a file per topic of every example in it; its index entry and the
        bit of each class, which a topic's items carry as a mask."""
        bits = {key: bit for bit, key in enumerate(sorted({key for keys in self.reached.values() for key in keys}))}
        if len(bits) > CLASS_BITS_LIMIT:
            raise Refused(f"refused: {len(bits)} glass classes, over the {CLASS_BITS_LIMIT} bits of a topic file's mask")
        listed = [self.topic_file(title, found, bits) for title, found in self.placed(topics) if found]
        if len(listed) > TOPICS_LIMIT:
            raise Refused(f"refused: {len(listed)} topics, over {TOPICS_LIMIT}: merge some")
        blob = compact({"topics": listed})
        return {"file": self.keep(blob), "bytes": len(blob), "count": len(listed)}, bits


def build(out, examples, commit, library, groups=GROUPS_JS):
    work = Build(out, library)
    for directory in sorted(path for path in Path(examples).iterdir() if (path / f"{path.name}.lumi.json").is_file()):
        lines = render_lines(directory) if (directory / "renders.conf").is_file() else []
        for key, suffix, case in dict.fromkeys(lines):   # a line differing only in its theme is one example
            work.add(directory, heading(directory), key, suffix, case)
        if (None, None) not in {(suffix, case) for _, suffix, case in lines}:   # drawn at no class: listed, checked for none
            work.add(directory, heading(directory), None, None, None)
    classes = work.classes()
    topics, bits = work.topics(topics_of(groups))
    for key, entry in classes.items():
        entry["bit"] = bits[key]
    for leftover in work.scratch.iterdir():
        leftover.unlink()
    work.scratch.rmdir()
    (work.out / "skipped.json").write_bytes(compact(work.skipped))
    (work.out / "index.json").write_bytes(compact({"v": 1, "commit": commit, "classes": classes, "topics": topics}))
    return f"{len(classes)} classes, {sum(1 for _ in work.out.glob('*.json')) - 2} files, {len(work.skipped)} left out"


def named_by(index_path):
    """Every file name an index.json refers to, class files and what they list; empty when it is absent."""
    if not index_path.is_file():
        return set()
    names = set()
    index = json.loads(index_path.read_text())
    files = [entry["file"] for entry in index["classes"].values()]
    topics = index.get("topics")
    if topics:
        files.append(topics["file"])
        topics_file = index_path.parent / f"{topics['file']}.json"
        if topics_file.is_file():
            files += [entry["file"] for entry in json.loads(topics_file.read_text())["topics"]]
    for name in files:
        names.add(name)
        listing = index_path.parent / f"{name}.json"
        if listing.is_file():
            for item in json.loads(listing.read_text()).get("items", []):
                names |= {item["doc"], item["state"]} - {""}
    return names


def publish(out, root):
    """Copy `out` into `root`; names are immutable, the previous index's files stay, any others go."""
    out, root = Path(out), Path(root)
    root.mkdir(parents=True, exist_ok=True)
    previous = named_by(root / "index.json")
    for source in out.glob("*.json"):
        if source.name == "index.json":
            continue
        target = root / source.name
        if target.exists() and source.name not in ("skipped.json",) and target.read_bytes() != source.read_bytes():
            raise Refused(f"refused: {target.name} is published with other bytes, and a name keeps its bytes")
        target.write_bytes(source.read_bytes())
    keep = named_by(out / "index.json") | previous | {"index", "skipped"}
    for old in root.glob("*.json"):
        if old.stem not in keep:
            old.unlink()
    (root / "index.json").write_bytes((out / "index.json").read_bytes())
    return f"published {sum(1 for _ in root.glob('*.json'))} files, commit {json.loads((root / 'index.json').read_text())['commit']}"


def served_index(base, commit, tries, pause):
    """The index the site serves once it is this commit's (any, when none is named)."""
    for attempt in range(tries):
        try:
            blob = fetch(f"{base}index.json" + (f"?{attempt}" if base.startswith("http") else ""))
            index = json.loads(blob) if blob else None
        except (OSError, ValueError) as why:
            print(f"  attempt {attempt + 1}: {why}")
            index = None
        if index and (not commit or index["commit"] == commit):
            return index
        time.sleep(pause)
    raise Refused(f"refused: {base}index.json does not serve commit {commit} after {tries} tries")


def served_file(base, name, size, what):
    blob = fetch(f"{base}{name}.json")
    if blob is None or len(blob) != size or name_of(blob) != name:
        raise Refused(f"refused: {base}{name}.json is not the file {what} names")
    return blob


def readback(base, commit=None, tries=30, pause=10):
    """Wait for the served index (this commit's, when named), then refuse unless every class file and one
    document and state per class are served with the bytes and name the index and class file give."""
    index = served_index(base, commit, tries, pause)
    checked = 0
    topics = index.get("topics")
    if topics:
        listed = json.loads(served_file(base, topics["file"], topics["bytes"], "index.json names for the topics"))["topics"]
        served_file(base, listed[0]["file"], listed[0]["bytes"], "the topics file names")
        checked += 2
    for key, entry in index["classes"].items():
        first = json.loads(served_file(base, entry["file"], entry["bytes"], f"index.json names for {key}"))["items"][0]
        wanted = [(first["doc"], first["bytes"])] + ([(first["state"], first["state_bytes"])] if first["state"] else [])
        for name, size in wanted:
            served_file(base, name, size, f"the class file names for {key}")
        checked += 1 + len(wanted)
    return f"{base}: commit {index['commit']}, {len(index['classes'])} classes, {checked} files read back"


def default_base():
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from mkstore import ORIGIN
    return f"{ORIGIN}examples/"


def main(arguments):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="verb", required=True)
    built = commands.add_parser("build")
    built.add_argument("out")
    built.add_argument("--examples", default=str(ROOT / "lumilang" / "examples"))
    built.add_argument("--library", default=str(ROOT / "lumilang" / "lib"))
    built.add_argument("--commit", default="unknown")
    built.add_argument("--groups", default=str(GROUPS_JS), help="the website's topics, docs/src/groups.js")
    published = commands.add_parser("publish")
    published.add_argument("out")
    published.add_argument("root")
    read = commands.add_parser("readback")
    read.add_argument("base", nargs="?")
    read.add_argument("commit", nargs="?")
    chosen = parser.parse_args(arguments)
    if chosen.verb == "build":
        return build(chosen.out, chosen.examples, chosen.commit, chosen.library, chosen.groups)
    if chosen.verb == "publish":
        return publish(chosen.out, chosen.root)
    return readback(chosen.base or default_base(), chosen.commit)


if __name__ == "__main__":
    try:
        print(main(sys.argv[1:]))
    except Refused as why:
        raise SystemExit(str(why)) from None
