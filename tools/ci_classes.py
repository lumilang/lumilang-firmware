#!/usr/bin/env python3
"""ci_classes.py - what kind of change a diff is, and the checks that kind needs. @req CI-9

ci_changes.py TABLE says which gated jobs READ a path; this is the policy on top of it: a pull
request runs the check groups of its change's class and nothing more, and the scheduled run
(every group, every example) catches what the narrowing leaves. A diff is the union of its
paths' classes. The shared roots, a path no rule names and an unreadable diff are `full`.

    python3 tools/ci_classes.py show BASE HEAD    the class, the reason and the groups of a diff
    python3 tools/ci_classes.py selftest          every class, and every way to fail closed
"""
import fnmatch
import re
import subprocess
import sys
from pathlib import Path

CLASSES = ("prose", "register", "document", "lumilang", "firmware", "tooling", "submodule")
GROUPS = ("lint", "host", "npm", "pack", "site", "lang", "doc", "theme", "schema", "bound", "reg", "ids",
          "cidog", "sub")
# `logic` and `validate` run their setup only when one of their groups does.
LOGIC = ("lint", "host", "npm", "pack", "site", "lang")
VALIDATE = ("doc", "theme", "schema", "bound", "reg", "ids", "cidog", "sub")

SHARED = (".github/workflows/build.yml", ".github/workflows-src/", ".github/ci-requirements.txt", ".github/actions/",
          "tools/ci_changes.py", "tools/ci_reads.py", "tools/ci_classes.py", "package.json",
          "package-lock.json", "ruff.toml", ".gitmodules")
FIRMWARE = ("panel/", "plugin/", "probe/", "android/", "mcp/", "netscout/", "plugin-labs/",
            "benchmarks/memory-", "benchmarks/fixtures/", "tools/memhistory.py",
            "lumilang/engine/", "lumilang/include/", "lumilang/ports/")   # the engine every image links, ahead of LUMILANG
LUMILANG = ("lumilang/", "tools/lumilang", "tools/websim/", "tools/wasmsim/", "docs/")
# A .md under these is part of what the tree builds or ships (lumilang/TOUCH.md feeds the simulator); elsewhere it is prose.
BUILD_TREES = ("probe/", "panel/", "lumilang/", "plugin/", "android/")
CODE = (".py", ".sh", ".js", ".mjs", ".c", ".h")  # a script under a prose tree is still run by a check (a skill's test)
PROSE = ("research/", "lessons/", ".claude/", ".codex/", ".agents/", "benchmarks/")
GUIDE = "DEVELOPING.md"   # its commands are run by the host group (LAB-30)
TOOLING = ("tools/", ".githooks/", ".github/", GUIDE)
# A file tools/depinventory.py reads a dependency from is not prose wherever it lies (SEC-6).
DEPENDENCY_FILE = re.compile(r"(^|/)(package(-lock)?\.json|idf_component\.yml|dependencies\.lock|[^/]*requirements[^/]*\.txt|"
                             r"[^/]*Dockerfile[^/]*|deps/[^/]+\.json)$")
IMAGES = (".png", ".jpg", ".jpeg", ".gif")   # pointercheck reads them (CI-36), so a prose-tree image runs the register checks
DOCUMENT = re.compile(r"^lumilang/examples/([^/]+)/")

# Gated jobs a class may start (ci_changes.TABLE still says which of them read the path); None: as TABLE.
JOBS = {"prose": frozenset(), "register": frozenset(), "document": frozenset(),
        "submodule": frozenset(), "lumilang": frozenset({"os_e2e", "lvglcmp"}),
        "firmware": None, "tooling": None}
# A pointer whose code a gated job runs (#3092).
POINTER_JOBS = {"lumilang-tools": frozenset({"os_e2e", "lvglcmp"}), "boards": None}   # boards: as TABLE says
# @req CI-52 - what a firmware build reads starts that build whatever its class: skipped, the change would reach flash unmeasured.
BUILD_INPUTS = {"tools/lumilangpack/": frozenset({"panel"}),   # screenpack.py and plugc.py pack the screens into the image with it
                "benchmarks/image-budget.json": frozenset({"panel"}),   # plugc.py refuses a set over its figures (PLG-109)
                "lumilang-tools": frozenset({"panel", "probe"}),   # firmware_headers.py generates headers from its setup_fields.json
                "boards": frozenset({"panel", "probe"})}   # boardgen and firmware_headers.py compile the board files into both
# `host` runs the pattern suite, whose lumilang/libdoc.py reads node_modules/.bin/lumilanglib: a class that runs host runs npm.
CLASS_GROUPS = {
    "prose": (), "register": ("reg", "ids"), "document": ("doc", "site", "npm", "reg"),
    "lumilang": ("lint", "npm", "pack", "site", "lang", "doc", "theme", "schema", "bound", "reg"),
    "firmware": ("lint", "host", "npm", "lang", "doc", "theme", "schema", "bound", "reg"),
    "tooling": ("lint", "host", "npm", "reg", "bound", "cidog"), "submodule": ("sub",),
}
# Every check here that imports or reads a pointer's tree; its own suites run in its own repository.
# lumilang-tools carries the probe golden records, so its pin runs the host group.
POINTER_GROUPS = {"lumilang-tools": ("host", "npm", "pack", "doc", "theme", "lang", "schema", "site", "reg"),
                  "lumilang-ha": ("reg",),
                  "lumilang-interfaces": ("reg", "ids"),  # the shared register and the register tools
                  "boards": CLASS_GROUPS["firmware"]}   # the board files: every firmware check reads them
# A tooling path that only one check reads, or one more check reads.
TOOLING_ONLY = (
    (GUIDE, ("host", "npm")),
    ("tools/keyword-baseline.json", ("doc",)),
    ("tools/practice-plugin-baseline.json", ("doc",)),
    ("tools/*-baseline.json", ("lint",)),
    ("tools/copy-baseline.txt", ("lint",)),
)
TOOLING_PLUS = (
    (("tools/reqidcheck.py", "tools/github_api.py", "tools/github_cache.py"), ("ids",)),   # the CI tools read GitHub through github_api
    (("tools/practice_ratchet.py",), ("doc",)),   # FMT-20: it judges the examples and the plugin documents
    (("tools/keywordcheck.py",), ("doc",)),   # FMT-22: it reads the examples and the lumilang-tools schema
    (("tools/kindkeys.py",), ("schema",)),   # test_lumilang.py reads its PENDING keys
    (("tools/test_board_import.py", "tools/boardgen.py", "tools/boardnvs.py"), ("npm",)),   # HW-41: imports by package name
    ((".github/workflows/*", ".github/ci-*", "tools/ci*", "tools/localgate*"), ("cidog",)),
)


def submodules(gitmodules="", read=None):
    """The paths .gitmodules names; none when it cannot be read, which makes nothing a pointer."""
    text = gitmodules or (read or (lambda: ""))()
    return set(re.findall(r"^\s*path\s*=\s*(\S+)", text, re.M))


def prose_note(path):
    """A .md outside the build trees, or an agent's CLAUDE.md or AGENTS.md anywhere: no check reads it as code."""
    return path.endswith(".md") and path != GUIDE and (not path.startswith(BUILD_TREES) or path.endswith(("CLAUDE.md", "AGENTS.md")))


def register_path(path):
    """The register, its entries and decisions, and the surface documents `surfacecheck` reads (a script there is code, SEC-29)."""
    surface = path.startswith("docs/security/") and not path.endswith(CODE)
    return path.startswith(("requirements/", "decisions/")) or path in ("requirements.yml", "dependencies.yml") or surface


def path_class(path, subs):
    """(class, groups-it-adds) for one path; class None when no rule names it."""
    if path in subs:
        return "submodule", ("sub",) + POINTER_GROUPS.get(path, ())
    if path in SHARED or path.startswith(SHARED):
        return None, ()
    if register_path(path):
        return "register", CLASS_GROUPS["register"]
    if DOCUMENT.match(path):
        return "document", CLASS_GROUPS["document"]
    if prose_note(path):
        return "prose", CLASS_GROUPS["prose"]
    if path.startswith(FIRMWARE):
        return "firmware", CLASS_GROUPS["firmware"]
    if path.startswith(LUMILANG):
        return "lumilang", CLASS_GROUPS["lumilang"]
    if path.startswith(PROSE):
        if path.endswith(IMAGES):
            return "register", CLASS_GROUPS["register"]
        if path.endswith(CODE) or DEPENDENCY_FILE.search(path):
            return "tooling", _tooling_groups(path)
        return "prose", CLASS_GROUPS["prose"]
    if path.startswith(TOOLING):
        return "tooling", _tooling_groups(path)
    return None, ()


def _tooling_groups(path):
    for pat, groups in TOOLING_ONLY:
        if fnmatch.fnmatchcase(path, pat):
            return groups
    extra = ()
    for pats, groups in TOOLING_PLUS:
        if any(fnmatch.fnmatchcase(path, p) for p in pats):
            extra += groups
    return tuple(dict.fromkeys(CLASS_GROUPS["tooling"] + extra))


def full(reason):
    return {"class": "full", "reason": reason, "groups": set(GROUPS), "jobs": None}


def scope(paths, costs_changed=False, subs=frozenset()):
    """{class, reason, groups, jobs} for a diff. jobs: per-path class allowance."""
    classes, groups, jobs = {}, set(), []
    for p in paths:
        cls, add = path_class(p, subs)
        if cls == "register" and p == "requirements.yml" and costs_changed:
            cls, add = "firmware", CLASS_GROUPS["firmware"]
        if cls is None:
            return full("%s is a shared root or no rule names it" % p)
        classes.setdefault(cls, p)
        groups |= set(add)
        allowed = POINTER_JOBS.get(p, JOBS[cls]) if cls == "submodule" else JOBS[cls]
        reading = next((builds for prefix, builds in BUILD_INPUTS.items() if p.startswith(prefix)), frozenset())
        jobs.append((p, None if allowed is None else allowed | reading))
    names = [c for c in CLASSES if c in classes]
    reason = ("; ".join("%s: %s" % (c, classes[c]) for c in names) or "no file changed")
    return {"class": "+".join(names) or "none", "reason": reason, "groups": groups, "jobs": jobs}


def outputs(sc):
    """KEY=value lines for $GITHUB_OUTPUT: class, reason, one g_ flag per group, g_logic, g_validate."""
    g = sc["groups"]
    out = {"class": sc["class"], "reason": sc["reason"].replace("\n", " "),
           "g_logic": bool(g & set(LOGIC)), "g_validate": bool(g & set(VALIDATE))}
    out.update({"g_" + n: n in g for n in GROUPS})
    return {k: str(v).lower() if isinstance(v, bool) else v for k, v in out.items()}


def apply_jobs(sc, run, consumers):
    """`run` {job: bool} from TABLE, narrowed by the class of each path: a job starts when some
    path both reads it (TABLE) and belongs to a class allowed to start it."""
    if sc["jobs"] is None:
        return run
    hit = set()
    for path, allowed in sc["jobs"]:
        readers = consumers(path)
        if readers is None:
            return run
        hit |= readers if allowed is None else readers & allowed
    return {j: v and j in hit for j, v in run.items()}


def _git(*args):
    r = subprocess.run(["git", *args], capture_output=True, text=True)
    return r.stdout if r.returncode == 0 else ""


def cmd_show(base, head):
    paths = [p for p in _git("diff", "--name-only", "--no-renames", "%s...%s" % (base, head)).splitlines() if p]
    sc = scope(paths, subs=submodules(read=lambda: _git("show", head + ":.gitmodules")))
    print("class=%s\nreason=%s\ngroups=%s" % (sc["class"], sc["reason"], " ".join(sorted(sc["groups"]))))
    return 0


def _cases():
    yield "prose alone runs no group", ["research/a.md", "README.md", ".claude/x", "mcp/README.md"], "prose", set()
    yield "the guide whose commands CI runs starts the host group", ["DEVELOPING.md"], "tooling", {"host", "npm"}
    yield "a .md in a build tree keeps its class", ["lumilang/TOUCH.md"], "lumilang", set(CLASS_GROUPS["lumilang"])
    yield "an agent's CLAUDE.md in a build tree is prose", ["probe/CLAUDE.md", "panel/CLAUDE.md"], "prose", set()
    yield "an image in a prose tree runs the register checks", ["research/a-shots/a.png"], "register", {"reg", "ids"}
    yield "a requirement runs the register checks", ["requirements/CI-9.md"], "register", {"reg", "ids"}
    yield "a surface document runs the register checks", ["docs/security/README.md"], "register", {"reg", "ids"}
    yield "a surface reproducer is lumilang code, run by the OS job", ["docs/security/repros/SURF-33/repro_navbar.c"], "lumilang", \
        set(CLASS_GROUPS["lumilang"])
    yield "a decision runs the register checks", ["decisions/DEC-1.md"], "register", {"reg", "ids"}
    yield "a document runs its own checks and the site", ["lumilang/examples/thermostat/thermostat.lumi.json"], \
        "document", {"doc", "site", "npm", "reg"}
    yield "a shared example script is lumilang code", ["lumilang/examples/check_examples.py"], "lumilang", \
        set(CLASS_GROUPS["lumilang"])
    yield "a shared example helper is lumilang code", ["lumilang/examples/_common.py"], "lumilang", set(CLASS_GROUPS["lumilang"])
    yield "a skill's test script is tooling, not prose", [".claude/skills/profiling/test_example.py"], "tooling", \
        set(CLASS_GROUPS["tooling"])
    yield "the dependency manifest runs the register checks", ["dependencies.yml"], "register", {"reg", "ids"}
    yield "a dependency file in a prose tree is not prose", ["benchmarks/x/requirements.txt"], "tooling", \
        set(CLASS_GROUPS["tooling"])
    yield "lumilang code runs the host groups", ["lumilang/test_lumilang.py"], "lumilang", set(CLASS_GROUPS["lumilang"])
    yield "the engine is firmware", ["lumilang/engine/lumilang.c"], "firmware", set(CLASS_GROUPS["firmware"])
    yield "a panel change is firmware", ["panel/main/ui.c"], "firmware", set(CLASS_GROUPS["firmware"])
    yield "a hook is tooling", [".githooks/pre-push"], "tooling", set(CLASS_GROUPS["tooling"])
    yield "a baseline runs the ratchet it feeds", ["tools/copy-baseline.txt"], "tooling", {"lint"}
    yield "the HA pointer runs the pin check and the trace of its markers", ["lumilang-ha"], "submodule", \
        {"sub", "reg"}
    yield "the lumilang-tools pointer adds every check here that reads its packages", ["lumilang-tools"], "submodule", \
        {"sub", "host", "npm", "pack", "doc", "theme", "lang", "schema", "site", "reg"}
    yield "the boards pointer runs every firmware group", ["boards"], "submodule", {"sub", *CLASS_GROUPS["firmware"]}
    yield "two classes are the union", ["research/a.md", "requirements/CI-9.md"], "prose+register", {"reg", "ids"}
    for p in ("tools/ci_changes.py", ".github/workflows/build.yml", "weird.txt", "package.json"):
        yield "%s fails closed" % p, [p, "research/a.md"], "full", set(GROUPS)


def _jobs_problems():
    run = {"panel": True, "os_e2e": True, "lvglcmp": True, "android": True}
    reads = lambda _p: frozenset(run)  # noqa: E731
    out, host = [], {**dict.fromkeys(run, False), "os_e2e": True, "lvglcmp": True}
    if apply_jobs(scope(["lumilang/test_lumilang.py"]), run, reads) != host:
        out.append("lumilang code starts the host jobs, not the firmware builds")
    pointers = {"lumilang-tools", "lumilang-ha"}
    for path in ("research/a.md", "lumilang-ha", "requirements/CI-9.md", "lumilang/examples/a/a.lumi.json"):
        if any(apply_jobs(scope([path], subs=pointers), run, reads).values()):
            out.append("%s starts a gated job" % path)
    if apply_jobs(scope(["lumilang-tools"], subs=pointers), run, reads) != {**host, "panel": True}:
        out.append("a lumilang-tools pointer starts the panel build, which reads it, beside the host renderer and lvglcmp")
    if not all(apply_jobs(scope(["boards"], subs=pointers | {"boards"}), run, reads)[job] for job in run):
        out.append("a boards pointer starts every job TABLE gives the board files")
    for path in BUILD_INPUTS:
        if not apply_jobs(scope([path + "x.py" if path.endswith("/") else path], subs=pointers | {"boards"}), run, reads)["panel"]:
            out.append("%s, which the image build reads, does not start it" % path)
    if apply_jobs(full("x"), run, lambda _p: frozenset()) != run:
        out.append("a full run starts what TABLE starts")
    if scope(["requirements.yml"], costs_changed=True)["class"] != "firmware":
        out.append("a costs: change is firmware")
    return out


# @req CI-50
def _npm_problems():
    """Every group set a path can get that runs `host` also runs `npm`."""
    sets = [*CLASS_GROUPS.items(), *POINTER_GROUPS.items(), *TOOLING_ONLY]
    return [f"{name} runs host and not npm" for name, groups in sets if "host" in groups and "npm" not in groups]


def _workflow_problems():
    """#1619: a lumilang-tools pin bump runs lumilanggen's staleness check in a cheap job; os-e2e skips it."""
    import ci_workflow
    jobs = ci_workflow.load(Path(__file__).resolve().parent.parent)["jobs"]
    conditions = [str(step.get("if", "")) for job in ("logic", "validate") for step in ci_workflow.steps(jobs[job])
                  if "tools/lumilanggen.py --check" in str(step.get("run", ""))]
    if not any("g_%s " % group in condition for condition in conditions for group in path_class("lumilang-tools", {"lumilang-tools"})[1]):
        return ["a lumilang-tools pointer runs lumilanggen --check in no logic or validate step"]
    return []


def _examples_problems():
    """CI-12: which examples a lumilang change regenerates on a pull request (check_examples.py decides)."""
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "lumilang" / "examples"))
    import check_examples as ce
    out = []
    if ce.everything_moved(["lumilang/examples/_common.py", "lumilang/examples/pages/generate.py"]):
        out.append("a shared example helper regenerates every example, not the representative ones and its own")
    for p in ("lumilang/lib/ha/ha.json", "lumilang/theme.py", "lumilang-tools/packages/lumilangcheck/cli.js"):
        if not ce.everything_moved([p]):
            out.append("%s regenerates only the representative examples" % p)
    # 2026-10-05: each of these took all 90 examples through the OS job's render checks (813 s against 444 s)
    for p in ("lumilang/pixelrun.py", "tools/lumilangcaps.py", "tools/lumilang-lsp/fixtures/expr-names.lumi.json"):
        if ce.everything_moved([p]):
            out.append("%s, read by no example's check, regenerates every example" % p)
    root = Path(__file__).resolve().parent.parent
    for gen in sorted(g for g in (root / "lumilang" / "examples").rglob("*.py") if not g.name.startswith("test_")):
        for mod in set(re.findall(r"^\s*(?:from|import)\s+(\w+)", gen.read_text(), re.M)):
            p = "lumilang/%s.py" % mod
            if (root / p).is_file() and not ce.everything_moved([p]):
                out.append("%s imports %s, and a change to it regenerates only the representative examples: "
                           "add it to check_examples.SHARED" % (gen.relative_to(root), p))
    return out


def selftest():
    subs = {"lumilang-tools", "lumilang-ha", "boards"}
    bad = []
    for label, paths, cls, groups in _cases():
        sc = scope(paths, subs=subs)
        ok = (sc["class"], sc["groups"]) == (cls, groups)
        print(("ok   " if ok else "FAIL ") + label)
        if not ok:
            bad.append("%s: got %s %s" % (label, sc["class"], sorted(sc["groups"])))
    bad += _jobs_problems() + _workflow_problems() + _npm_problems() + _examples_problems()
    print("\n".join("FAIL " + b for b in bad) or "ci_classes selftest: ok")
    return 1 if bad else 0


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["selftest"]:
        sys.exit(selftest())
    if a[:1] == ["show"] and len(a) == 3:
        sys.exit(cmd_show(a[1], a[2]))
    print(__doc__)
    sys.exit(0 if a[:1] in (["--help"], ["-h"]) else 2)
