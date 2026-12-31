"""dependency_manifest - what dependencies.yml must say about the tree's references. @req SEC-6

Library of tools/depinventory.py: the manifest's rules, the floating-reference baseline and the check of what
a firmware build really resolved.
"""
import datetime
import fnmatch
import json
import re
from pathlib import Path

import yaml

import dependency_references as scan

MANIFEST = "dependencies.yml"
FLOATING_BASELINE = "tools/dependency-floating-baseline.txt"
# An entry of these kinds is dropped once nothing names it; the others are anchored by `pin`, `files` or ESP-IDF.
NAMED_KINDS = ("idf-component", "pin", "submodule", "npm", "npm-lockfile", "python", "action", "image", "download")
FACT_KINDS = ("idf-part", "toolchain", "asset")
PUBLIC_VERDICTS = ("fixed", "not-reached")   # anything else is an open weakness, which the public tree never holds
# Every key a rule or the renderer reads: an unjudged verdict can only hide under another, so another is refused.
SECTION_KEYS = ("schema", "dependencies", "groups")
ENTRY_KEYS = ("advisories", "commit", "covers", "fetched", "files", "holds", "inside", "kept", "license", "match", "note",
              "patches", "pin", "ships", "source", "upstream", "version", "via", "why")
GROUP_KEYS = ("license", "names", "source", "why")
VERDICT_KEYS = ("checked", "reason", "verdict", "version")
MATCH_KEYS = ("cpe", "keyword")
# `publishes`, `files` and `published_sha256`: what of a page script's archive the site serves, and its digest (SEC-34).
PIN_KEYS = ("attribution", "commit", "files", "license", "note", "patches", "publishes", "published_sha256", "sha256",
            "ships", "source", "url", "version", "why")
NESTED_KEYS = ("advisories", "match", "dependencies", "groups")   # the keys that hold mappings, each checked in turn
PLAIN = (str, int, float, bool, datetime.date, type(None))
EXACT_VERSION = re.compile(r"^(==)?v?\d+(\.\d+)+([~+.-][\w.]+)?$")


def dropped_text(source):
    """A key written twice or a merge key: YAML keeps one value and no rule reads the other."""
    nodes, seen = [yaml.compose(source, Loader=yaml.SafeLoader)], set()
    while nodes:
        node = nodes.pop()
        if id(node) in seen:
            continue   # an alias leads back to a node already walked
        seen.add(id(node))
        if isinstance(node, yaml.SequenceNode):
            nodes += node.value
        if not isinstance(node, yaml.MappingNode):
            continue
        keys = set()
        for key, value in node.value:
            if key.tag.endswith(":merge") or (key.tag, key.value) in keys:
                yield (f"{MANIFEST}:{key.start_mark.line + 1}: `{key.value}` is a merge key or written twice, so YAML "
                       "drops text no rule reads")
            keys.add((key.tag, key.value))
            nodes += [key, value]


def unread(what, record, keys):
    """A key no rule knows, or a mapping where text belongs: either could hold an unjudged verdict."""
    if not isinstance(record, dict):
        yield f"{what}: not a mapping"
        return
    for key, value in record.items():
        if key not in keys:
            yield f"{what}: `{key}` is no key of it; a verdict goes under an entry's `advisories` only"
        elif key not in NESTED_KEYS and not all(isinstance(part, PLAIN)
                                                for part in (value if isinstance(value, list) else [value])):
            yield f"{what}: `{key}` takes text or a list of text"


def mapping(value):
    return value if isinstance(value, dict) else {}


def shape_findings(manifest):
    """Every part of dependencies.yml no rule would read."""
    yield from unread(MANIFEST, manifest, SECTION_KEYS)
    if manifest.get("schema") != "dependencies/1":
        yield f"{MANIFEST}: `schema` is not dependencies/1"
    for key, entry in mapping(manifest.get("dependencies")).items():
        yield from unread(key, entry or {}, ENTRY_KEYS)
        if "match" in mapping(entry):
            yield from unread(f"{key}: match", entry["match"], MATCH_KEYS)
        if "advisories" in mapping(entry) and not isinstance(entry["advisories"], dict):
            yield f"{key}: advisories: not a mapping"
        for identifier, record in mapping(mapping(entry).get("advisories")).items():
            yield from unread(f"{key}: {identifier}", record, VERDICT_KEYS)
    for kind, group in mapping(manifest.get("groups")).items():
        yield from unread(f"group {kind}", group or {}, GROUP_KEYS)


def readable(entry):
    """The entry as the rules can walk it; shape_findings reports whatever this drops."""
    entry = dict(mapping(entry))
    if "advisories" in entry:
        entry["advisories"] = {identifier: mapping(record)
                               for identifier, record in mapping(entry["advisories"]).items()}
    return entry


def load(root):
    """dependencies.yml, with every entry and group a mapping, and `problems` for what that leaves out."""
    try:
        source = (root / MANIFEST).read_text()
        manifest = yaml.safe_load(source) or {}
        entries = {key: readable(entry) for key, entry in manifest["dependencies"].items()}
        groups = {kind: mapping(group) for kind, group in (manifest.get("groups") or {}).items()}
        problems = [*dropped_text(source), *shape_findings(manifest)]
    except (OSError, yaml.YAMLError, KeyError, AttributeError) as error:
        raise scan.Unreadable(f"{MANIFEST}: {error!r}") from None
    return {"dependencies": entries, "groups": groups, "problems": problems}


def pin_findings(root, found):
    """A pin file is read like the manifest: no key twice, none unknown, no verdict."""
    for file in sorted({file for key, reference in found.items() if split(key)[0] == "pin"
                        for file in reference["files"]}):
        twice = []

        def once(pairs, twice=twice):
            names = [name for name, _ in pairs]
            twice.extend(name for name in set(names) if names.count(name) > 1)
            return dict(pairs)

        pin = json.loads(scan.read(root, file), object_pairs_hook=once)
        yield from (f"{file}: `{name}` is written twice, so the first is never read" for name in sorted(twice))
        yield from unread(file, pin, PIN_KEYS)


def split(key):
    kind, _, name = key.partition(" ")
    return kind, name


def read_pin_values(root, entries):
    """Each idf-part or toolchain `pin`/`commit` [file, regex], read from its file into `<key>_value`."""
    findings = []
    for key, entry in entries.items():
        for field in ("pin", "commit") if split(key)[0] in FACT_KINDS else ():
            if field not in entry:
                continue
            file, pattern = entry[field]
            path = root / file
            match = re.search(pattern, path.read_text(), re.M) if path.is_file() else None
            findings += [] if match else [f"{key}: {file} no longer states {field} ({pattern})"]
            entry[f"{field}_value"] = match.group(1) if match else "?"
    return findings


def answering(manifest, key):
    """The entry or group of dependencies.yml that answers for a reference, or "" when none does."""
    kind, name = split(key)
    entries = manifest["dependencies"]
    if key in entries:
        return key
    for owner, entry in entries.items():
        if key in (entry.get("covers") or []):
            return owner
        copies = entry.get("files") or [] if kind == "copied" and split(owner)[0] == "asset" else []
        if any(fnmatch.fnmatch(name, pattern) for pattern in copies):
            return owner
    if kind == "import" and f"python {scan.distribution_name(name)}" in entries:
        return f"python {scan.distribution_name(name)}"
    return f"group {kind}" if name in (manifest["groups"].get(kind) or {}).get("names", ()) else ""


def uncovered(manifest, found):
    for key, reference in sorted(found.items()):
        if not answering(manifest, key):
            yield f"{key} ({min(reference['files'])}): not in {MANIFEST}"


def pin_file(root, reference):
    return json.loads(scan.read(root, min(reference["files"])))


def unattributed(root, manifest, found):
    """Entries, groups and pin files that do not say where their code comes from and under which licence."""
    records = {key: entry for key, entry in manifest["dependencies"].items() if split(key)[0] != "pin"}
    records.update({f"group {kind}": group for kind, group in manifest["groups"].items()})
    records.update({file: json.loads(scan.read(root, file)) for key, reference in found.items()   # REG-7: in the pin
                    if split(key)[0] == "pin" for file in reference["files"]})
    for what, record in records.items():
        for field in ("source", "license"):
            if not record.get(field):
                yield f"{what}: no `{field}`"


def named(key, entry, found):
    """Whether anything in the tree still names a named-kind entry."""
    kind, name = split(key)
    if key in found or entry.get("via") or any(cover in found for cover in entry.get("covers") or []):
        return True
    return kind == "python" and any(split(other)[0] == "import" and scan.distribution_name(split(other)[1]) == name
                                    for other in found)


def left_over(manifest, found):
    """Entries, covers and group names that nothing in the tree names any more."""
    entries = manifest["dependencies"]
    for key, entry in entries.items():
        kind = split(key)[0]
        if kind not in NAMED_KINDS + FACT_KINDS:
            yield f"{key}: `{kind}` is no kind of dependency ({', '.join(NAMED_KINDS + FACT_KINDS)})"
        if kind in NAMED_KINDS and not named(key, entry, found):
            yield f"{key}: in {MANIFEST}, but nothing in the tree names it"
        for cover in entry.get("covers") or []:
            if cover not in found:
                yield f"{key}: covers `{cover}`, which nothing in the tree names"
        for via in entry.get("via") or []:
            if f"idf-component {via}" not in entries:
                yield f"{key}: comes via {via}, which is not in {MANIFEST}"
    for kind, group in manifest["groups"].items():
        for name in group.get("names") or []:
            if f"{kind} {name}" not in found:
                yield f"group {kind} {name}: nothing in the tree names it"


def copy_findings(manifest, found):
    """A source marked `owner/repo@commit` at another commit than the entry that covers it states."""
    for key, reference in sorted(found.items()):
        owner = answering(manifest, key) if split(key)[0] == "copied" else ""
        stated = str(manifest["dependencies"].get(owner, {}).get("version", ""))
        for commit in sorted(filter(None, reference["versions"])) if owner else ():
            if not stated.startswith(commit):
                yield f"{key} ({min(reference['files'])}): copied at {commit}, {owner} states `{stated}`"


def declared_version(key, entries, found):
    """The version the native files declare for `key`; a verdict holds for exactly this text."""
    kind, entry = split(key)[0], entries.get(key) or {}
    if kind in FACT_KINDS:
        fallback = (entries.get("toolchain esp-idf") or {}).get("pin_value", "") if kind == "idf-part" else ""
        return str(entry.get("pin_value") or entry.get("version") or fallback)
    return ", ".join(sorted(filter(None, found.get(key, {}).get("versions", ()))))


def never_stale(kind, version, uses):
    """Whether the bytes behind `version` can change while its text stays, so a verdict for it would never expire.

    `uses` is every version the tree names, an unpinned use as "".
    """
    return not version or "$" in version or any(floating(kind, use) for use in [*version.split(", "), *uses])


def advisory_findings(manifest, found):
    entries = manifest["dependencies"]
    for key, entry in entries.items():
        for identifier, record in (entry.get("advisories") or {}).items():
            if record.get("verdict") not in PUBLIC_VERDICTS:
                yield (f"{key}: {identifier}: only {' or '.join(PUBLIC_VERDICTS)} is published; take it out, an open "
                       "weakness is recorded in the private register")
                continue
            if not record.get("reason") or not isinstance(record.get("checked"), datetime.date):
                yield f"{key}: {identifier}: a verdict needs `reason` and `checked` (a date)"
            version = declared_version(key, entries, found)
            if never_stale(split(key)[0], version, found.get(key, {}).get("versions", ())):
                yield (f"{key}: {identifier}: the declared version `{version}` can move to other bytes unchanged, so "
                       "the verdict would never expire: record it in the private register")
            elif str(record.get("version")) != version:
                yield (f"{key}: {identifier}: judged for version {record.get('version')}, the tree declares {version}: "
                       "judge it again")


def floating(kind, version):
    """Why nothing pins the bytes behind `version`, or "" when something does or nothing here can tell."""
    if re.fullmatch(r"[0-9a-f]{40}", version):
        return ""
    if kind == "image":
        return "" if version.startswith("sha256:") else "latest" if version == "latest" else "tag"
    if kind == "action":
        return "tag"
    if kind in ("idf-component", "npm", "python"):
        return "" if EXACT_VERSION.match(version) else "range" if version else "unpinned"
    return ""


def floating_findings(root, found):
    """A floating reference the baseline does not hold, and a baseline line that no longer floats."""
    listed = {line for line in scan.read(root, FLOATING_BASELINE).splitlines() if line and not line.startswith("#")}
    loose = {f"{key}: {why}" for key, reference in found.items()
             for version in reference["versions"] if (why := floating(split(key)[0], version))}
    for line in sorted(loose - listed):
        yield (f"{line}: nothing pins its bytes: pin it exactly (a line added to {FLOATING_BASELINE} needs its "
               "reason in the pull request)")
    for line in sorted(listed - loose):
        yield f"{line}: in {FLOATING_BASELINE}, but no longer so: take the line out"


def findings(root, manifest, found):
    return [*manifest["problems"], *pin_findings(root, found), *found.problems, *uncovered(manifest, found),
            *left_over(manifest, found), *unattributed(root, manifest, found), *advisory_findings(manifest, found),
            *copy_findings(manifest, found), *floating_findings(root, found)]


def built_findings(manifest, directories):
    """Registry components a build resolved, transitive ones included, that the manifest does not list."""
    if not directories:
        raise scan.Unreadable("no build directory named")
    for directory in directories:
        try:
            paths = json.loads((Path(directory) / "project_description.json").read_text())["build_component_paths"]
        except (OSError, ValueError, KeyError) as error:
            raise scan.Unreadable(f"{directory}: no readable project_description.json ({error!r})") from None
        for path in filter(None, paths):   # ESP-IDF writes one empty path
            parts = Path(path).parts
            key = f"idf-component {parts[-1].replace('__', '/', 1)}"
            if "managed_components" in parts and key not in manifest["dependencies"]:
                yield f"{key} (built into {directory}): not in {MANIFEST}"
