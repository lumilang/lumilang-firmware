#!/usr/bin/env python3
"""dependency_freshness - every pinned third-party version against its latest release, and the lab image held to the firmware's.

    dependency_freshness.py list [--replay FILE] [--record FILE]   pinned | latest | behind, one row per dependency; asks upstream
    dependency_freshness.py check                                  offline: every version the lab image and the firmware both spell agrees
    dependency_freshness.py issue [--dry-run]                      the weekly run: `list`, then opens or updates the one issue it keeps

The references come from tools/dependency_references.py, the scanner depinventory checks the manifest with; the lab's
toolchain versions (Dockerfiles, seed fragments) from SPELLINGS below. Being behind upstream never fails a command: only
a disagreement does (a version two places must spell alike, or the tinylab's LVGL against the tag the firmware's pin
names, which the seed clones). Every upstream read goes through `Upstream.json`, so the tests replay
recorded answers offline (tools/testdata/dependency-freshness-upstream.json). GitHub through `gh api`, or the REST API with $GH_TOKEN where gh is missing.

Exit 0 agree, 1 a disagreement, 2 could not ask (no git tree).

@req REG-14
"""
import argparse
import json
import os
import re
import subprocess
import sys
import shutil
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import dependency_references as scan  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
ISSUE_TITLE = "Dependencies behind their latest release"
ISSUE_LABEL = "dependencies-behind"
FIRMWARE_LVGL = "panel/main/idf_component.yml"
SEED = "k8s/esp32-lab/seed-shared.frag"
SEED_RULE = "lvgl-rule=pin"   # the seed's cache marker once it clones the tag the pin names
LVGL_TAGS = "github-tags lvgl/lvgl"
LVGL_PIN = r'lvgl/lvgl:\s*"[~^=]*([0-9.]+)"'
# (group, upstream, file, pattern): a version a file spells. Spellings in one group must agree (lab image and firmware,
# or two images that share a cache); `upstream` says where its latest release is read.
SPELLINGS = [
    ("lvgl", LVGL_TAGS, FIRMWARE_LVGL, LVGL_PIN),
    ("lvgl", LVGL_TAGS, "panel/test/*/main/idf_component.yml", LVGL_PIN),
    ("lvgl", LVGL_TAGS, "panel/test/lvglcmp/chip/main/idf_component.yml", LVGL_PIN),
    ("lvgl", LVGL_TAGS, "lumilang/minimal/main/idf_component.yml", LVGL_PIN),
    ("lvgl", LVGL_TAGS, "lumilang-engine/host/deps/lvgl.json", r'releases/tag/v([0-9.]+)"'),
    ("esp-idf image", "github espressif/esp-idf", "k8s/esp32-lab/idf-image.yml", r"^base_image_ref:\s*\S+@(sha256:[0-9a-f]+)"),
    ("esp-idf image", "github espressif/esp-idf", "k8s/esp32-lab/Dockerfile.lab", r"^FROM\s+espressif/idf@(sha256:[0-9a-f]+)"),
    ("esp-idf", "github espressif/esp-idf", "k8s/esp32-lab/idf-image.yml", r"^base_image_tag:\s*\S+:v([0-9.]+)"),
    ("esp-idf plugin lab", "github espressif/esp-idf", "plugin-labs/Dockerfile", r"^ARG IDF_TAG=v([0-9.]+)"),
    ("node 22", "node 22", "k8s/esp32-lab/Dockerfile.lab", r"nodejs\.org/dist/v([0-9.]+)/"),
    ("node 22", "node 22", "k8s/esp32-lab/Dockerfile.tiny", r"nodejs\.org/dist/v([0-9.]+)/"),
    ("node 22", "node 22", "k8s/esp32-lab/seed-shared.frag", r"NODE_VER=v([0-9.]+)"),
    ("node 22", "node 22", "k8s/ci-runners/Dockerfile.ubuntu-runner", r"^ARG NODE22_VERSION=([0-9.]+)"),
    ("node runner", "node 24", "k8s/ci-runners/Dockerfile.ubuntu-runner", r"^ARG NODE_VERSION=v([0-9.]+)"),
    ("gh", "github cli/cli", "k8s/esp32-lab/Dockerfile.lab", r"^ARG GH_VERSION=([0-9.]+)"),
    ("gh", "github cli/cli", "k8s/esp32-lab/Dockerfile.tiny", r"^ARG GH_VERSION=([0-9.]+)"),
    ("ccache", "github ccache/ccache", "k8s/esp32-lab/Dockerfile.lab", r"^ARG CCACHE_VERSION=([0-9.]+)"),
    ("ccache", "github ccache/ccache", "k8s/ci-runners/Dockerfile.ubuntu-runner", r"^ARG CCACHE_VERSION=([0-9.]+)"),
    ("actions runner", "github actions/runner", "k8s/esp32-lab/Dockerfile.lab", r"^ARG RUNNER_VERSION=([0-9.]+)"),
    ("actions runner", "github actions/runner", "k8s/ci-runners/Dockerfile.ubuntu-runner", r"^ARG RUNNER_VERSION=([0-9.]+)"),
    ("kubectl", "github kubernetes/kubernetes", "k8s/esp32-lab/Dockerfile.lab", r"^ARG KUBECTL_VERSION=v([0-9.]+)"),
    ("chrome", "chrome", "docs/verify_edit.sh", r"^CHROME_VERSION=([0-9.]+)"),
    ("chrome", "chrome", "k8s/ci-runners/Dockerfile.ubuntu-runner", r"^ARG CHROME_VERSION=([0-9.]+)"),
    ("puppeteer-core", "npm puppeteer-core", "k8s/esp32-lab/seed-shared.frag", r"PUPPETEER=([0-9.]+)"),
    ("puppeteer-core", "npm puppeteer-core", "k8s/ci-runners/Dockerfile.ubuntu-runner", r"^ARG PUPPETEER_VERSION=([0-9.]+)"),
    ("pillow", "pypi pillow", "k8s/esp32-lab/seed-shared.frag", r"PILLOW=([0-9.]+)"),
    ("pillow", "pypi pillow", "k8s/ci-runners/Dockerfile.ubuntu-runner", r"(?i)pillow==([0-9.]+)"),
    ("wasi-sdk", "github WebAssembly/wasi-sdk", "k8s/esp32-lab/seed-tools.frag", r"^\s*V=([0-9.]+)"),
    ("binaryen", "github WebAssembly/binaryen", "k8s/esp32-lab/seed-tools.frag", r"^\s*BV=([0-9]+)"),
]
LEVELS = ("major", "minor", "patch")


class Answered(LookupError):
    """Upstream answered no (a 4xx such as 404): definite, so it is never retried."""


class Upstream:
    """Latest released versions; `json` is the only reader of the network, and a replay file stands in for it."""

    def __init__(self, replay=None, record=None):
        self.answers = json.loads(Path(replay).read_text()) if replay else None
        self.recorded, self.record = {}, record

    def json(self, address):
        if self.answers is not None:
            if address not in self.answers:
                raise LookupError(f"no recorded answer for {address}")
            return self.answers[address]
        for attempt in range(3):
            try:
                if address.startswith("gh:"):
                    answer = github(address[3:])
                else:
                    request = urllib.request.Request(address, headers={"User-Agent": "dependency_freshness"})
                    try:
                        with urllib.request.urlopen(request, timeout=60) as response:
                            answer = json.loads(response.read())
                    except urllib.error.HTTPError as error:
                        if error.code < 500:
                            raise Answered(f"{error.code} for {address}") from None
                        raise
                self.recorded[address] = answer
                return answer
            except Answered:
                raise
            except (OSError, ValueError, LookupError, subprocess.TimeoutExpired):
                if attempt == 2:
                    raise
                time.sleep(2 ** attempt * 5)

    def save(self):
        if self.record:
            Path(self.record).write_text(json.dumps(self.recorded, indent=1, sort_keys=True) + "\n")

    def latest(self, source):
        """The newest released version `source` ("<registry> <name>") names, as its upstream spells it."""
        registry, _, name = source.partition(" ")
        if registry == "idf-component":
            versions = self.json(f"https://components.espressif.com/api/components/{name}")["versions"]
            return newest(entry["version"] for entry in versions if not entry.get("yanked_at"))
        if registry == "npm":
            return self.json(f"https://registry.npmjs.org/{name}/latest")["version"]
        if registry == "pypi":
            return self.json(f"https://pypi.org/pypi/{name}/json")["info"]["version"]
        if registry == "github":
            return self.newest_release(name)
        if registry == "github-tags":
            return newest(self.tags(name))
        if registry == "node":
            # "node 22": the newest of that line, the one a line-pinned lab can move to; "node": the newest of all.
            line = numbers(name) if name else None
            return newest(entry["version"] for entry in self.json("https://nodejs.org/dist/index.json")
                          if not line or (numbers(entry["version"]) or ())[:1] == line)
        if registry == "chrome":
            answer = self.json("https://googlechromelabs.github.io/chrome-for-testing/last-known-good-versions.json")
            return answer["channels"]["Stable"]["version"]
        raise LookupError(f"no reader for {registry}")

    def newest_release(self, repository):
        """The highest released version, not GitHub's `releases/latest` (the newest made, which may be an older line)."""
        released = [release["tag_name"] for release in self.json(f"gh:repos/{repository}/releases?per_page=100")
                    if not release.get("prerelease") and not release.get("draft")]
        return newest(released)

    def tags(self, repository, prefix=""):
        """Every tag name of `repository` starting with `prefix`, all pages (LVGL has more than one)."""
        names, page = [], 1
        while True:
            answer = self.json(f"gh:repos/{repository}/git/matching-refs/tags/{prefix}?per_page=100&page={page}")
            names += [ref["ref"].removeprefix("refs/tags/") for ref in answer]
            if len(answer) < 100:
                return names
            page += 1

    def commits_behind(self, repository, commit, tag):
        answer = self.json(f"gh:repos/{repository}/compare/{commit}...{tag}")
        return answer["ahead_by"]


def github(path, data=None, method=None):
    """GitHub's REST API: through `gh api` where gh is installed, else with $GH_TOKEN (a CI runner has no gh)."""
    if shutil.which("gh"):
        command = ["gh", "api", path] + (["--method", method or "POST", "--input", "-"] if data is not None else [])
        result = subprocess.run(command, input=json.dumps(data) if data is not None else None,
                                capture_output=True, text=True, timeout=60)
        if result.returncode:
            said = result.stderr.strip().splitlines()[-1] if result.stderr.strip() else "gh api failed"
            raise (Answered if re.search(r"HTTP 4\d\d", result.stderr) else LookupError)(said)
        return json.loads(result.stdout or "null")
    headers = {"Accept": "application/vnd.github+json", "User-Agent": "dependency_freshness"}
    if os.environ.get("GH_TOKEN"):
        headers["Authorization"] = "token " + os.environ["GH_TOKEN"]
    request = urllib.request.Request("https://api.github.com/" + path, headers=headers, method=method,
                                     data=json.dumps(data).encode() if data is not None else None)
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            return json.loads(response.read() or b"null")
    except urllib.error.HTTPError as error:
        kind = Answered if error.code < 500 else LookupError
        raise kind(f"GitHub answered {error.code} for {path.split('?')[0]}") from None


def numbers(version):
    """(9, 6, 1) from "v9.6.1", "wasi-sdk-34" or "version_123"; None for a prerelease or a name with no number."""
    text = str(version).strip()
    if re.search(r"\d-?(alpha|beta|rc|dev|pre)|-(alpha|beta|rc)", text, re.I):
        return None
    found = re.search(r"(\d+(?:\.\d+)*)", text)
    return tuple(int(part) for part in found.group(1).split(".")) if found else None


def newest(versions):
    ranked = [(numbers(version), version) for version in versions]
    ranked = [pair for pair in ranked if pair[0] is not None]
    if not ranked:
        raise LookupError("no released version")
    return max(ranked)[1]


def behind(pinned, latest):
    """'major', 'minor', 'patch', 'equal' or 'ahead'; only the parts the pin spells are compared (v4 tracks 4.x)."""
    have, want = numbers(pinned), numbers(latest)
    if have is None or want is None:
        return "?"
    want = want[:max(len(have), 1)]
    have, want = have + (0,) * (len(want) - len(have)), want + (0,) * (len(have) - len(want))
    if have == want:
        return "equal"
    if have > want:
        return "ahead"
    first = next(index for index, (mine, theirs) in enumerate(zip(have, want)) if mine != theirs)
    return LEVELS[min(first, 2)]


def floating(pinned, level):
    """A caret or tilde range resolves to a newer release inside it: said so, and not counted as behind."""
    zero = (numbers(pinned) or (1,))[0] == 0   # ^0.6.9 is <0.7.0: a caret on 0.x takes patches only
    inside = {"^": ("patch",) if zero else ("minor", "patch"), "~": ("patch",)}.get(pinned[:1], ())
    return f"{level}, the range takes it" if level in inside else level


def spelled(root):
    """[(group, upstream, file, version)] for every spelling whose file the tree holds."""
    found = []
    for group, upstream, pattern_path, pattern in SPELLINGS:
        for path in sorted(root.glob(pattern_path)):
            if not path.is_file():
                continue
            for match in re.finditer(pattern, path.read_text(errors="replace"), re.M):
                found.append((group, upstream, str(path.relative_to(root)), match.group(1)))
    return found


def unmatched(root, notes):
    """SPELLINGS entries that read nothing: a renamed ARG or a moved pin would otherwise pass as agreeing (CI-14).

    An entry inside a submodule that is not checked out goes to `notes`: the run could not see it, which it says.
    """
    found = []
    for group, _, pattern_path, pattern in SPELLINGS:
        paths = [path for path in sorted(root.glob(pattern_path)) if path.is_file()]
        if any(re.search(pattern, path.read_text(errors="replace"), re.M) for path in paths):
            continue
        top = root / pattern_path.split("/")[0]
        if not paths and top.is_dir() and not any(top.iterdir()):
            notes.append(f"{group}: {pattern_path} is in {top.name}, which is not checked out; not compared")
        else:
            found.append(f"{group}: {pattern_path} no longer spells a version this tool can read; fix SPELLINGS")
    return found


def disagreements(root, upstream=None, lab_lvgl=None, notes=None):
    """Lines naming each group whose spellings differ, a seed that does not clone the tag the pin names, and the tinylab's
    LVGL when it is not the version the firmware's pin resolves to.

    lab_lvgl: the version the lab holds ($LVGL_DIR/library.json), None outside a lab. A range pin (~, ^) is resolved through
    `upstream`; a question it could not answer goes to `notes`, never into the disagreements.
    """
    groups, spellings_found = {}, spelled(root)
    for group, _, path, version in spellings_found:
        groups.setdefault(group, {}).setdefault(version, []).append(path)
    found = [f"{group}: " + "; ".join(f"{version} in {', '.join(paths)}" for version, paths in sorted(spellings.items()))
             for group, spellings in sorted(groups.items()) if len(spellings) > 1]
    seed = root / SEED
    if seed.is_file() and SEED_RULE not in seed.read_text():
        found.append(f"lvgl: {SEED} does not clone the tag the pin names (no `{SEED_RULE}` in its cache marker)")
    pin = firmware_lvgl_pin(root)
    if pin and lab_lvgl:
        expected = pinned_lvgl(upstream, pin, notes if notes is not None else [])
        if expected and numbers(lab_lvgl) != numbers(expected):
            found.append(f"lvgl: the tinylab holds {lab_lvgl.lstrip('v')}, {FIRMWARE_LVGL} pins {pin}"
                         f" ({expected.lstrip('v')}); the seed ({SEED}) did not take the pinned tag")
    return found


def firmware_lvgl_pin(root):
    """The firmware's LVGL pin as written, its range operator included; None when the manifest names none."""
    try:
        match = re.search(r'lvgl/lvgl:\s*"([^"]+)"', (root / FIRMWARE_LVGL).read_text())
    except OSError:
        return None
    return match.group(1) if match else None


def pinned_lvgl(upstream, pin, notes):
    """The tag `pin` resolves to, by the component manager's rule the seed shares: an exact pin is itself, ~X.Y.Z the
    newest vX.Y.*, ^X.Y.Z the newest vX.*; None, and a note, when a range cannot be resolved."""
    version = re.match(r"[~^=]*([0-9.]+)", pin)
    if not version:
        return None
    if pin[:1] not in "~^":
        return version.group(1)
    kept = version.group(1).split(".")[:2 if pin[0] == "~" else 1]
    try:
        if upstream is None:
            raise LookupError("no upstream to ask")
        return newest(upstream.tags("lvgl/lvgl", "v" + ".".join(kept) + "."))
    except (LookupError, OSError, ValueError, subprocess.SubprocessError) as error:
        notes.append(f"lvgl: the version {pin} resolves to could not be resolved ({error}); not compared")
        return None


def lab_lvgl_version():
    """The LVGL a lab mounts at $LVGL_DIR, or None outside a lab."""
    library = Path(os.environ.get("LVGL_DIR", "/nonexistent")) / "library.json"
    try:
        return json.loads(library.read_text())["version"]
    except (OSError, ValueError, KeyError):
        return None


def concrete(versions):
    """The versions of a reference that name one release: '==4.26.0' gives 4.26.0, '$PILLOW' and '' give nothing."""
    picked = []
    for version in sorted(versions):
        for part in version.split(","):
            part = part.strip().lstrip("=")
            if part and (part[0] in "0123456789v^~" or re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", part)):
                picked.append(part)
    return picked


def reference_source(key, version):
    """(upstream source, the version to compare) for a scanned reference, or None when no registry answers for it."""
    kind, _, name = key.partition(" ")
    if kind == "idf-component":
        return f"idf-component {name}", version.lstrip("=")
    if kind == "npm":
        return f"npm {name}", version
    if kind == "python":
        return f"pypi {name}", version
    if kind == "action" and not re.fullmatch(r"[0-9a-f]{40}", version):
        return f"github {name}", version
    if kind == "pin":
        component = re.search(r"components-file\.espressif\.com/components/([^/]+/[^/]+)/([0-9][^/]*)/", name)
        if component:
            return f"idf-component {component.group(1)}", component.group(2)
        tagged = re.search(r"github\.com/([^/]+/[^/]+?)(?:\.git)?/releases/(?:tag|download)/([^/\"]+)", name)
        if tagged:
            return f"github {tagged.group(1)}", tagged.group(2)
        packaged = re.search(r"registry\.npmjs\.org/((?:@[^/]+/)?[^/]+)/-/[^/]+-([0-9][^/]*?)\.tgz$", name)
        if packaged:
            return f"npm {packaged.group(1)}", packaged.group(2)
    return None


def commit_row(upstream, key, repository, commit):
    """A pin at a bare commit: how many commits the newest release, or the default branch without one, has beyond it."""
    try:
        try:
            target = upstream.newest_release(repository)
        except (LookupError, KeyError):
            target = "HEAD"
        count = upstream.commits_behind(repository, commit, target)
    except (LookupError, OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        return key, commit[:12], "?", f"unknown: {error}"
    return key, commit[:12], target, f"{count} commits" if count else "equal"


def pin_tag(root, path):
    """The release tag a pin file's `source` or `note` names, so a commit pin compares as a version."""
    try:
        pin = json.loads((root / path).read_text())
    except (OSError, ValueError):
        return None
    found = re.search(r"/releases/tag/([^\s/\"]+)", pin.get("source", "")) or re.match(r"(v\d+(?:\.\d+)+)", pin.get("note", ""))
    return found.group(1) if found else None


COMMIT = re.compile(r"[0-9a-f]{40}")
LOOKED_UP = ("idf-component", "npm", "python", "action", "pin")


def compared(key, version, latest):
    if isinstance(latest, LookupError):
        return key, version, "?", f"unknown: {latest}"
    return key, version, latest, floating(version, behind(version.lstrip("^~"), latest))


def reference_row(root, upstream, look, key, reference, version):
    """One row of a scanned reference at one of its versions."""
    kind, _, name = key.partition(" ")
    if version == "*":
        return key, "*", "-", "floats"
    github = re.search(r"github\.com/([^/]+/[^/.]+)", key) if kind == "pin" else None
    tag = pin_tag(root, sorted(reference["files"])[0]) if github else None
    if github and tag:
        return compared(key, tag, look(f"github {github.group(1)}"))
    if COMMIT.fullmatch(version) and (github or kind == "action"):
        return commit_row(upstream, key, github.group(1) if github else name, version)
    source = reference_source(key, version)
    if source is None:
        return key, version[:12], "-", "not looked up"
    return compared(key, source[1], look(source[0]))


def rows(root, upstream, references=None):
    """[(kind name, pinned, latest, behind)] for every pinned third-party version the tree carries."""
    references = scan.references(root) if references is None else references
    cache = {}

    def look(source):
        if source not in cache:
            try:
                cache[source] = upstream.latest(source)
            except (LookupError, OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
                cache[source] = LookupError(str(error) or type(error).__name__)
        return cache[source]

    table = [reference_row(root, upstream, look, key, reference, version)
             for key, reference in sorted(references.items()) if key.partition(" ")[0] in LOOKED_UP
             for version in concrete(reference["versions"]) or ["*" if key.startswith("idf-component ") else ""]]
    table += [compared(f"lab {group} ({path})", version, look(source))
              for group, source, path, version in spelled(root) if not version.startswith("sha256:")]
    return table


def render(table):
    width = max(len(row[0]) for row in table) if table else 10
    return "\n".join(f"{name:<{width}} | {pinned} | {latest} | {level}" for name, pinned, latest, level in table) + "\n"


def is_behind(level):
    return level in LEVELS or level.endswith("commits")


def issue_body(table, found):
    lines = [f"`python3 tools/dependency_freshness.py list` on {time.strftime('%Y-%m-%d')}: what is behind its latest release.",
             "A pin behind latest needs a dated reason next to it; an upgrade is its own PR with flash, RAM and pixel figures.",
             ""]
    if found:
        lines += ["**The lab image and the firmware disagree:**", *[f"- {line}" for line in found], ""]
    behind_rows = [row for row in table if is_behind(row[3])]
    lines += ["| dependency | pinned | latest | behind |", "|---|---|---|---|"]
    lines += [f"| {name} | {pinned} | {latest} | {level} |" for name, pinned, latest, level in behind_rows] or ["| none | | | |"]
    unknown = [row for row in table if row[3].startswith("unknown")]
    if unknown:
        lines += ["", "Not answered upstream: " + ", ".join(row[0] for row in unknown)]
    return "\n".join(lines) + "\n"


def file_issue(body, dry_run):
    """Edit the open issue labelled ISSUE_LABEL, else open one: one issue, its body the newest list."""
    if dry_run:
        print(body)
        return
    repository = os.environ.get("GITHUB_REPOSITORY", "lumilang/lumilang-firmware")
    listed = github(f"repos/{repository}/issues?state=open&labels={ISSUE_LABEL}")
    if listed:
        github(f"repos/{repository}/issues/{listed[0]['number']}", {"body": body}, "PATCH")
    else:
        github(f"repos/{repository}/issues", {"title": ISSUE_TITLE, "body": body, "labels": [ISSUE_LABEL]})


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    listing = commands.add_parser("list")
    listing.add_argument("--replay")
    listing.add_argument("--record")
    commands.add_parser("check")
    issue = commands.add_parser("issue")
    issue.add_argument("--dry-run", action="store_true")
    arguments = parser.parse_args(argv)
    try:
        notes = []
        if arguments.command == "check":
            found = unmatched(ROOT, notes) + disagreements(ROOT, lab_lvgl=lab_lvgl_version())
            print("\n".join(found + [f"NOTE {line}" for line in notes]) if found or notes else
                  f"lab and firmware agree: {len(spelled(ROOT))} spellings")
            return 1 if found else 0
        upstream = Upstream(getattr(arguments, "replay", None), getattr(arguments, "record", None))
        table = rows(ROOT, upstream)
        found = unmatched(ROOT, notes) + disagreements(ROOT, upstream, lab_lvgl_version(), notes)
        upstream.save()
    except scan.Unreadable as error:
        print(f"dependency_freshness: {error}", file=sys.stderr)
        return 2
    if arguments.command == "issue":
        file_issue(issue_body(table, found), arguments.dry_run)
    else:
        print(render(table), end="")
    for line in notes:
        print(f"NOTE {line}", file=sys.stderr)
    for line in found:
        print(f"DISAGREE {line}", file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
