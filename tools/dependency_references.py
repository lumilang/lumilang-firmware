"""dependency_references - every external thing the tracked tree names, read offline. @req SEC-6

A reference is a "kind name" key (`idf-component lvgl/lvgl`, `npm vite`, `image debian`) with the versions its native
file declares and the files that name it; tools/depinventory.py holds each against dependencies.yml. `git grep` picks
the files worth opening. research/, requirements/, decisions/ and lessons/ (prose, frozen experiments) are not read.
A new way of naming a dependency gets a reader here and a case in `depinventory.py selftest`.
"""
import ast
import json
import os
import posixpath
import re
import shlex
import subprocess
import sys
import urllib.parse
from pathlib import PurePosixPath

import yaml

SKIPPED_TREES = ("research/", "requirements/", "decisions/", "lessons/")
# Manifests of ecosystems nothing here reads: one appearing is a finding, not a silent gap.
UNREAD = re.compile(r"(^|/)(go\.mod|Cargo\.toml|pyproject\.toml|setup\.py|setup\.cfg|Pipfile|poetry\.lock|uv\.lock|"
                    r"environment\.yml|yarn\.lock|pnpm-lock\.yaml|bun\.lockb?|deno\.jsonc?|build\.gradle(\.kts)?|"
                    r"settings\.gradle(\.kts)?|pom\.xml|Gemfile|composer\.json|pubspec\.yaml|conanfile\.(txt|py)|"
                    r"conda\.ya?ml|vcpkg\.json|platformio\.ini|Podfile|Package\.swift|[^/]+\.csproj|flake\.nix|"
                    r"WORKSPACE|MODULE\.bazel|\.pre-commit-config\.yaml)$")
REQUIREMENTS_FILE = re.compile(r"(^|/)[^/]*requirements[^/]*\.txt$")
# The checks' own selftests name made-up addresses and copy markers.
SELF_TESTS = ("tools/depinventory.py", "tools/dependency_references.py")
# Files under .github/ that describe checks in prose and run nothing.
NOT_RUN = (".github/ci-checks.yml", ".github/ci-baseline.json")
RUNNING_TREES = (".github/", "k8s/", "plugin-labs/")

INSTALLERS = (("python", re.compile(r"\bpip3?\s+(?:--\S+\s+)*install\b")),
              ("apt", re.compile(r"\b(?:apt-get|apt)\s+(?:(?:-o\s+\S+|-\S+|\$\{?\w+\}?)\s+)*install\b|\bci_apt\.sh\b")),
              ("apk", re.compile(r"\bapk\s+(?:-\S+\s+)*add\b")),
              ("npm", re.compile(r"\bnpm\s+(?:install|i|add)\b|\bnpx\b")))
PACKAGE_WORD = {"python": re.compile(r"^([A-Za-z][A-Za-z0-9._-]+)(?:\[[^\]]*\])?((?:==|>=|<=|~=|!=|<|>).*)?$"),
                "apt": re.compile(r"^([a-z][a-z0-9.+-]+)(=\S+)?$"), "apk": re.compile(r"^([a-z][a-z0-9.+-]+)(=\S+)?$"),
                "npm": re.compile(r"^((?:@[a-z0-9][\w.-]*/)?[a-z][\w.-]+)(?:@(\S*))?$")}
VALUE_OPTIONS = {"python": {"-r", "--requirement", "-c", "--constraint", "-t", "--target", "--prefix", "-i",
                            "--index-url", "--find-links", "-f", "--root"},
                 "apt": {"-o", "-t"}, "apk": {"-X", "--repository", "-t", "--virtual"}, "npm": {"--prefix"}}
SHELL_OPERATORS = re.compile(r"^[();<>|&{}]+$|^(then|fi|do|done)$")
PACKAGE_VARIABLE = re.compile(r"\b\w*(?:PKGS|PACKAGES)=[\"']([^\"'$]+)[\"']")
PROSE_LINE = re.compile(r"^\s*(-\s+)?(name|description|catches|evidence|usage):|^\s*(echo|printf)\b")

USES = re.compile(r"^\s*(?:-\s+)?uses:\s*[\"']?([^\s\"'#]+)")
IMAGE = re.compile(r"^\s*(?:-\s+)?(?:image|container):[ \t]*[\"']?([^\s\"'#]+)", re.M)
FROM = re.compile(r"^FROM\s+(?:--\S+\s+)*(\S+)(?:\s+AS\s+(\S+))?", re.M | re.I)
# The image a Dockerfile asks to be built by: Docker honours the line only among the directives at the head.
FRONTEND = re.compile(r"\A(?:#[ \t]*\w+[ \t]*=.*\n)*?#[ \t]*syntax[ \t]*=[ \t]*(\S+)")
IMAGE_RUN = re.compile(r"\bdocker\s+pull\s+([a-z][\w./:@-]+)")
# The words of an installer or a git fetch, for `git grep`: only a Python file holding one is parsed.
MAY_RUN = (r"(^|[^A-Za-z0-9_])(apt-get|apt|apk|pip3?|npm|npx|clone|ls-remote)([^A-Za-z0-9_]|$)|"
           r"[\"']fetch[\"']")
INSTALLER_WORDS = ("apt-get", "apt", "apk", "pip", "pip3", "npm", "npx")
GIT_FETCHES = {"clone", "fetch", "ls-remote"}
SHELL_CALLS = ("subprocess.run", "subprocess.call", "subprocess.check_call", "subprocess.check_output",
               "subprocess.Popen", "os.system")

URL = re.compile(r"https?://[^\s\"'<>()\\`|\[\]]+")
FETCHING = re.compile(
    r"\b(curl|wget|git\s+(clone|fetch|ls-remote)|urlretrieve)\b|<script[^>]+\bsrc=|<link[^>]+\bhref=|"
    r"\bfrom\s+[\"']https?:|\bimport\(\s*[\"']https?:|\"imports\"|^\s*ADD\s+https?:|\b\w*(URL|REPO)=|"
    r"FetchContent|file\(DOWNLOAD|GIT_REPOSITORY|/releases/download/|@import\s|\burl\(\s*[\"']?https?:|"
    r"[\"']:\s*[\"']https?://[^\s\"']+\.m?js[\"']|"   # an import map's entry
    r"https?://[^\s\"']+\.(tar\.\w+|tgz|zip|xz|deb|jar|wasm|whl|woff2?|ttf)\b")
# The same words for `git grep`, so only a file that may fetch is opened.
MAY_FETCH = (r"curl|wget|git +(clone|fetch|ls-remote)|urlretrieve|<script|<link|from +[\"']https|import\([\"']https|"
             r"\"imports\"|ADD +https|(URL|REPO)=|FetchContent|DOWNLOAD|GIT_REPOSITORY|releases/download|@import|url\(|"
             r"[\"']: *[\"']https?://|https?://[^ ]+\.(tar\.|tgz|zip|xz|deb|jar|wasm|whl|woff|ttf)")
LOCAL_HOST = re.compile(r"(^|\.)(invalid|example|local|localhost|internal|svc|test)$|^(127|10|192|169|0)\.|"
                        r"(^|\.)example\.(com|org|net)$")
DOWNLOAD_GLOBS = ("*.sh", "*.frag", "*.part", "*.yml", "*.yaml", "*.py", "*.js", "*.mjs", "*.cjs", "*.ts", "*.html",
                  "*.css", "*.jsx", "*.tsx",
                  "*.cmake", "*CMakeLists.txt", "*Dockerfile*", ".githooks/*", "*/bin/*")

# `from a.b import c` or `import a.b as c, d`, and nothing else on the line: prose that starts with "from" is neither.
MODULE = r"[A-Za-z_][\w.]*(?:\s+as\s+\w+)?"
IMPORT_STATEMENT = re.compile(rf"^\s*(?:from\s+([A-Za-z_][\w.]*)\s+import\b|"
                              rf"import\s+({MODULE}(?:\s*,\s*{MODULE})*)\s*(?:[#;].*)?$)")
REQUIRES = re.compile(r"\b(?:PRIV_)?REQUIRES\b(.*?)(?=\b[A-Z_]{4,}\b|\))", re.S)
REQUIRES_VARIABLE = re.compile(r"\b(?:set|list)\s*\(\s*(?:APPEND\s+)?\w*(?:requires|reqs|REQUIRES|REQS)\b\s+([^)]*)\)")

COPIED = r"(Copied|Transcribed|Adapted|Ported|Taken) from (https?:|components/|esp-bsp|[A-Z][A-Za-z0-9_-]+'s )"
COPIED_GLOBS = ("*.c", "*.h", "*.inc", "*.cpp", "*.py", "*.js", "*.mjs", "*.java")
PROVENANCE = r"([A-Za-z0-9][A-Za-z0-9-]*/[A-Za-z0-9][A-Za-z0-9_.-]*)@([0-9a-f]{7,40})(?![0-9A-Za-z])"   # owner/repo@commit


class Unreadable(Exception):
    """The tree could not be read, so nothing is claimed about it."""


class References(dict):
    """{"kind name": {"versions": set, "files": set}}; `problems` are findings no manifest entry can answer.

    A use that names no version adds "", so a pin elsewhere does not hide it.
    """

    def __init__(self):
        super().__init__()
        self.problems = []

    def add(self, kind, name, file, version=""):
        entry = self.setdefault(f"{kind} {name}", {"versions": set(), "files": set()})
        entry["files"].add(file)
        entry["versions"].add(str(version or "").strip())


def distribution_name(name):
    """A Python distribution name as PyPI compares it."""
    return re.sub(r"[-_.]+", "-", name).lower()


def git(root, *arguments, accepted=(0,)):
    done = subprocess.run(["git", *arguments], cwd=root, capture_output=True, text=True, errors="replace")
    if done.returncode not in accepted:
        raise Unreadable(f"git {arguments[0]}: {done.stderr.strip()}")
    return done.stdout


def listed(root, *pathspec):
    """{path: (mode, object id)} of the files git tracks at root."""
    files = {}
    for record in git(root, "ls-files", "-s", "-z", "--", *pathspec).split("\0"):
        if record:
            facts, path = record.split("\t", 1)
            files[path] = tuple(facts.split()[:2])
    return files


def links(root, files):
    """(link, submodule, path inside it) of each tracked link into a checked-out submodule: the build reads through it."""
    gitlinks = [path for path, (mode, _) in files.items() if mode == "160000"]
    out = []
    for link, (mode, _) in files.items():
        if mode != "120000" or not (root / link).is_symlink():
            continue
        target = posixpath.normpath(posixpath.join(posixpath.dirname(link), os.readlink(root / link)))
        module = next((g for g in gitlinks if target.startswith(g + "/")), None)
        if module and (root / module / ".git").exists():
            out.append((link, module, target[len(module) + 1:]))
    return out


def tracked(root):
    """{path: (mode, object id)} of every tracked file outside the prose trees, links into submodules followed."""
    files = listed(root)
    for link, module, inside in links(root, files):
        files.update({link + path[len(inside):]: facts for path, facts in listed(root / module, inside).items()})
    files = {path: facts for path, facts in files.items() if not path.startswith(SKIPPED_TREES)}
    if not files:
        raise Unreadable(f"{root} tracks no file")
    return files


def grep(root, *arguments):
    """`git grep` output lines at root and through its links into submodules, each path as the build reads it."""
    lines = git(root, "grep", *arguments, accepted=(0, 1)).split("\0" if "-z" in arguments else "\n")
    for link, module, inside in links(root, listed(root)):
        found = git(root / module, "grep", *arguments, accepted=(0, 1)).split("\0" if "-z" in arguments else "\n")
        lines += [link + line[len(inside):] for line in found if line.startswith(inside + "/")]
    return [line for line in lines if line and not line.startswith(SKIPPED_TREES)]


def matching(root, pattern, globs):
    """The tracked files among `globs` holding `pattern`, so that only candidates are opened."""
    return grep(root, "-z", "-l", "-I", "-E", pattern, "--", *globs)


def read(root, path):
    try:
        return (root / path).read_text(errors="replace")
    except (FileNotFoundError, IsADirectoryError):
        return ""


def parsed(root, path, parser):
    try:
        return parser(read(root, path))
    except (ValueError, yaml.YAMLError) as error:
        raise Unreadable(f"{path}: {error}") from None


def basename(path):
    return path.rsplit("/", 1)[-1]


def component_references(root, files, found):
    for path in files:
        if basename(path) not in ("idf_component.yml", "dependencies.lock"):
            continue
        for name, requirement in ((parsed(root, path, yaml.safe_load) or {}).get("dependencies") or {}).items():
            requirement = requirement if isinstance(requirement, dict) else {"version": requirement}
            local = (requirement.get("source") or {}).get("type") in ("local", "idf") or "path" in requirement and "git" not in requirement
            if name != "idf" and not local:
                found.add("idf-component", name, path, requirement.get("version", ""))


def pin_references(root, files, found):
    """Every JSON file that pins a fetch (a `url` with a `commit` or a `sha256`); a deps/*.json must be one."""
    unread = {path for path in files if re.search(r"(^|/)deps/[^/]+\.json$", path)}
    for path in matching(root, '"url"[[:space:]]*:', ["*.json"]):
        try:
            pin = json.loads(read(root, path))
        except ValueError:
            continue   # not a pin: a pin that does not parse fails its fetch
        if isinstance(pin, dict) and isinstance(pin.get("url"), str) and ("commit" in pin or "sha256" in pin):
            found.add("pin", pin["url"], path, pin.get("commit") or pin.get("sha256"))
            unread.discard(path)
    found.problems += [f"{path}: not a pin: it needs `url` and `commit` or `sha256` (REG-7)" for path in sorted(unread)]


def submodule_references(root, files, found):
    """Each .gitmodules entry at its gitlink's commit, and a gitlink .gitmodules does not name."""
    unnamed = {path for path, (mode, _) in files.items() if mode == "160000"}
    for block in re.split(r"^\[submodule ", read(root, ".gitmodules"), flags=re.M)[1:]:
        path = re.search(r"^\s*path\s*=\s*(\S+)", block, re.M)
        url = re.search(r"^\s*url\s*=\s*(\S+)", block, re.M)
        if path and url:
            unnamed.discard(path.group(1))
            found.add("submodule", url.group(1), ".gitmodules", files.get(path.group(1), ("", ""))[1])
    for path in unnamed:
        found.add("submodule", path, path, files[path][1])


def locked_packages(root, path):
    """The `packages` of a package-lock.json, by their path under node_modules."""
    return parsed(root, path, json.loads).get("packages") or {}


def lockfile_references(root, path, found):
    """The lockfile itself, and each package it fetches from somewhere other than the npm registry."""
    found.add("npm-lockfile", path, path)
    for package in locked_packages(root, path).values():
        resolved = package.get("resolved", "")
        if "://" in resolved and not resolved.startswith("https://registry.npmjs.org/"):
            add_download(found, resolved, path)


def npm_references(root, files, found):
    for path in (path for path in files if basename(path) in ("package.json", "package-lock.json")):
        if basename(path) == "package-lock.json":
            lockfile_references(root, path, found)
            continue
        lock = path.removesuffix("package.json") + "package-lock.json"
        locked = locked_packages(root, lock) if lock in files else None
        manifest = parsed(root, path, json.loads)
        for section in ("dependencies", "devDependencies", "optionalDependencies", "peerDependencies"):
            for name, wanted in (manifest.get(section) or {}).items():
                if str(wanted).startswith(("file:", "workspace:", "link:")):
                    continue
                if locked is None:
                    found.problems.append(f"{path}: depends on {name} with no package-lock.json beside it")
                found.add("npm", name, path, (locked or {}).get(f"node_modules/{name}", {}).get("version") or wanted)


def requirement_references(root, files, found):
    for path in (path for path in files if REQUIREMENTS_FILE.search(path)):
        for line in read(root, path).splitlines():
            line = line.split(" #")[0].strip()
            if "://" in line and not line.startswith("#"):
                address = URL.search(line)
                add_download(found, address.group(0) if address else line, path)
                continue
            match = re.match(r"([A-Za-z][A-Za-z0-9._-]*)(\[[^\]]*\])?\s*([^;]*)", line)
            if match:
                found.add("python", distribution_name(match.group(1)), path, match.group(3).strip())


def import_candidates(root):
    """{path: top-level module names} of every line that reads like an absolute import."""
    candidates = {}
    for line in grep(root, "-n", "-I", "-E", r"^[[:space:]]*(import|from)[[:space:]]+[A-Za-z_]", "--", "*.py"):
        path, _, statement = line.split(":", 2)
        match = IMPORT_STATEMENT.match(statement)
        if match:
            names = match.group(1) or match.group(2)
            candidates.setdefault(path, set()).update(name.split()[0].split(".")[0] for name in names.split(","))
    return candidates


def imported_modules(text):
    """The top-level modules a Python source really imports; None when it does not parse."""
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return None
    modules = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            modules.update(alias.name.split(".")[0] for alias in node.names)
        elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module:
            modules.add(node.module.split(".")[0])
    return modules


def import_references(root, files, found):
    """Third-party imports: neither the standard library nor a module this tree holds."""
    sources = [PurePosixPath(path) for path in files if path.endswith(".py")]
    own = {source.stem for source in sources} | {source.parent.name for source in sources}
    for path, modules in sorted(import_candidates(root).items()):
        foreign = {module for module in modules - own if module not in sys.stdlib_module_names
                   and f"import {module}" not in found}
        if not foreign:
            continue   # a module is confirmed by parsing one file, not every file that imports it
        real = imported_modules(read(root, path))
        for module in foreign if real is None else foreign & real:
            found.add("import", module, path)


def logical_lines(text):
    """The lines a shell would read: comments dropped, backslash continuations joined."""
    joined, pending = [], ""
    for line in text.splitlines():
        if line.lstrip().startswith("#"):
            continue
        line = re.sub(r"\s#\s.*$", "", line).rstrip()
        if line.endswith("\\"):
            pending += line[:-1] + " "
            continue
        joined.append(pending + line)
        pending = ""
    return joined + [pending] if pending else joined


def shell_words(text):
    lexer = shlex.shlex(text, posix=True, punctuation_chars=True)
    lexer.whitespace_split = True
    try:
        return list(lexer)
    except ValueError:   # a quote the line does not close, as inside a quoted command
        return [word.strip("\"'") for word in text.split()]


def installed(kind, command, arguments):
    """(name, version) for each package an install command names; `npx` names only its first word."""
    skip = False
    for word in shell_words(arguments):
        if SHELL_OPERATORS.match(word) or command == "npx" and word == "--no-install":
            return
        if skip or word.startswith("-"):
            skip = not skip and word in VALUE_OPTIONS[kind]
            continue
        match = PACKAGE_WORD[kind].match(word)
        if match and not word.endswith((".txt", ".tgz")):
            yield match.group(1), match.group(2) or ""
        if command == "npx":
            return


def install_references(path, line, found):
    """The packages the install commands on one line name."""
    for kind, installer in INSTALLERS:
        for match in installer.finditer(line):
            if line[:match.start()].rstrip().endswith(("`", "[")):
                continue   # a command quoted in a usage text
            for name, version in installed(kind, match.group(0), line[match.end():]):
                found.add(kind, distribution_name(name) if kind == "python" else name, path, version)


def listed_references(path, text, found):
    """Packages a script keeps in a variable, which may run over several lines."""
    for listed in PACKAGE_VARIABLE.findall(text):
        for name in listed.split():
            if PACKAGE_WORD["apt"].match(name):
                found.add("apt", name, path)


def runs_commands(path):
    name = basename(path)
    if path in NOT_RUN:
        return False
    if name.endswith((".sh", ".frag", ".part")) or "Dockerfile" in name or path.startswith(".githooks/"):
        return True
    if "/bin/" in path and "." not in name:
        return True
    return name.endswith((".yml", ".yaml")) and path.startswith(RUNNING_TREES)


def image_reference(found, value, path):
    if value.startswith(("$", "{", "[")) or "__" in value or "${{" in value:
        return
    name, _, digest = value.partition("@")
    head, slash, tail = name.rpartition("/")
    tail, _, tag = tail.partition(":")
    found.add("image", head + slash + tail, path, digest or tag or "latest")


def image_references(path, text, found):
    if "Dockerfile" in basename(path):
        for value in FRONTEND.findall(text):
            image_reference(found, value, path)
        stages = {stage for _, stage in FROM.findall(text) if stage}
        for value, _ in FROM.findall(text):
            if value not in stages and value != "scratch":
                image_reference(found, value, path)
        return
    if path not in NOT_RUN and path.endswith((".yml", ".yaml", ".frag", ".part")):
        for value in IMAGE.findall(text):
            image_reference(found, value, path)


def command_references(root, files, found):
    """Installed packages, actions and images, from every file that runs commands or names a container."""
    manifests = set(matching(root, "^(apiVersion|services):", ["*.yml", "*.yaml"]))
    for path in files:
        runs = runs_commands(path)
        if not runs and path not in manifests:
            continue
        text = read(root, path)
        image_references(path, text, found)
        if not runs:
            continue
        lines = logical_lines(text)
        listed_references(path, "\n".join(lines), found)
        for line in lines:
            action = USES.match(line) if path.startswith(".github/") else None
            if action and action.group(1).startswith("docker://"):
                image_reference(found, action.group(1)[len("docker://"):], path)
            elif action and not action.group(1).startswith("./"):
                name, _, version = action.group(1).partition("@")
                found.add("action", "/".join(name.split("/")[:2]), path, version)
            if not PROSE_LINE.match(line):
                install_references(path, line, found)
                for value in IMAGE_RUN.findall(line):
                    image_reference(found, value, path)


def download_key(url):
    """`host/first/second` of a fetched address, cut before a version or a variable; None for a local one."""
    try:
        parts = urllib.parse.urlsplit(url.rstrip(".,;:}"))
        host = parts.hostname or ""
    except ValueError:
        return None
    if "." not in host or LOCAL_HOST.search(host) or re.search(r"[${}%]", parts.netloc):
        return None
    kept = [host]
    for segment in [segment for segment in parts.path.split("/") if segment][:2]:
        segment = segment[0] + segment[1:].split("@")[0]
        if re.search(r"[${}%*]|\d+\.\d+", segment):
            break
        kept.append(segment.removesuffix(".git"))
    return "/".join(kept)


def add_download(found, url, path):
    key = download_key(url)
    if key:
        found.add("download", key, path)


def download_references(root, files, found):
    for path in matching(root, MAY_FETCH, DOWNLOAD_GLOBS):
        name = basename(path)
        if path in NOT_RUN + SELF_TESTS or name.startswith("test") or "/fixtures/" in path:
            continue
        if name.endswith((".yml", ".yaml")) and not path.startswith(RUNNING_TREES):
            continue
        for line in logical_lines(read(root, path)) if runs_commands(path) else read(root, path).splitlines():
            if FETCHING.search(line) and "xmlns" not in line and not line.lstrip().startswith(("//", "#", "*")):
                for url in URL.findall(line):
                    add_download(found, url, path)


def shell_call(node):
    called = node.func
    return isinstance(called, ast.Attribute) and isinstance(called.value, ast.Name) \
        and f"{called.value.id}.{called.attr}" in SHELL_CALLS


def listed_command(node, elements):
    """An argument list as a command line; "" unless it starts with an installer, fetches with git or goes to a shell."""
    words = [word.value if isinstance(word, ast.Constant) and isinstance(word.value, str) else "$_" for word in elements]
    first = words[0] if words else ""
    if first == "git":   # a commit message or a log argument installs nothing
        return " ".join(words) if GIT_FETCHES.intersection(words) else ""
    return " ".join(words) if first in INSTALLER_WORDS or shell_call(node) else ""


def literal_command(node):
    """The command line a call hands a shell or an exec, as far as its literals spell it, or ""."""
    first = node.args[0] if node.args else None
    if isinstance(first, (ast.List, ast.Tuple)):
        return listed_command(node, first.elts)
    if not shell_call(node):
        return ""   # a string handed to anything else is a message, as in sys.exit("apt-get install ...")
    parts = first.values if isinstance(first, ast.JoinedStr) else [first]
    return "".join(str(part.value) if isinstance(part, ast.Constant) else "$_" for part in parts)


def python_command_references(root, files, found):
    """What a Python script installs or clones with a command it spells out."""
    for path in matching(root, MAY_RUN, ["*.py"]):
        if path in SELF_TESTS or basename(path).startswith("test") or "/test/" in f"/{path}":
            continue
        try:
            tree = ast.parse(read(root, path))
        except SyntaxError:
            continue   # a script that does not parse runs nothing
        for node in ast.walk(tree):
            command = literal_command(node) if isinstance(node, ast.Call) else ""
            for line in logical_lines(command):
                install_references(path, line, found)
            if command.startswith("git ") or FETCHING.search(command):
                for url in URL.findall(command):
                    add_download(found, url, path)


def requires_references(root, files, found):
    """ESP-IDF components a build requires that are neither this tree's own nor from the registry."""
    sources = [path for path in files if path.endswith(("CMakeLists.txt", ".cmake"))]
    directories = {PurePosixPath(path).parent.name for path in sources if path.endswith("CMakeLists.txt")}
    own = directories | {name.replace("-", "_") for name in directories}
    registry = {key.rsplit("/", 1)[-1] for key in found if key.startswith("idf-component ")}
    for path in sources:
        text = re.sub(r"#.*", "", read(root, path))
        for body in REQUIRES.findall(text) + REQUIRES_VARIABLE.findall(text):
            for word in (word.strip('"') for word in body.split()):
                if re.fullmatch(r"[a-z][a-z0-9_-]*", word) and word not in own \
                        and word.split("__")[-1] not in registry:
                    found.add("requires", word, path)


def copied_references(root, files, found):
    """Source that says it was copied, and manifests of ecosystems no reader here knows."""
    for path in matching(root, COPIED, COPIED_GLOBS):
        if path not in SELF_TESTS:
            found.add("copied", path, path)
    for path in matching(root, "@[0-9a-f]{7}", COPIED_GLOBS):
        if path not in SELF_TESTS:
            for repository, commit in re.findall(PROVENANCE, read(root, path)):
                found.add("copied", repository, path, commit)
    for path in files:
        if UNREAD.search(path) or basename(path) == "manifest.json" and '"requirements"' in read(root, path):
            found.problems.append(f"{path}: no reader in tools/dependency_references.py knows this manifest; "
                                  "teach it one or remove the file")


def references(root):
    """Every reference of the tracked tree at `root`; Unreadable when git or a manifest cannot be read."""
    files, found = tracked(root), References()
    for reader in (component_references, pin_references, submodule_references, npm_references, requirement_references,
                   import_references, command_references, python_command_references, download_references,
                   requires_references, copied_references):
        reader(root, files, found)
    return found
