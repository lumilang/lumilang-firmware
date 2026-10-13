#!/usr/bin/env python3
"""depinventory - the firmware's dependencies, generated from its manifests.

    depinventory write      panel/DEPENDENCIES.md and panel/sbom.cdx.json from the tree
    depinventory check      fail when either is stale, or the tree and panel/dependencies.yml disagree
    depinventory selftest   each disagreement made on a scratch tree, each caught

Reads every idf_component.yml, deps/*.json pin and patches/ file under the firmware trees, and
panel/dependencies.yml for what a manifest cannot say (licence, source, why). `check` fails on a
registry component, pin or patch one side lists and the other does not, a pin without `license`,
`source` and `why`, a toolchain pin its file no longer states, and a compiled-in asset (a binary
or byte-array source file) no `assets` entry covers. CycloneDX is written here, not by syft or
esp-idf-sbom: neither reads idf_component.yml without a full build, and this runs in CI's
validate job in under a second.

Exit 0 clean, 1 findings, 2 could not ask.

@req LIC-2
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

ROOT = Path(__file__).resolve().parent.parent
TREES = ("panel", "lumilang/engine", "lumilang/include", "lumilang/ports", "plugin/caps", "plugin/plugins", "probe", "components")
META, DOC, SBOM = "panel/dependencies.yml", "panel/DEPENDENCIES.md", "panel/sbom.cdx.json"
BINARY = re.compile(r"\.(png|jpe?g|gif|bmp|ttf|otf|woff2?|bin|a|so|o|wasm|zip|gz|tgz|xz)$", re.I)
SOURCE = re.compile(r"\.(c|h|inc|S|cc|cpp)$")
BYTE = re.compile(r"\b0x[0-9a-fA-F]{1,2}\b")
COPYLEFT = re.compile(r"\b(A?GPL|LGPL|MPL|EPL|CDDL|EUPL)")
NOTICE = {"OFL": "ships: the font's copyright and OFL text must accompany the image",
          "Apache": "ships: Apache-2.0 asks for its licence and any NOTICE with the image",
          "MIT": "ships: its copyright notice must accompany the image",
          "BSD": "ships: its copyright notice must accompany the image"}
WANT = ("license", "source", "why")


class Unaskable(Exception):
    pass


def tracked(root):
    r = subprocess.run(["git", "ls-files", "-z", "--", *TREES], cwd=root, capture_output=True, text=True)
    if r.returncode:
        raise Unaskable(f"git ls-files: {r.stderr.strip()}")
    return sorted(p for p in r.stdout.split("\0") if p)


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


def load_meta(root):
    try:
        return yaml.safe_load((root / META).read_text()) or {}
    except (OSError, yaml.YAMLError) as e:
        raise Unaskable(f"{META}: {e}") from None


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
        m = mcomps.get(name)
        c = comps.setdefault(name, {"constraints": {}, "consumers": []})
        if m is None:
            findings.append(f"{name}: in an idf_component.yml, not in {META} components")
            m = {"license": "", "source": "", "why": "", "ships": True}
        elif not c["consumers"] and not m.get("via"):
            findings.append(f"{name}: in {META} with no `via`, and no idf_component.yml names it")
        missing(name, m, findings)
        c.update(m)
        c.setdefault("ships", not all(is_test(x) for x in c["consumers"] or ["-"]))
    return comps


def read_pins(root, files, findings):
    pins = {}
    for f in (p for p in files if re.search(r"(^|/)deps/[^/]+\.json$", p)):
        spec = json.loads((root / f).read_text())
        findings += [f"{f}: a pin records `{k}` (REG-7, LIC-2)" for k in WANT if not spec.get(k)]
        pins[f] = {"license": spec.get("license", ""), "source": spec.get("source", ""),
                   "why": spec.get("why", ""), "version": spec.get("version") or spec.get("commit", ""),
                   "ships": spec.get("ships", not is_test(f)),
                   "patches": [os.path.normpath(Path(f).parent / p) for p in spec.get("patches") or []]}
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


def read_pin_values(root, meta, findings):
    """Each idf/toolchain `pin`/`commit` [file, regex], read from its file into `<key>_value`."""
    for section in ("idf", "toolchain"):
        for name, m in (meta.get(section) or {}).items():
            for k in ("pin", "commit"):
                if k not in m:
                    continue
                file, rx = m[k]
                path = root / file
                got = re.search(rx, path.read_text(), re.M) if path.is_file() else None
                findings += [] if got else [f"{section} {name}: {file} no longer states {k} ({rx})"]
                m[f"{k}_value"] = got.group(1) if got else "?"


def check_assets(root, files, assets, pins, findings):
    covered = set()
    for name, a in assets.items():
        for g in a.get("files") or []:
            hit = fnmatch.filter(files, g)
            findings += [] if hit else [f"asset {name}: {g} matches no tracked file"]
            covered.update(hit)
        if a.get("fetched") and a["fetched"] not in pins:
            findings.append(f"asset {name}: fetched pin {a['fetched']} is not a tracked deps/*.json")
        missing(f"asset {name}", a, findings)
    findings += [f"{p}: compiled-in data (a binary or byte-array source) no `assets` entry in {META} covers"
                 for p in files if p not in covered and not p.endswith(".patch") and is_blob(root, p)]


def gather(root):
    """(inventory, findings) for the tree at root."""
    findings, meta, files = [], load_meta(root), tracked(root)
    comps = join_components(manifest_components(root, files), meta, findings)
    pins = read_pins(root, files, findings)
    claimed = claim_patches(files, comps, pins, findings)
    read_pin_values(root, meta, findings)
    assets = meta.get("assets") or {}
    check_assets(root, files, assets, pins, findings)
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
    return ["## Pinned fetches (`deps/*.json`, `tools/fetchdep.py`)", ""] + \
        table(("Pin", "Version", "Licence", "Source", "Ships", "Why"), rows) + [""]


def patch_section(root, claimed):
    rows = [(f"`{p}`", over, subject(root, p)) for p, over in sorted(claimed.items())]
    return ["## Our patches over pinned upstreams", ""] + table(("Patch", "Over", "What it changes"), rows) + [""]


def asset_row(n, a):
    how = f"fetched (`{a['fetched']}`)" if a.get("fetched") else ("committed" if a.get("files") else "inside lvgl/lvgl")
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
            "Generated by `python3 tools/depinventory.py write` from every `idf_component.yml`, `deps/*.json`",
            f"and `patches/` under {', '.join(f'`{t}/`' for t in TREES)}, joined with `{META}`; CI's",
            "`check` fails when this file is stale or a dependency, patch or compiled-in asset is unlisted.",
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


def outputs(root):
    inv, findings = gather(root)
    return {DOC: render(root, inv), SBOM: json.dumps(sbom(inv), indent=1) + "\n"}, findings


def check(root):
    out, findings = outputs(root)
    for path, text in out.items():
        if not (root / path).is_file() or (root / path).read_text() != text:
            findings.append(f"{path} is stale: python3 tools/depinventory.py write")
    return findings


CASES = {   # name: (break the scratch tree, a finding that must name it)
    "a component no meta names": (lambda r: _edit(r, "panel/main/idf_component.yml", "", '  acme/new_lib: "^1.0.0"\n'),
                                  "acme/new_lib: in an idf_component.yml"),
    "a pin without a licence": (lambda r: _edit(r, "lumilang/engine/deps/lwjson.json", '"license"', '"licence"'),
                                "records `license`"),
    "an unclaimed patch": (lambda r: _edit(r, "panel/main/patches/stray.patch", "", "x\n"), "stray.patch: a patch no"),
    "an uncovered binary": (lambda r: _edit(r, "panel/main/logo.png", "", "png"), "logo.png: compiled-in data"),
    "an uncovered byte array": (lambda r: _edit(r, "panel/main/pic.c", "", ("0x00, " * 16 + "\n") * 64),
                                "pic.c: compiled-in data"),
    "a stale DEPENDENCIES.md": (lambda r: _edit(r, DOC, "", "drift\n"), "DEPENDENCIES.md is stale"),
    "a toolchain pin no longer stated": (lambda r: _edit(r, "k8s/esp32-lab/idf-image.yml", "idf_describe:", "idf_d:"),
                                         "no longer states pin"),
}


def _edit(r, path, old, new):
    """Replace old with new in path; with old empty, append new (creating the file)."""
    p = r / path
    text = p.read_text() if p.is_file() else ""
    p.write_text(text.replace(old, new) if old else text + new)


def scratch_check(inputs, breakit):
    """check() on a scratch repository of the working tree's inputs, broken by breakit."""
    with tempfile.TemporaryDirectory() as tmp:
        r = Path(tmp)
        for p in inputs:
            (r / p).parent.mkdir(parents=True, exist_ok=True)
            (r / p).write_bytes((ROOT / p).read_bytes())
        if breakit:
            breakit(r)
        subprocess.run(["git", "init", "-q"], cwd=r, check=True)
        subprocess.run(["git", "add", "-A"], cwd=r, check=True)
        return check(r)


def selftest_inputs():
    """Every file check() reads: the firmware trees, the inventory and the files toolchain pins name."""
    meta = load_meta(ROOT)
    reads = [x[k][0] for s in ("idf", "toolchain") for x in (meta.get(s) or {}).values() for k in ("pin", "commit") if k in x]
    return sorted({p for p in tracked(ROOT) + [META, DOC, SBOM, ".gitmodules"] + reads if (ROOT / p).is_file()})


def selftest():
    inputs, failed = selftest_inputs(), 0
    for name, (breakit, needle) in [("the tree as it is", (None, None)), *CASES.items()]:
        got = scratch_check(inputs, breakit)
        hit = [g for g in got if needle and needle in g]
        ok = bool(hit) if breakit else not got
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {(hit or got or ['clean'])[0]}")
    return failed


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("cmd", choices=("write", "check", "selftest"))
    a = ap.parse_args(argv)
    try:
        if a.cmd == "selftest":
            return 1 if selftest() else 0
        if a.cmd == "write":
            out, findings = outputs(ROOT)
            for path, text in out.items():
                (ROOT / path).write_text(text)
        else:
            findings = check(ROOT)
    except Unaskable as e:
        print(f"depinventory: cannot ask: {e}", file=sys.stderr)
        return 2
    for f in findings:
        print(f"FAIL {f}")
    if not findings:
        print("ok - every firmware dependency, patch and compiled-in asset is listed, and the inventory is current")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
