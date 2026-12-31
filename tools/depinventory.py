#!/usr/bin/env python3
"""depinventory - every dependency of the repository, held against dependencies.yml, offline.

    depinventory check         fail on a reference with no entry, an entry nothing names, a missing source or
                               licence, a new floating version, an unpublishable or never-expiring verdict, a key
                               no rule reads, and a firmware pin, patch, start-up table or compiled-in asset the
                               manifest misses
    depinventory list          every reference, its versions, licence, source and the entry that answers for it
    depinventory built DIR...  fail on a registry component a build resolved that has no entry
    depinventory write         panel/DEPENDENCIES.md and panel/sbom.cdx.json (git-ignored, CI-42), firmware only
    depinventory selftest      a dependency added in each form on a scratch tree, each caught

tools/dependency_references.py finds the references, tools/dependency_manifest.py holds the rules.
CycloneDX is written here, not by syft or esp-idf-sbom: neither reads idf_component.yml without a full
build, and this runs in CI's validate job and the pre-push hook in seconds.

Exit 0 clean, 1 findings, 2 could not ask.

@req LIC-2 @req SEC-6
"""
import argparse
import fnmatch
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

import dependency_manifest as rules
import dependency_references as scan

ROOT = Path(__file__).resolve().parent.parent
# The firmware trees DEPENDENCIES.md and the SBOM describe; the manifest check reads the whole repository.
TREES = ("panel", "loader", "lumilang/engine", "lumilang/include", "lumilang/ports", "plugin/caps", "plugin/plugins", "probe",
         "components")
META, DOC, SBOM = rules.MANIFEST, "panel/DEPENDENCIES.md", "panel/sbom.cdx.json"
SECTIONS = {"components": "idf-component", "idf": "idf-part", "toolchain": "toolchain", "assets": "asset"}
# Binaries that carry code, fonts or an archive: listed wherever they lie. Pictures count in the firmware only.
CARRIER = r"ttf|otf|woff2?|bin|a|so|o|wasm|zip|gz|tgz|xz|jar|aar|dex|apk|whl|elf|dll|exe|class|pyc|deb|tflite"
CARRIED = re.compile(rf"\.({CARRIER})$", re.I)
BINARY = re.compile(rf"\.(png|jpe?g|gif|bmp|{CARRIER})$", re.I)
SOURCE = re.compile(r"\.(c|h|inc|S|cc|cpp)$")
BYTE = re.compile(r"\b0x[0-9a-fA-F]{1,2}\b")
COPYLEFT = re.compile(r"\b(A?GPL|LGPL|MPL|EPL|CDDL|EUPL)")
NOTICE = {"OFL": "ships: the font's copyright and OFL text must accompany the image",
          "Apache": "ships: Apache-2.0 asks for its licence and any NOTICE with the image",
          "MIT": "ships: its copyright notice must accompany the image",
          "BSD": "ships: its copyright notice must accompany the image"}
WANT = ("license", "source", "why")
DRIVERS = "components/board_io/"
# A start-up table at file level, and values written inline in a header.
TABLE = re.compile(r"^(?:static )?const (?:uint8_t|board_io_lcd_command_t) (\w+)\[[^=;]*=", re.M)
INLINE = re.compile(r"\(const uint8_t\[\]\) ?\{(?!__VA_ARGS__)|BOARD_IO_STEP\(0x")


def in_trees(path):
    return path.startswith(tuple(f"{tree}/" for tree in TREES))


def is_test(path):
    return "/test/" in f"/{path}/"


def is_blob(root, path):
    """A binary, or source that is mostly byte literals (a converted font or picture)."""
    if BINARY.search(path):
        return True
    if not SOURCE.search(path):
        return False
    text = (root / path).read_text(errors="replace")
    lines = [ln for ln in text.splitlines() if ln.strip()]
    dense = sum(len(BYTE.findall(ln)) >= 4 for ln in lines)
    return len(BYTE.findall(text)) >= 512 and dense >= 0.3 * len(lines)


def firmware_sections(manifest):
    """The manifest's firmware entries by section and name; the same mappings, so a pin value read once is seen."""
    return {section: {rules.split(key)[1]: entry for key, entry in manifest["dependencies"].items()
                      if rules.split(key)[0] == kind} for section, kind in SECTIONS.items()}


def manifest_components(root, files):
    """{name: {constraints: {spec: [consumer]}, consumers: [...]}} from every idf_component.yml."""
    comps = {}
    for f in (p for p in files if p.endswith("idf_component.yml")):
        deps = (yaml.safe_load((root / f).read_text()) or {}).get("dependencies") or {}
        for name, spec in deps.items():
            if name == "idf":
                continue
            c = comps.setdefault(name, {"constraints": {}, "consumers": []})
            ver = spec["version"] if isinstance(spec, dict) else str(spec)
            c["constraints"].setdefault(ver, []).append(str(Path(f).parent))
            c["consumers"].append(str(Path(f).parent))
    return comps


def missing(what, entry, findings):
    findings += [f"{what}: {META} gives no {k}" for k in WANT if not entry.get(k)]


def join_components(comps, meta, findings):
    mcomps = meta.get("components") or {}
    for name in sorted(set(comps) | set(mcomps)):
        recorded = mcomps.get(name)
        c = comps.setdefault(name, {"constraints": {}, "consumers": []})
        if recorded is None:
            recorded = {"license": "", "source": "", "why": "", "ships": True}   # rules.uncovered names it
        else:
            missing(name, recorded, findings)
        c.update(recorded)
        c.setdefault("ships", not all(is_test(x) for x in c["consumers"] or ["-"]))
    return comps


def read_pins(root, found, findings):
    pins = {}
    for file_path in sorted(file for key, reference in found.items() if rules.split(key)[0] == "pin"
                    for file in reference["files"] if in_trees(file)):
        pin = json.loads((root / file_path).read_text())
        findings += [f"{file_path}: a pin records `{field}` (REG-7, LIC-2)" for field in WANT if not pin.get(field)]
        pins[file_path] = {"license": pin.get("license", ""), "source": pin.get("source", ""),
                            "why": pin.get("why", ""), "version": pin.get("version") or pin.get("commit", ""),
                            "ships": pin.get("ships", not is_test(file_path)),
                            "patches": [os.path.normpath(Path(file_path).parent / patch) for patch in pin.get("patches") or []]}
    return pins


def claim_patches(files, comps, pins, findings):
    patches = [p for p in files if p.endswith(".patch")]
    claimed = {p: f for f, pin in pins.items() for p in pin["patches"]}
    for name, c in comps.items():
        for g in c.get("patches") or []:
            hit = fnmatch.filter(patches, g)
            findings += [] if hit else [f"{name}: patch glob {g} matches no tracked patch"]
            claimed.update({p: name for p in hit})
    findings += [f"{p}: a patch no component `patches` glob and no pin names" for p in patches if p not in claimed]
    return claimed


def check_assets(root, files, every_file, assets, pins, findings):
    covered = set()
    for name, a in assets.items():
        for g in a.get("files") or []:
            hit = fnmatch.filter(every_file, g)
            findings += [] if hit else [f"asset {name}: {g} matches no tracked file"]
            covered.update(hit)
        if a.get("fetched") and a["fetched"] not in pins:
            findings.append(f"asset {name}: fetched pin {a['fetched']} is not a tracked pin file")
        missing(f"asset {name}", a, findings)
    findings += [f"{p}: compiled-in data (a binary or byte-array source) no `assets` entry in {META} covers"
                 for p in files if p not in covered and not p.endswith(".patch") and is_blob(root, p)]
    findings += [f"{path}: a committed binary no `asset` entry in {META} covers" for path in every_file
                 if path not in covered and not in_trees(path) and CARRIED.search(path)]


def start_up_tables(root, files):
    """{a table's C name, or the file name of a header with inline values: its path} in the display and touch drivers."""
    tables = {}
    for path in files:
        if path.startswith(DRIVERS) and path.endswith((".c", ".h")) and not is_test(path):
            text = (root / path).read_text(errors="replace")
            tables.update(dict.fromkeys(TABLE.findall(text), path))
            tables.update({Path(path).name: path} if path.endswith(".h") and INLINE.search(text) else {})
    return tables


def check_tables(root, files, assets, findings):
    """@req LIC-2 - every start-up table is held by exactly one asset entry, so its licence and source are stated."""
    tables = start_up_tables(root, files)
    held = [(table, name) for name, asset in assets.items() for table in asset.get("holds") or []]
    names = [table for table, _ in held]
    findings += [f"{path}: start-up table {table} is in no asset's `holds` in {META}: state its licence and source"
                 for table, path in sorted(tables.items()) if table not in names]
    findings += [f"asset {name}: holds {table}, which " + ("no driver has" if table not in tables else "another entry holds too")
                 for table, name in held if table not in tables or names.count(table) > 1]


def gather(root, manifest, found):
    """(inventory, findings) of the firmware trees at root."""
    findings = rules.read_pin_values(root, manifest["dependencies"])
    meta, every_file = firmware_sections(manifest), scan.tracked(root)
    files = sorted(path for path in every_file if in_trees(path))
    comps = join_components(manifest_components(root, files), meta, findings)
    pins = read_pins(root, found, findings)
    claimed = claim_patches(files, {**comps, **(meta.get("idf") or {})}, pins, findings)   # an idf entry may carry patches too
    assets = meta.get("assets") or {}
    check_assets(root, files, every_file, assets, pins, findings)
    check_tables(root, files, assets, findings)
    gm = root / ".gitmodules"
    subs = re.findall(r"^\s*path = (\S+)", gm.read_text(), re.M) if gm.exists() else []
    return {"components": comps, "pins": pins, "patches": claimed, "meta": meta, "assets": assets,
            "submodules": subs}, findings


def flag(lic, ships):
    """Why a licence needs a reader ('ships: ...' for a notice it asks for), or ''."""
    if not lic:
        return "unknown licence"
    if lic.startswith("LicenseRef-") and lic != "LicenseRef-LumiLang":
        return "not an open-source SPDX licence: read its terms"
    if COPYLEFT.search(lic):
        return "copyleft"
    return next((v for k, v in NOTICE.items() if ships and lic.startswith(k)), "")


def binding(lic):
    """A copyleft licence with no permissive alternative and no linking exception."""
    return "exception" not in lic.lower() and all(COPYLEFT.search(alt) for alt in lic.split(" OR "))


def subject(root, patch):
    """The patch message's first paragraph, without mail headers."""
    para = []
    for ln in (root / patch).read_text(errors="replace").splitlines():
        ln = re.sub(r"^Subject: (\[PATCH[^]]*\] )?", "", ln).strip()
        if re.match(r"^(From|Date): |^From [0-9a-f]{40}", ln):
            continue
        if not ln and para:
            break
        para += [ln] if ln else []
    s = " ".join(para)
    return s if len(s) <= 140 else s[:139] + "…"


def cell(s):
    return str(s).replace("|", "\\|").replace("\n", " ")


def table(head, rows):
    return ["| " + " | ".join(head) + " |", "|" + "---|" * len(head)] + \
        ["| " + " | ".join(cell(c) for c in r) + " |" for r in rows]


def shipping(inv):
    """(name, entry) for everything an image carries: components, pins, idf parts, assets."""
    yield from inv["components"].items()
    yield from inv["pins"].items()
    yield from (inv["meta"].get("idf") or {}).items()
    yield from inv["assets"].items()


def flag_rows(inv):
    """(what, licence, flag) for each licence a reader must look at."""
    rows = [(n, x["license"], f + (f"; {x['note']}" if x.get("note") else ""))
            for n, x in shipping(inv) if (f := flag(x["license"], x.get("ships", True))) and not f.startswith("ships:")]
    rows += [(n, x["license"], x["note"]) for n, x in sorted(inv["components"].items())
             if x.get("note") and not flag(x["license"], True).startswith(("copyleft", "not", "unknown"))]
    return rows + [(n, "", "unknown licence") for n, x in (inv["meta"].get("toolchain") or {}).items()
                   if not x.get("license")]


def flags_section(inv):
    rows = flag_rows(inv)
    strong = [n for n, lic, f in rows if f.startswith("copyleft") and binding(lic)]
    notices = sorted({x["license"] for _, x in shipping(inv)
                      if x.get("ships", True) and flag(x["license"], True).startswith("ships:")})
    verdict = f"Copyleft without a permissive alternative or linking exception ships: {', '.join(strong)}." \
        if strong else "No copyleft code ships without a permissive alternative or a linking exception."
    return ["## Licence flags", ""] + table(("What", "Licence", "Flag"), rows) + [
        "", f"{verdict} What ships carries {', '.join(notices)} notices; an image is published without a "
        "third-party notices file today (LIC-3, #1829).", ""]


def idf_section(meta):
    ver = (meta.get("toolchain") or {}).get("esp-idf", {}).get("pin_value", "?")
    rows = [(n, x.get("pin_value") or x.get("version") or ver, x["license"], x["source"], x["why"])
            for n, x in (meta.get("idf") or {}).items()]
    return ["## Linked into every image: ESP-IDF and the compilers' runtimes", ""] + \
        table(("Part", "Version", "Licence", "Source", "Why"), rows) + [""]


def component_section(comps):
    rows = []
    for n, x in sorted(comps.items()):
        cons = "; ".join(f"`{k}` ({', '.join(v)})" for k, v in sorted(x["constraints"].items()))
        rows.append((n, cons or f"via {', '.join(x.get('via') or [])}", x["license"], x["source"],
                     "yes" if x["ships"] else "no", x["why"]))
    return ["## ESP Component Registry", "", "Resolved by the IDF component manager at build time within each "
            "constraint; no `dependencies.lock` is committed.", ""] + \
        table(("Component", "Constraint (consumer)", "Licence", "Source", "Ships", "Why"), rows) + [""]


def pin_section(pins):
    rows = [(f"`{n}`", f"`{x['version'][:12]}`", x["license"], x["source"], "yes" if x["ships"] else "no (tests)", x["why"])
            for n, x in sorted(pins.items())]
    return ["## Pinned fetches (`tools/fetchdep.py`)", ""] + \
        table(("Pin", "Version", "Licence", "Source", "Ships", "Why"), rows) + [""]


def patch_section(root, claimed):
    rows = [(f"`{p}`", over, subject(root, p)) for p, over in sorted(claimed.items())]
    return ["## Our patches over pinned upstreams", ""] + table(("Patch", "Over", "What it changes"), rows) + [""]


def asset_row(n, a):
    inside = f"inside {a['inside']}" if a.get("inside") else "not in this tree"
    how = f"fetched (`{a['fetched']}`)" if a.get("fetched") else ("committed" if a.get("files") else inside)
    how += "" if a.get("ships", True) else ", not compiled"
    files = ", ".join(f"`{g}`" for g in a.get("files") or []) or "-"
    name = f"{n} {a['version']}" if a.get("version") else n
    return (name, files, how, a["license"], a["source"], a["why"], a.get("kept") or a.get("note") or "-")


def asset_section(assets):
    rows = [asset_row(n, a) for n, a in sorted(assets.items())]
    return ["## Compiled-in assets", ""] + \
        table(("Asset", "Files", "How", "Licence", "Source", "Why", "Committed because"), rows) + [""]


def toolchain_section(meta, subs):
    rows = [(n, "`" + x.get("pin_value", "?") + (f" ({x['commit_value'][:12]})" if x.get("commit_value") else "") + "`",
             x.get("license", ""), x["source"], x["why"]) for n, x in (meta.get("toolchain") or {}).items()]
    names = ", ".join(f"`{s}`" for s in subs) or "none"
    return ["## Toolchain", ""] + table(("Tool", "Pin", "Licence", "Source", "Why"), rows) + [
        "", f"Submodules ({names}) are other products; the firmware build reads none of them.", ""]


def render(root, inv):
    head = ["# Firmware dependencies", "",
            "Generated by `python3 tools/depinventory.py write` from every `idf_component.yml`, pin file",
            f"and `patches/` under {', '.join(f'`{t}/`' for t in TREES)}, joined with `{META}`; CI's",
            "`check` fails when a dependency, patch or compiled-in asset is unlisted.",
            f"Machine-readable: `{SBOM}` (CycloneDX 1.5). Third-party source is fetched, never committed (REG-7).", ""]
    meta = inv["meta"]
    return "\n".join(head + flags_section(inv) + idf_section(meta) + component_section(inv["components"]) +
                     pin_section(inv["pins"]) + patch_section(root, inv["patches"]) + asset_section(inv["assets"]) +
                     toolchain_section(meta, inv["submodules"]))


def bom_entry(kind, name, version, x, group=None):
    """A CycloneDX component; version only when exact, a registry constraint as a property."""
    lic, src = x["license"], x["source"]
    d = {"type": kind, "name": name, "scope": "required" if x.get("ships", True) else "excluded"}
    d.update({"version": version} if version else {})
    d.update({"group": group} if group else {})
    cons = sorted(x.get("constraints") or {})
    d.update({"properties": [{"name": "idf-component-manager:constraint", "value": c} for c in cons]} if cons else {})
    d["licenses"] = [{"expression": lic}] if lic and not lic.startswith("LicenseRef-") else \
        [{"license": {"name": lic or "NOASSERTION"}}]
    d["externalReferences"] = [{"type": "vcs", "url": src}] if src else []
    d["bom-ref"] = f"{kind}:{group + '/' if group else ''}{name}"
    return d


def sbom(inv):
    meta = inv["meta"]
    idfver = (meta.get("toolchain") or {}).get("esp-idf", {}).get("pin_value")
    comps = [bom_entry("library", n.rpartition("/")[2], None, x, n.rpartition("/")[0])
             for n, x in sorted(inv["components"].items())]
    comps += [bom_entry("framework" if n == "esp-idf" else "library", n, x.get("pin_value") or x.get("version") or idfver, x)
              for n, x in (meta.get("idf") or {}).items()]
    comps += [bom_entry("library", Path(n).stem, x["version"], x) for n, x in sorted(inv["pins"].items())]
    comps += [bom_entry("data", n, a.get("version"), a) for n, a in sorted(inv["assets"].items())]
    return {"bomFormat": "CycloneDX", "specVersion": "1.5", "version": 1,
            "metadata": {"component": {"type": "firmware", "name": "LumiLang panel", "bom-ref": "panel"}},
            "components": comps}


def load(root):
    """(manifest, references, inventory, firmware findings) of the tree at root."""
    manifest, found = rules.load(root), scan.references(root)
    inventory, findings = gather(root, manifest, found)
    return manifest, found, inventory, findings


def outputs(root):
    _, _, inventory, findings = load(root)
    return {DOC: render(root, inventory), SBOM: json.dumps(sbom(inventory), indent=1) + "\n"}, findings


def check(root):
    manifest, found, inventory, findings = load(root)
    findings += rules.findings(root, manifest, found)
    if not findings:
        render(root, inventory), sbom(inventory)   # a manifest the generator cannot render fails here, not at release
    return findings


def listing(root):
    manifest, found, _, _ = load(root)
    entries = manifest["dependencies"]
    for key, reference in sorted(found.items()):
        owner = rules.answering(manifest, key)
        if key.startswith("pin "):
            record = rules.pin_file(root, reference)
        elif owner:
            record = entries.get(owner) or manifest["groups"][rules.split(key)[0]]
        else:
            record = {}
        versions = ", ".join(sorted(filter(None, reference["versions"]))) or "-"
        print(" | ".join((key, versions, record.get("license") or "?", record.get("source") or "?",
                          owner or "NOT LISTED", min(reference["files"]))))
    print(f"{len(found)} references, {len(entries)} manifest entries")


# One dependency of every form the readers know, each answered for, so a case's addition is the only finding.
FIXTURE = {
    "dependencies.yml": """schema: dependencies/1
dependencies:
  idf-component acme/panel: {license: MIT, source: x, why: x}
  idf-part lwip: {license: BSD-3-Clause, source: x, why: x, covers: [requires lwip]}
  toolchain sdk: {license: MIT, source: x, why: x, pin: [Dockerfile, '^FROM sdk@(\\S+)'], covers: [image sdk]}
  pin https://github.com/acme/lib.git:
    advisories:
      CVE-2000-0001: {verdict: fixed, version: abc, reason: x, checked: 2000-01-01}
  npm left: {license: MIT, source: x}
  npm-lockfile web/package-lock.json: {license: MIT, source: x}
  python pyyaml: {license: MIT, source: x, covers: [import yaml]}
  action acme/act: {license: MIT, source: x}
  image broker: {license: MIT, source: x}
  download get.acme.org/tool: {license: MIT, source: x}
  submodule https://github.com/acme/sub.git: {license: MIT, source: x}
groups:
  requires: {license: Apache-2.0, source: x, names: [log]}
  apt: {license: LicenseRef-per-package, source: x, names: [curl]}
""",
    "tools/dependency-floating-baseline.txt": "# floats today\n" + "".join(f"{line}\n" for line in (
        "action acme/act: tag", "idf-component acme/panel: range", "image broker: tag")),
    "panel/main/idf_component.yml": 'dependencies:\n  idf: ">=6"\n  acme/panel: "^1.0"\n',
    "panel/main/CMakeLists.txt": "idf_component_register(SRCS a.c REQUIRES lwip PRIV_REQUIRES log)\n",
    "panel/deps/lib.json": '{"url": "https://github.com/acme/lib.git", "commit": "abc", "license": "MIT", '
                           '"source": "x", "why": "x"}\n',
    "web/package.json": '{"dependencies": {"left": "^1.0.0"}}\n',
    "web/package-lock.json": '{"packages": {"node_modules/left": {"version": "1.0.0", '
                             '"resolved": "https://registry.npmjs.org/left/-/left-1.0.0.tgz"}}}\n',
    "tools/requirements.txt": "PyYAML==6.0.3\n",
    # Nothing in this script's messages, other git commands, further lines or longer tokens is a dependency.
    "tools/run.py": 'import os\nimport sys\nimport yaml\nif not os:\n    sys.exit("apt-get install -y clang")\n'
                    '    os.system("pip install PyYAML==6.0.3\\nmake all\\n")\n'
                    '    sys.run(["git", "commit", "-m", "pip install nothing"])\n'
                    '    sys.run(["git", "remote", "add", "x", "https://github.com/acme/not-fetched"])\n'
                    '# acme/word@deadbeefzz\n',
    ".github/workflows/build.yml": "jobs:\n  a:\n    steps:\n      - uses: acme/act@v1\n",
    "k8s/broker.yml": "apiVersion: v1\n      image: broker:2\n",
    "Dockerfile": "FROM sdk@sha256:aa\nRUN apt-get update \\\n && apt-get install -y \\\n      curl\n"
                  "# syntax=acme/not-a-directive\n",
    "tools/get.sh": "curl -fsSL https://get.acme.org/tool/v1.2.3/tool.tgz -o t.tgz\n",
    ".gitmodules": '[submodule "sub"]\n\tpath = sub\n\turl = https://github.com/acme/sub.git\n',
}


def add(path, text, old=""):
    """An edit of a case: replace `old` in `path` with `text`; with `old` empty, append, creating the file."""
    return path, old, text


BROKER = "image broker: {license: MIT, source: x}"   # a fixture entry the cases below rewrite


def verdict_on(entry, version):
    """The entry with one verdict for `version`."""
    return add("dependencies.yml", f"{entry}, advisories: {{CVE-2000-0003: {{verdict: not-reached, version: \"{version}\", "
               "reason: x, checked: 2000-01-01}}}", f"{entry}}}")


CASES = {   # name: (edits, a finding that must name what was added or left)
    "a verdict under a group": ([add("dependencies.yml", "names: [curl], advisories: {}}", "names: [curl]}")],
                                "group apt: `advisories` is no key"),
    "a verdict under a misspelt key": ([add("dependencies.yml", BROKER[:-1] + ", advisory: {}}", BROKER)],
                                       "image broker: `advisory` is no key"),
    "a verdict in a new section": ([add("dependencies.yml", "open: {}\n")], "`open` is no key"),
    "an entry written twice": ([add("dependencies.yml", f"image broker: {{}}\n  {BROKER}", BROKER)],
                               "`image broker` is a merge key or written twice"),
    "a merge key": ([add("dependencies.yml", "image broker: {<<: {license: MIT}, source: x}", BROKER)],
                    "`<<` is a merge key"),
    "a mapping where text belongs": ([add("dependencies.yml", BROKER[:-1] + ", note: {verdict: affected}}", BROKER)],
                                     "image broker: `note` takes text"),
    "a field of its own in a verdict": ([add("dependencies.yml", "reason: x, reach: x,", "reason: x,")],
                                        "CVE-2000-0001: `reach` is no key"),
    "a verdict in a pin file": ([add("panel/deps/lib.json", '"why": "x", "advisories": {}}', '"why": "x"}')],
                                "lib.json: `advisories` is no key"),
    "a pin key written twice": ([add("panel/deps/lib.json", '"why": "affected", "why": "x"}', '"why": "x"}')],
                                "lib.json: `why` is written twice"),
    "a verdict on a floating version": ([verdict_on(BROKER[:-1], "2")], "would never expire"),
    "a verdict with no version to go by": ([verdict_on("download get.acme.org/tool: {license: MIT, source: x", "")],
                                           "would never expire"),
    "a table copied at a commit": ([add("panel/main/table.c", "/* acme/vendor@0123abc init.c lines 1-9 */\n")],
                                   "copied acme/vendor ("),
    "an apt install behind option variables": ([add("tools/get.sh", "apt-get $APT install -y bison\n")], "apt bison ("),
    "a package list over several lines": ([add("tools/get.sh", 'PKGS="curl\n      gdb"\n')], "apt gdb ("),
    "an install a Python script runs": (
        [add("tools/run.py", 'import subprocess\nsubprocess.run("apt-get update && apt-get install -y flex", shell=True)\n')],
        "apt flex ("),
    "an install in a Python argument list": (
        [add("tools/run.py", 'import subprocess\nsubprocess.run([sys.executable, "-m", "pip", "install", "attrs"])\n')],
        "python attrs ("),
    "a repository a Python script clones": (
        [add("tools/run.py", 'run(["git", "clone", "--depth", "1",\n     "https://github.com/acme/emu.git", "emu"])\n')],
        "download github.com/acme/emu ("),
    "a Dockerfile frontend": ([add("tools/Dockerfile.new", "# syntax=docker/dockerfile:1.7\nFROM sdk@sha256:aa\n")],
                              "image docker/dockerfile ("),
    "an install with a flag between its words": (
        [add("tools/flags.py", 'run(["apt-get",\n     "-y", "install", "bison"])\n')], "apt bison ("),
    "a verdict on a name also installed unpinned": (
        [add("dependencies.yml", "python pyyaml: {license: MIT, source: x, covers: [import yaml], advisories: "
             "{CVE-2000-0004: {verdict: fixed, version: ==6.0.3, reason: x, checked: 2000-01-01}}}",
             "python pyyaml: {license: MIT, source: x, covers: [import yaml]}"),
         add("tools/get.sh", "pip install PyYAML\n")], "CVE-2000-0004: the declared version"),
    "a table copied at another commit than stated": (
        [add("panel/main/table.c", "/* acme/vendor@4567def init.c */\n"),
         add("dependencies.yml", "dependencies:\n  asset table: {license: MIT, source: x, why: x, version: 0123abc, "
             "files: [panel/main/table.c], covers: [copied acme/vendor]}\n", "dependencies:\n")],
        "copied at 4567def"),
    "a registry component": ([add("panel/main/idf_component.yml", '  acme/new: "^1.0"\n')], "idf-component acme/new ("),
    "a registry component in a new manifest": ([add("new/idf_component.yml", "dependencies:\n  acme/other: '*'\n")],
                                               "idf-component acme/other ("),
    "an import from another host": (
        [add("web/app.mjs", 'import {x} from "https://esm.acme.org/x@1";\n')], "download esm.acme.org/x ("),
    "an import map entry": ([add("web/map.html", '    "x": "https://cdn.acme.org/x/index.js",\n')],
                            "download cdn.acme.org/x/index.js ("),
    "a web font": ([add("web/site.css", "@import url(https://fonts.acme.org/css?family=x);\n")],
                   "download fonts.acme.org/css ("),
    "an address a Dockerfile takes as an argument": (
        [add("Dockerfile", "ARG TOOL_URL=https://dl.acme.org/tool/latest\n")], "download dl.acme.org/tool/latest ("),
    "a pip install in a workflow": ([add(".github/workflows/build.yml", "      - run: pip install attrs\n")],
                                    "python attrs ("),
    "a component a lock file resolved": ([add("panel/dependencies.lock", "dependencies:\n  acme/deep: {version: 1.0.0}\n")],
                                         "idf-component acme/deep ("),
    "a deps file that is no pin": ([add("panel/deps/tag.json", '{"url": "https://example.net/t.git", "tag": "v1"}')],
                                   "panel/deps/tag.json: not a pin"),
    "an unpinned install of a pinned name": ([add("tools/get.sh", "pip install PyYAML\n")], "python pyyaml: unpinned"),
    "an install behind a plain flag": ([add("tools/get.sh", "apt-get install -f gdb\n")], "apt gdb ("),
    "a pin in any JSON file": ([add("x/new.json", '{"url": "https://example.net/n.git", "commit": "0"}')],
                               "pin https://example.net/n.git ("),
    "a submodule": ([add(".gitmodules", '[submodule "n"]\n\tpath = n\n\turl = https://github.com/acme/n.git\n')],
                    "submodule https://github.com/acme/n.git ("),
    "an npm dependency": ([add("web/package.json", '{"dependencies": {"left": "1", "right": "1"}}',
                               '{"dependencies": {"left": "^1.0.0"}}')], "npm right ("),
    "a package.json without a lockfile": ([add("other/package.json", '{"devDependencies": {"left": "1"}}')],
                                          "other/package.json: depends on left with no package-lock.json"),
    "a lockfile that fetches outside the registry": (
        [add("web/package-lock.json", '"resolved": "git+ssh://git@github.com/acme/fork.git"', '"resolved": '
             '"https://registry.npmjs.org/left/-/left-1.0.0.tgz"')], "download github.com/acme/fork ("),
    "a Python requirement": ([add("tools/requirements.txt", "requests>=2\n")], "python requests ("),
    "a pip install in a script": ([add("tools/get.sh", 'python3 -m pip install -q --target "$T" flask==3\n')],
                                  "python flask ("),
    "a third-party Python import": ([add("tools/run.py", "def late():\n    import numpy\n")], "import numpy ("),
    "an apt package": ([add("Dockerfile", "RUN apt-get install -y --no-install-recommends gdb\n")], "apt gdb ("),
    "an apk package": ([add("k8s/job.yml", "apiVersion: v1\n        - apk add --no-cache jq\n")], "apk jq ("),
    "an npm package installed by a script": ([add("tools/get.sh", "npx --yes serve@14 .\n")], "npm serve ("),
    "a GitHub action": ([add(".github/workflows/build.yml", "      - uses: acme/fresh@v2\n")], "action acme/fresh ("),
    "a container image": ([add("k8s/broker.yml", "      image: ghcr.io/acme/new:latest\n")], "image ghcr.io/acme/new ("),
    "a base image": ([add("tools/Dockerfile.new", "FROM alpine:3\n")], "image alpine ("),
    "a download": ([add("tools/get.sh", "wget https://dl.acme.org/bin/x.tar.gz\n")], "download dl.acme.org/bin/x.tar.gz ("),
    "a script tag from another host": ([add("web/page.html", '<script src="https://cdn.acme.org/lib.js"></script>\n')],
                                       "download cdn.acme.org/lib.js ("),
    "an ESP-IDF component with third-party code": (
        [add("panel/main/CMakeLists.txt", "list(APPEND requires json)\n")], "requires json ("),
    "copied source": ([add("panel/main/copy.h", "/* Copied from https://github.com/acme/lib */\n")],
                      "copied panel/main/copy.h ("),
    "a manifest no reader knows": ([add("tool/Cargo.toml", "[dependencies]\n")], "tool/Cargo.toml: no reader"),
    "a compiled-in binary": ([add("panel/main/logo.png", "png")], "logo.png: compiled-in data"),
    "a compiled-in byte array": ([add("panel/main/pic.c", ("0x00, " * 16 + "\n") * 64)], "pic.c: compiled-in data"),
    "a committed binary outside the firmware": ([add("tools/blob.jar", "jar")], "tools/blob.jar: a committed binary"),
    "a new floating version": ([add("panel/main/idf_component.yml", '  acme/new: "^1.0"\n')],
                               "idf-component acme/new: range: nothing pins"),
    "a floating baseline line that no longer floats": (
        [add("k8s/broker.yml", "image: broker@sha256:bb", "image: broker:2")], "image broker: tag: in tools/"),
    "a firmware entry without a licence": (
        [add("dependencies.yml", "acme/panel: {source: x, why: x}", "acme/panel: {license: MIT, source: x, why: x}")],
        "idf-component acme/panel: no `license`"),
    "an entry without a licence": ([add("dependencies.yml", "image broker: {source: x}",
                                        "image broker: {license: MIT, source: x}")], "image broker: no `license`"),
    "an entry without a source": ([add("dependencies.yml", "action acme/act: {license: MIT}",
                                       "action acme/act: {license: MIT, source: x}")], "action acme/act: no `source`"),
    "a group without a licence": ([add("dependencies.yml", "apt: {source: x", "apt: {license: LicenseRef-per-package, source: x")],
                                  "group apt: no `license`"),
    "a start-up table without a licence": (
        [add("components/board_io/new.c", "static const board_io_lcd_command_t NEW[] = {\n")], "start-up table NEW is in no"),
    "a header of start-up values without a licence": (
        [add("components/board_io/include/epd_new.h", "    send(0x01, (const uint8_t[]) {0x07}, 1);\n")], "table epd_new.h is in no"),
    "a start-up table that is gone": (
        [add("dependencies.yml", "dependencies:\n  asset old: {license: MIT, source: x, why: x, holds: [OLD]}\n", "dependencies:\n")],
        "holds OLD, which no driver has"),
    "an unclaimed patch": ([add("panel/main/patches/stray.patch", "x\n")], "stray.patch: a patch no"),
    "a pin without a licence": ([add("panel/deps/lib.json", '"licence"', '"license"')], "records `license`"),
    "a toolchain pin no longer stated": ([add("Dockerfile", "FROM sdk:1\n", "FROM sdk@sha256:aa\n")], "no longer states pin"),
    "an entry nothing names": ([add("web/package.json", "{}", '{"dependencies": {"left": "^1.0.0"}}')],
                               "npm left: in dependencies.yml, but nothing"),
    "a group name nothing names": ([add("Dockerfile", "", "      curl\n")], "group apt curl: nothing"),
    "a verdict for another version": ([add("panel/deps/lib.json", '"def"', '"abc"')], "judge it again"),
    "an open weakness written here": ([add("dependencies.yml", "verdict: affected", "verdict: fixed")],
                                      "recorded in the private register"),
}


def scratch_check(edits):
    """check() on a scratch repository of FIXTURE with `edits` applied."""
    with tempfile.TemporaryDirectory(prefix="depinventory-") as directory:
        root, files = Path(directory), dict(FIXTURE)
        for path, old, new in edits:
            assert old in files.get(path, ""), f"{path} holds no {old!r}"
            files[path] = files[path].replace(old, new) if old else files.get(path, "") + new
        for path, text in files.items():
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_text(text)
        subprocess.run(["git", "init", "-q"], cwd=root, check=True)
        subprocess.run(["git", "add", "-A"], cwd=root, check=True)
        return check(root)


def built_cases():
    """{name: passed} for the check of a build's resolved components, on a hand-written build description."""
    manifest = {"dependencies": {"idf-component acme/panel": {}}}
    with tempfile.TemporaryDirectory(prefix="depinventory-") as directory:
        paths = ["/idf/components/log", "", "/p/managed_components/acme__panel", "/p/managed_components/acme__deep"]
        (Path(directory) / "project_description.json").write_text(json.dumps({"build_component_paths": paths}))
        got = list(rules.built_findings(manifest, [directory]))
        results = {"a component only a build resolved": len(got) == 1 and "idf-component acme/deep (" in got[0]}
    try:
        list(rules.built_findings(manifest, [directory]))
        results["a build that is not there is not a pass"] = False
    except scan.Unreadable:
        results["a build that is not there is not a pass"] = True
    return results


def selftest():
    results = {"the scratch tree as it is": scratch_check([]) == [], **built_cases()}
    for name, (edits, needle) in CASES.items():
        got = scratch_check(edits)
        results[name] = any(needle in finding for finding in got)
        if not results[name]:
            print(f"     got {got}")
    for name, passed in results.items():
        print(f"{'ok  ' if passed else 'FAIL'} {name}")
    return sum(not passed for passed in results.values())


PASSED = {"check": "every dependency the tree names is in dependencies.yml",
          "built": "every registry component the build resolved is in dependencies.yml",
          "write": f"wrote {DOC} and {SBOM}"}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("cmd", choices=("check", "list", "built", "write", "selftest"))
    parser.add_argument("directories", nargs="*", help="build directories, for `built`")
    arguments = parser.parse_args(argv)
    try:
        if arguments.cmd == "selftest":
            return 1 if selftest() else 0
        if arguments.cmd == "list":
            listing(ROOT)
            return 0
        if arguments.cmd == "write":
            out, findings = outputs(ROOT)
            for path, text in out.items():
                (ROOT / path).write_text(text)
        elif arguments.cmd == "built":
            findings = list(rules.built_findings(rules.load(ROOT), arguments.directories))
        else:
            findings = check(ROOT)
    except scan.Unreadable as error:
        print(f"depinventory: cannot ask: {error}", file=sys.stderr)
        return 2
    for f in findings:
        print(f"FAIL {f}")
    if not findings:
        print(f"ok - {PASSED[arguments.cmd]}")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
