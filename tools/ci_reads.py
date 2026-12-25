#!/usr/bin/env python3
"""ci_reads.py — which repository files each gated build.yml job can read,
worked out from the workflow rather than remembered. @req CI-9

tools/ci_changes.py says which jobs a changed path could affect (its TABLE);
this module says which paths a job's steps can reach, so `ci_changes.py
check` can fail when the two disagree. Reach is a static, over-approximating
walk: the job's `run:`/`with:` text and the local actions it `uses:` name
files; every reached .py/.js/.mjs/.sh/.cmake is read for the files it names
(string constants, `Path(..) / "a" / "b"` chains, `os.path.join`, globs, and
imports of a repo module). Over-approximation is the safe direction - a file
reached by mistake only widens the set of jobs a change starts.

What it cannot see: a path assembled at run time from data (a manifest naming
a file, an environment variable), and anything a downloaded tool reads. Those
reads are a lower bound this check does not close; CI-9's `need` says so.

    python3 tools/ci_reads.py <job>      the reached files, one per line
"""
import ast
import atexit
import functools
import hashlib
import os
import sys
import re
import itertools
import fnmatch
import json
import subprocess
from collections import defaultdict
from pathlib import Path

import ci_workflow

WORKFLOW = ".github/workflows/build.yml"

TOK = re.compile(
    r"[A-Za-z0-9_@.\-]+(?:/[A-Za-z0-9_@.\-*]+)+/?"
    r"|[A-Za-z0-9_\-]+\.(?:py|js|mjs|sh|json|yml|yaml|txt|cmake|c|h)(?![A-Za-z0-9_])")
CODE = (".py", ".js", ".mjs", ".sh", ".cmake")

# Files whose reads were settled by reading them, not by scanning their
# strings: what they name is what they read, nothing more.
DECLARED = {
    # `pins` scans every manifest, workflow and k8s/esp32-lab/bin/* for a second copy of the
    # toolchain pin (tools/idfcheck.py PIN_*). Only validate, which no flag gates, runs `pins`; a gated job runs `check`,
    # which reads the record alone.
    "tools/idfcheck.py": ("k8s/esp32-lab/idf-image.yml",),
    # The CI-9 stop reads /proc and the jobs API; the script names it marks spare are markers, not reads.
    "tools/ci_stop_watch.py": (),
    # A hint in an error message names idfcheck; the suite never runs it.
    "panel/test/lvglcmp/suite.py": (),
    # idfcheck scans it for the pin as text; no gated job runs it, so its template paths are no job's reads.
    "k8s/esp32-lab/bin/portable-lab.py": (),
    # build.yml names it and ci_when reads build.yml as text, so every gated job would reach its band and probe documents; only the os-e2e step runs it (its ci_when paths).
    "lumilang/test_full_colour.py": (),
    "lumilang/full_colour_golden.json": (),
    # It hashes the probe's inputs as bytes and runs none of them, so what those inputs name is no read of the probe job.
    "tools/probe_version.py": ("tools/firstflash.py",),
    # A step's gate: the workflow, and the reads localgate_scope traced (patterns, which it opens nothing for).
    "tools/ci_when.py": (".github/workflows/build.yml", "tools/localgate_scope.py"),
    "tools/localgate_scope.py": (),
    # A step's reuse of an earlier pass (CI-61): what it imports; its strings are step names, patterns and the steps it writes.
    "tools/ci_verdict.py": ("tools/localgate_scope.py", "tools/ci_workflow.py"),
    ".github/actions/verdict-look-up/action.yml": ("tools/ci_verdict.py",),
    ".github/actions/verdict-keep/action.yml": ("tools/ci_verdict.py",),
    # No CI job runs it; localgate_scope imports its step names, and the paths it names are what a lab trace runs.
    "tools/ci_trace.py": ("tools/ci_workflow.py",),
    # The dependency manifest (SEC-6): no build opens it; the files it names are depinventory's.
    "dependencies.yml": (),
    # Its long strings are the pages it writes; these are the files it opens.
    "tools/mksite.py": ("plugin/targets.json", "plugin/plugins/mqtt-link/include/mqtt_link_keep.h",
                        "boards/*.yml", "tools/deps/*.json"),
}

# Files a suite only scans as text (test_boundaries.py counts board ids in it): their imports and path strings are not reads.
TEXT_ONLY = ("tools/ci_changes.py",)

# Reads a job makes through a variable the scan cannot follow, found in the workflow.
ALSO_READS = {
    # `wasmsim.py ram` checks its heap figures against the lvglcmp record.
    "os-e2e": ("panel/test/lvglcmp/baseline.json", "tools/os-e2e-reads.json", "tools/localgate_scope.py"),
    "os-e2e-web": ("panel/test/lvglcmp/baseline.json", "tools/os-e2e-reads.json", "tools/localgate_scope.py"),
}

# Imports made inside a function no gated job calls: mqtt_recorder's own selftest is run by hand alone.
NOT_IMPORTED = {"panel/test/mqtt_recorder.py": ("tools/otaflash.py",)}

# Files whose readers were settled by reading them: a chain of mentions through
# tests or messages that reaches them from another job (harness.py's error text
# names test_boundaries.py, an include dir sits under panel/test/) is not a read.
ONLY_READ_BY = {
    "panel/test/lvglcmp/baseline.json": ("lvglcmp", "os-e2e", "os-e2e-web"),
    ".github/ci-requirements.txt": ("panel", "os-e2e", "os-e2e-web"),
    # lumilang/test_ha_look.py opens its compiled-screen fixtures; other jobs' lumilang/ scan only sees the name.
    "lumilang-ha": ("lvglcmp", "os-e2e", "os-e2e-web"),
    # ci_when imports it for --traced, which panel never passes.
    "tools/localgate_scope.py": ("os-e2e", "os-e2e-web", "android"),
    # The APK packs it and android/native's selftest draws it; lumilang/test_lumilangcheck.mjs (validate) names it; no image reads it.
    "android/app/assets/launcher.lumi.json": ("android", "lvglcmp", "os-e2e", "os-e2e-web"),
}

# A bare file name that a toolchain or a build directory resolves, not the repo copy.
# The LSP fixture's library.json: a bare `library.json` names lumilang-tools' generated file, which is not in this tree.
BARE_NOT_READS = ("plugin/host/shim/", "research/lv-obj-poc/probe.c", "probe/test/host/idf/", "tools/lumilang-lsp/fixtures/lib/demo/library.json")

# A step that runs only after the job failed cannot change its verdict: not a read.
AFTER_FAILURE = ("failure()", "${{ failure() }}")

# Paths a data file names by provenance, never opens.
NOT_READS = (".claude/",)

# Where a job's own code can name a tool without the workflow doing so: the
# trees its steps build and test. A tool named anywhere under them (comments
# included - a mention is the cheap, safe over-approximation) is read by it.
FIRMWARE_TREES = ("panel/", "plugin/", "lumilang/")
HOMES = {
    "probe": ("probe/",),
    "panel": FIRMWARE_TREES,
    "panel-kernels": FIRMWARE_TREES,
    "os-e2e": FIRMWARE_TREES + ("docs/",),
    "os-e2e-web": FIRMWARE_TREES + ("docs/",),
    "lvglcmp": FIRMWARE_TREES,
    "android": FIRMWARE_TREES + ("android/",),
}


def _glob_matches(path, pattern):
    """`*` stays in one directory unless the pattern says `**`."""
    return fnmatch.fnmatchcase(path, pattern) and ("**" in pattern or path.count("/") == pattern.count("/"))


class Repo:
    def __init__(self, root="."):
        self.root = Path(root)
        self.texts = {}
        self.files = [f for f in self._git("ls-files") if f]
        self.fset = set(self.files)
        self.dirs = set()
        self.byname = {}
        for f in self.files:
            p = f
            while "/" in p:
                p = p.rsplit("/", 1)[0]
                self.dirs.add(p)
            self.byname.setdefault(os.path.basename(f), []).append(f)

    def resolve(self, tok, base=None):
        tok = tok.strip("/").removeprefix("./")
        if not tok or "{" in tok or "$" in tok:
            return set()
        out = set()
        cands = {tok}
        if base:
            cands.add(os.path.normpath(os.path.join(base, tok)))
        for c in cands:
            if "*" in c:
                out |= {f for f in self.files if _glob_matches(f, c)}
            elif c in self.fset:
                out.add(c)
            elif c in self.dirs:
                out.add(c + "/")
        if not out and "/" not in tok and len(self.byname.get(tok, [])) == 1 and not self.byname[tok][0].startswith(BARE_NOT_READS):
            out.add(self.byname[tok][0])
        return out

    def _git(self, *args):
        return subprocess.check_output(["git", "-C", str(self.root), *args], text=True).split("\n")

    def gitlinks(self):
        return [ln.split("\t", 1)[1] for ln in self._git("ls-files", "-s") if ln.startswith("160000")]

    def text(self, f):
        if f not in self.texts:
            p = self.root / f
            self.texts[f] = p.read_text(errors="replace") if p.is_file() else ""
        return self.texts[f]


def _no_comments(text):
    return re.sub(r"(?m)^[ \t]*#.*\n?", "", text)


def _const(node):
    return node.value if isinstance(node, ast.Constant) and isinstance(node.value, str) else None


def _chain(node):
    """`a / "b" / "c"` -> the runs of constants joined; a variable ends a run."""
    parts = []
    while isinstance(node, ast.BinOp) and isinstance(node.op, ast.Div):
        parts.append(_const(node.right))
        node = node.left
    parts.append(_const(node))
    runs = itertools.groupby(reversed(parts), key=lambda p: p is not None)
    return ["/".join(g) for known, g in runs if known]


def _docstrings(tree):
    doc = set()
    for n in ast.walk(tree):
        if isinstance(n, (ast.Module, ast.FunctionDef, ast.ClassDef, ast.AsyncFunctionDef)) and n.body:
            first = n.body[0]
            if isinstance(first, ast.Expr) and _const(first.value) is not None:
                doc.add(id(first.value))
    return doc


def _py_strings(text):
    try:
        module = ast.parse(text, mode="exec")
    except SyntaxError:
        return [text]
    doc = _docstrings(module)
    out = []
    for n in ast.walk(module):
        if isinstance(n, ast.Constant) and isinstance(n.value, str) and id(n) not in doc:
            out.append(n.value)
        elif isinstance(n, ast.BinOp) and isinstance(n.op, ast.Div):
            out += _chain(n)
        elif isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute) and n.func.attr == "join":
            if all(_const(a) is not None for a in n.args):
                out.append("/".join(a.value for a in n.args))
    return out


def _js_code(text):
    t = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    t = re.sub(r"(?m)^\s*//.*$", "", t)
    return re.sub(r"(?m)\s//\s.*$", "", t)


@functools.cache
def code_strings(repo, f):
    text = repo.text(f)
    if f.endswith(".py"):
        return _py_strings(text)
    if f.endswith((".js", ".mjs")):
        return [_js_code(text)]
    if f.endswith(CODE) or (f.startswith(".github/actions/") and f.endswith((".yml", ".yaml"))):
        return [_no_comments(text)]
    return []


def imports(repo, f):
    if not f.endswith(".py"):
        return set()
    text = repo.text(f)
    names = set()
    for m in re.finditer(r"^\s*import\s+([\w., ]+)", text, re.M):
        names |= {x.strip().split(".")[0] for x in m.group(1).split(",")}
    for m in re.finditer(r"^\s*from\s+([\w.]+)\s+import\s+(\([^)]*\)|[\w, ]+)", text, re.M):
        names |= {m.group(1).split(".")[0]} | {x.strip("() \t\r\n") for x in m.group(2).split(",")}
    return {mod for n in names for mod in repo.byname.get(n + ".py", [])}


def js_imports(repo, f):
    if not f.endswith((".js", ".mjs")):
        return set()
    base = os.path.dirname(f)
    out = set()
    for m in re.finditer(r"require\(['\"](\.[^'\"]+)['\"]\)|from ['\"](\.[^'\"]+)['\"]"
                         r"|import\(['\"](\.[^'\"]+)['\"]\)", repo.text(f)):
        t = m.group(1) or m.group(2) or m.group(3)
        for ext in ("", ".js", ".mjs"):
            out |= repo.resolve(t + ext, base)
    return out


def load_jobs(repo):
    return ci_workflow.parse(repo.text(WORKFLOW))["jobs"]


def entries(repo, job):
    found, texts = set(), [json.dumps(job.get("env", {}))]
    for step in ci_workflow.steps(job):
        if str(step.get("if", "")).strip() in AFTER_FAILURE:
            continue   # it runs once the job is already red, so it decides nothing a change could start the job for
        texts += [_no_comments(str(step.get(key, ""))) for key in ("run", "uses")]
        texts += [json.dumps(step.get(key, {})) for key in ("with", "env")]
        uses = step.get("uses", "")
        if uses.startswith("./"):
            found |= {path for path in repo.files if path.startswith(uses[2:] + "/")}
    for t in TOK.findall("\n".join(texts)):
        found |= repo.resolve(t)
    return found


def is_prose(f):
    """Prose no job reads: a .md, whose path a script may print but not open."""
    return f.endswith(".md")


@functools.cache
def live_text(repo, f):
    """What a file says outside its comments: strings only for python, the
    lines that are not comments for everything else."""
    if f.endswith(".py"):
        return "\n".join(code_strings(repo, f))
    t = repo.text(f)
    if f.endswith((".c", ".h", ".inc", ".cpp", ".hpp", ".js", ".mjs", ".ts", ".java", ".kt", ".gradle")):
        t = re.sub(r"/\*.*?\*/", "", t, flags=re.S)
        return re.sub(r"(?m)(^|\s)//.*$", "", t)
    if f.endswith((".json", ".xml")):
        return t
    return _no_comments(re.sub(r"(?m)\s#\s.*$", "", t))


# Words per file are the one slow part (20 s of 25), and a file's words depend on its path and bytes alone:
# kept between runs, keyed by both and by this file, rewritten with only what this run read. A cache that cannot be read or
# written is a slow run, never a different answer.
WORDS_CACHE = Path(os.environ.get("CI_READS_CACHE") or Path.home() / ".cache" / "ci_reads_words.json")
_fresh = {}
_CODE = hashlib.sha1(Path(__file__).read_bytes()).hexdigest()  # a changed scanner invalidates every entry


@functools.cache
def _cached_words():
    try:
        return json.loads(WORDS_CACHE.read_text())
    except (OSError, ValueError):
        return {}


def _save_words():
    try:
        WORDS_CACHE.parent.mkdir(parents=True, exist_ok=True)
        tmp = WORDS_CACHE.with_name(f"{WORDS_CACHE.name}.{os.getpid()}")
        tmp.write_text(json.dumps(_fresh))
        tmp.replace(WORDS_CACHE)
    except OSError:
        pass


@functools.cache
def word_set(repo, f):
    """The path-like words of a file's live text, normalised; every job scans the same files."""
    key = hashlib.sha1(f"{_CODE}\0{f}\0{repo.text(f)}".encode(errors="replace")).hexdigest()
    words = _cached_words().get(key)
    if words is None:
        words = sorted({re.sub(r"^(\.{1,2}/)+", "", tok.lstrip("/")).rstrip("./")
                        for tok in re.findall(r"[\w./@-]+", live_text(repo, f))})
        if not _fresh:
            atexit.register(_save_words)
    _fresh[key] = words
    return frozenset(words)


def mentions(repo, name, seen):
    """Files the trees `name` builds mention by path or unique file name."""
    homes = HOMES[name]
    want = {}
    for f in repo.files:
        if f in seen or f.startswith(homes) or is_prose(f):
            continue
        want[f] = f
        b = os.path.basename(f)
        if "." in b and len(repo.byname[b]) == 1 and not f.startswith(BARE_NOT_READS):
            want[b] = f
    out = {}
    for h in repo.files:
        if not h.startswith(homes) or is_prose(h) or DECLARED.get(h) == ():
            continue
        for t in word_set(repo, h) & want.keys():
            out.setdefault(want[t], "mentioned in " + h)
    return out


def _follow(repo, f, add):
    if f in TEXT_ONLY:
        return
    add((imports(repo, f) - set(NOT_IMPORTED.get(f, ()))) | js_imports(repo, f), f, "import by ")
    if f in DECLARED:
        add({x for g in DECLARED[f] for x in repo.resolve(g)}, f, "declared for ")
        return
    here = os.path.dirname(f)
    for s in code_strings(repo, f):
        add({x for t in TOK.findall(s) for x in repo.resolve(t, here)}, f, "named in ")


def _walk(repo, ent):
    """Follow what each reached file names. Returns (seen, why, named, pending):
    `pending` holds directories a script merely names, `named[d]` who named them."""
    why = {e: "workflow" for e in ent}
    seen, todo, named, pending = set(), list(ent), defaultdict(set), []

    def add(found, src, note):
        for x in found:
            named[x].add(src)
            if x not in seen:
                why.setdefault(x, note + src)
                todo.append(x)
    while todo:
        cur = todo.pop()
        if cur not in seen:
            seen.add(cur)
            if not cur.endswith("/"):
                _follow(repo, cur, add)
            elif why.get(cur) == "workflow":
                todo.extend(x for x in repo.files if x.startswith(cur))
            else:
                pending.append(cur)
    return seen, why, named, pending


def _data_dirs(repo, pending, named, why, seen):
    """A directory a script merely names is data it may read: its files count as
    read, but what THEY name is not followed. Decided after the walk, so it
    cannot depend on the order files were reached in."""
    for d in pending:
        deep = any(re.search(r"rglob|os\.walk|\*\*", repo.text(src)) for src in named[d])
        for x in repo.files:
            if x.startswith(d) and (deep or "/" not in x[len(d):]):
                why.setdefault(x, "in " + d)
                seen.add(x)


def _job_extras(repo, job, name, out):
    out.update(mentions(repo, name, set(out)))
    for g in ALSO_READS.get(name, ()):
        out.setdefault(g, "declared for " + name)
    if any(st.get("uses") == "./.github/actions/submodules" for st in job["steps"]):
        for g in repo.gitlinks() + [".gitmodules"]:
            out.setdefault(g, "submodule update")


def reach(repo, job, name=None):
    """{file: why} for one parsed job. `name` (its id in build.yml) turns on
    the mention scan and the submodule pointers."""
    seen, why, named, pending = _walk(repo, entries(repo, job))
    _data_dirs(repo, pending, named, why, seen)
    out = {f: why.get(f, "?") for f in seen if not f.endswith("/")}
    if name:
        _job_extras(repo, job, name, out)
    return {f: w for f, w in out.items()
            if not is_prose(f) and not f.startswith(NOT_READS)
            and (w == "workflow" or name in ONLY_READ_BY.get(f, (name,)))}


def main(argv):
    repo = Repo()
    jobs = load_jobs(repo)
    for f, w in sorted(reach(repo, jobs[argv[0]], argv[0]).items()):
        print(f, "<-", w)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
