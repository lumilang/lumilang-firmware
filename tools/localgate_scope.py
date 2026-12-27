#!/usr/bin/env python3
"""
localgate_scope - which gate steps a diff cannot affect, and which cases a step needs. @req PLAB-27

tools/localgate.py runs CI's `logic` and `validate` steps; this says, for a few of them, what they read.
A step whose reads a diff leaves alone is printed NOT AFFECTED with its group. The example steps cut
their own work from CI_BASE_SHA (check_examples.py --changed), which the gate sets. A step in no group, a
change to the gate itself (SELF), or a diff that cannot be read, runs the step exactly as build.yml
has it. In CI, `ci_when.py --traced` reads the OS and logic host steps from here (logic: tools/logic-reads.json),
and judges a build.yml edit by the step's own text and its job's frame, so those start on LOGIC_SELF or OS_SELF.

`reads` is a superset on purpose - a path listed too much costs a run, one left out costs a false
pass - and each list was read off a checkout's file access times with the step run alone.
"""
import fnmatch
import json
import re
from pathlib import Path

from ci_trace import ENGINE_PIN, PIN_GATES, SHARED

# A diff touching one of these runs every step: the gate itself changed.
SELF = (".github/", "tools/localgate*", ".githooks/", "tools/labclean.py", "tools/os-e2e-reads.json", "tools/ci_trace.py",
        "tools/logic-reads.json")
# @req CI-12 - in CI a logic step's gate compares its own build.yml text and the job's frame (ci_when.job_frame), so of .github/
# only what that frame cannot see starts it: the actions the job uses and the packages it installs.
LOGIC_ACTIONS = (".github/actions/submodules/", ".github/actions/checked-post/", ".github/actions/stop-on-red/",
                 ".github/actions/verdict-look-up/", ".github/actions/verdict-keep/")
LOGIC_SELF = LOGIC_ACTIONS + (".github/ci-requirements.txt", "tools/localgate*", "tools/ci_trace.py", "tools/logic-reads.json",
                              "tools/ci_when.py", "tools/ci_workflow.py", "tools/ci_shard.py")
# @req CI-12 - the OS jobs' traced steps likewise; their frame also holds every step that builds what the tests use (job_frame).
OS_SELF = (".github/actions/", ".github/ci-requirements.txt", "tools/localgate*", "tools/ci_trace.py", "tools/os-e2e-reads.json",
           "tools/ci_when.py", "tools/ci_workflow.py", "tools/ci_shard.py")

LUMILANG = ("package.json", "package-lock.json", "tools/package.json", "lumilang-tools", "lumilang/", "docs/",
         "tools/lumilang*", "tools/websim/", "tools/mkstore.py", "tools/mklib.py")
HOST = ("panel/", "plugin/", "benchmarks/fixtures/", "tools/fetchdep*", "tools/csource.py")
# Of lumilang/examples, only the documents are a corpus other steps read; a generator or a picture is not.
NOT_CORPUS = ("lumilang/examples/*.py", "lumilang/examples/*.mjs", "lumilang/examples/*.md", "lumilang/examples/*.png")
THEME_ONLY = ("lumilang/examples/", "lumilang/lib/", "lumilang/fixtures/")

EXAMPLES = "the LumiLang example documents"
REGENERABLE = "lumilang/examples/ stays regenerable and passes lumilangcheck, lumilang/lib/ passes libcheck"
DOCUMENTS = "Every document must pass before it can ship"

# What a node step resolves its packages through; lumilang-tools is every @LumiLang package.
NODE = ("package.json", "package-lock.json", "tools/package.json", "tools/package-lock.json", "lumilang-tools",
        ".gitmodules", ".agents/")
CORPUS = ("lumilang/examples/", "lumilang/lib/")

# group -> (reads, ignored paths, [(job, step)])
GROUPS = {
    "the LumiLang npm packages": (LUMILANG, (), [("logic", "Component libraries resolve, and each refusal fires")]),
    "the lumilang-tools packages": (NODE, (), [
        ("logic", "The lumilang-tools packages pack, and each command runs from its tarball via npx")]),
    "the LumiLang documentation site": (NODE + CORPUS + ("docs/", "lumilang/theme.json", "tools/websim/"), (), [
        ("logic", "The LumiLang documentation site")]),
    "the LumiLang language server": (NODE + CORPUS + ("tools/lumilang-lsp/", "lumilang/theme.py", "lumilang/theme.json"),
                                  NOT_CORPUS, [("logic", "The LumiLang language server")]),
    "the LumiLang XML form": (NODE + CORPUS + ("tools/lumilang-xml/", "tools/lumilang-lsp/fixtures/", "lumilang/fixtures/",
                                            "lumilang/home.lumi.json"), NOT_CORPUS, [("logic", "The LumiLang XML form")]),
    # It formats every *.lumi.json and *.lumi.xml in the tree, research/ and panel/test/ included.
    "the LumiLang formatter": (NODE + CORPUS + ("tools/lumilang-xml/", "tools/lumilang-lsp/", "*.lumi.json", "*.lumi.xml"),
                            NOT_CORPUS, [("logic", "The LumiLang formatter")]),
    "lumilangcheck's rules and corpus": (NODE + CORPUS + (
        "lumilang/test_lumilangcheck.mjs", "lumilang/fixtures/", "lumilang/home.lumi.json", "lumilang/manifest.example.json",
        "lumilang/state.example.json", "lumilang/include/lumilang.h", "lumilang/engine/lumilang_budget.inc", "lumilang/engine/lumilang_prop.inc",
        "plugin/plugins/*.lumi.json"), NOT_CORPUS, [
        ("validate", "lumilangcheck's rules hold, and every shipped document passes them")]),
    EXAMPLES: (LUMILANG + HOST, (), [("validate", n) for n in (
        DOCUMENTS, REGENERABLE, "lumilang-scenes' shared helpers match the Python modules they replace",
        "lumilang/examples/ is formatted", "Touch rules must hold on a laid-out screen")]),
    "the LumiLang corpus checks": (LUMILANG + HOST, NOT_CORPUS, [("validate", n) for n in (
        "The schema and the renderer agree",)]),
    "the LumiLang theme": (LUMILANG + ("panel/main/",), THEME_ONLY, [("validate", n) for n in (
        "The panel and the host derive the same colours", "The panel keeps its theme contract",
        "The JavaScript derivation's numbers and answers are this tree's")]),
    # @req SEC-60 - the test scans the sources of every firmware and compiles its doors: whole trees, so a new file or folder starts it.
    "what a firmware prints": (("panel/", "plugin/", "loader/", "probe/", "components/", "tools/", "boards",
                                "lumilang-tools", ".gitmodules"), (), [
        ("logic", "No firmware prints a password")]),
    "the plugin host and boundaries": (("plugin/", "panel/", "tools/fetchdep*", "tools/csource.py"), (), [
        ("validate", "The plugin boundary is where the design says it is")]),
}

def touches(path, pattern, added=None):
    """A pattern ending "/" is a prefix, one with `*` an fnmatch (`*` crosses "/"), "DIR/+" an entry added to or removed from
    DIR (a listing; `added` holds the added and removed paths, None counts every path as one), else a path or its tree."""
    if pattern == "+" or pattern.endswith("/+"):
        return pattern[:-1] == (path.rpartition("/")[0] + "/" if "/" in path else "") and (added is None or path in added)
    if pattern.endswith("/"):
        return path.startswith(pattern)
    if "*" in pattern:
        return fnmatch.fnmatchcase(path, pattern)
    return path == pattern or path.startswith(pattern + "/")


def _hits(changed, patterns, added=None):
    return [path for path in changed if any(touches(path, pattern, added) for pattern in patterns)]


# (job, step) -> (group, reads, ignored paths)
STEPS = {(job, name): (g, reads, ignore) for g, (reads, ignore, steps) in GROUPS.items() for job, name in steps}
# The OS job's steps, each traced alone by tools/ci_trace.py; ci_when --traced reads them, localgate runs no such job.
OS_JOB_GROUP = "the OS job step's traced reads"
# @req CI-37 - ci_trace sees tracked files, never a submodule's, so every step reads the pointer its job checks out.
UNTRACED = {"os-e2e": ("lumilang-tools", "boards"), "os-e2e-web": ("boards",)}
OS_READS = json.loads((Path(__file__).with_name("os-e2e-reads.json")).read_text())["steps"]
# A SHARED step installs or builds for the others, so it takes every row's reads here: a row edited alone cannot outgrow it.
OS_EVERY = tuple(sorted(set().union(*OS_READS.values())))
# @req CI-37 - the docs editor downloads the simulator this shard assembles, so what starts that job starts the steps that build it.
DOCS_EDITOR_LIST = ".github/docs-editor-reads.txt"
_DOCS_EDITOR = Path(__file__).parent.parent / DOCS_EDITOR_LIST   # absent where the docs editor job is not part of the repository
DOCS_EDITOR_READS = tuple(line.partition("#")[0].strip() for line in (_DOCS_EDITOR.read_text().splitlines() if _DOCS_EDITOR.exists() else [])
                          if line.partition("#")[0].strip()) + (DOCS_EDITOR_LIST,)
SIMULATOR_STEPS = SHARED + ("The renderer, built and rendered where a pointer is four bytes", "The browser simulator is assembled from the built module")


def _extra(job, name):
    if job != "os-e2e-web":
        return UNTRACED[job]
    return UNTRACED[job] + (DOCS_EDITOR_READS if name in SIMULATOR_STEPS else ()) + ((ENGINE_PIN,) if name in PIN_GATES else ())


STEPS.update({(job, name): (OS_JOB_GROUP, (OS_EVERY if name in SHARED else tuple(reads)) + _extra(job, name), ()) for job in UNTRACED
              for name, reads in OS_READS.items()})
# The logic job's host steps, traced with directory listings and untracked outputs (ci_trace.logic_table); a submodule
# pointer and .gitmodules never show in a trace, so every step reads them.
LOGIC_GROUP = "this logic step"
UNTRACED["logic"] = ("lumilang-tools", "lumilang-fleet-api", "boards", ".gitmodules")
LOGIC_READS = json.loads((Path(__file__).with_name("logic-reads.json")).read_text())["steps"]
STEPS.update({("logic", name): (LOGIC_GROUP, tuple(reads) + UNTRACED["logic"], ()) for name, reads in LOGIC_READS.items()})
# Jobs whose traced steps only CI runs, through ci_when --traced.
CI_ONLY = ("os-e2e", "os-e2e-web")


def retrace(job):
    """How a step of `job` gets the traced reads it lacks."""
    if job == "logic":
        return ("trace it in a lab: python3 tools/ci_trace.py run logic OUT.jsonl --group g_host && "
                "python3 tools/ci_trace.py table OUT.jsonl > tools/logic-reads.json")
    if job in ("os-e2e", "os-e2e-web"):
        return ("trace it in a worktree outside a portable lab's parked /workspace: python3 tools/ci_trace.py run os-e2e-web OUT.jsonl && python3 tools/ci_trace.py run os-e2e "
                "OUT.jsonl && python3 tools/ci_trace.py table OUT.jsonl > tools/os-e2e-reads.json")
    return "list its reads in a group of GROUPS in tools/localgate_scope.py"


def touches_self(changed, own=SELF):
    """The diff changes the gate, the hook or the workflow it reads."""
    return bool(_hits(changed, own))


def self_of(job, name, frame_compared):
    """What starts every step of this kind: LOGIC_SELF or OS_SELF for a traced step of that job whose caller
    compares the job's frame itself, else SELF."""
    if not frame_compared or (job, name) not in STEPS:
        return SELF
    if job == "logic":
        return LOGIC_SELF if name in LOGIC_READS else SELF
    return {"os-e2e": OS_SELF, "os-e2e-web": OS_SELF}.get(job, SELF)


def unaffected(job, name, changed, added=None, frame_compared=False):
    """The group naming why this step need not run on this diff, or None when it must. `added`: the paths the diff adds or
    removes (None: any may be); `frame_compared`: the caller judges build.yml edits itself (ci_when.py)."""
    if (job, name) not in STEPS or changed is None or touches_self(changed, self_of(job, name, frame_compared)):
        return None
    group, reads, ignore = STEPS[job, name]
    return None if _hits([path for path in changed if not _hits([path], ignore)], reads, added) else group


def shared_narrower():
    """The SHARED os-e2e steps missing a read some other os-e2e step has; None when no SHARED step is loaded."""
    shared = [key for key in STEPS if key[0] == "os-e2e" and key[1] in SHARED]
    every = set().union(*(reads for (job, _), (_, reads, _) in STEPS.items() if job == "os-e2e"))
    return [key[1] for key in shared if not every <= set(STEPS[key][1])] if shared else None


def selftest(check, names):
    """`check(ok, what)` for each rule shown able to fail; `names` is every (job, step) build.yml has."""
    for key in STEPS:
        if key[0] not in CI_ONLY:
            check(key in names, f"grouped step {key} still exists in build.yml")
    step = ("validate", "The schema and the renderer agree")
    quiet = ["requirements/PLAB-27.md"]
    check(unaffected(*step, quiet) == "the LumiLang corpus checks", "a diff outside a step's reads leaves it not affected")
    check(unaffected(*step, ["lumilang/test_lumilang.py"]) is None, "a diff inside its reads runs it")
    check(unaffected(*step, ["lumilang/examples/x/generate.py"]) is not None, "a generator is not the corpus")
    check(unaffected(*step, ["lumilang/examples/x/x.lumi.json"]) is None, "a document is")
    check(unaffected(*step, quiet + [".github/workflows/build.yml"]) is None, "a change to build.yml runs every step")
    check(unaffected(*step, quiet + ["tools/localgate_scope.py"]) is None, "a change to the gate runs every step")
    check(unaffected(*step, quiet + [".githooks/pre-push"]) is None, "a change to the hook runs every step")
    check(unaffected(*step, None) is None, "a diff that cannot be read runs every step")
    check(unaffected("logic", "a step in no group", quiet) is None, "a step in no group always runs")
    check(unaffected("os-e2e-web", "The browser simulator is assembled from the built module", ["docs/verify_edit.sh"]) is None,
          "an edit under docs/ builds the simulator that the docs editor job downloads")
    check(shared_narrower() == [], "each SHARED step reads what every other OS job step reads, its own row stale or not")
    twin = ("os-e2e", "A component read through its scope is its written-out twin")
    check(twin in STEPS and unaffected(*twin, ["lumilang-tools"]) is None, "a lumilang-tools pointer runs the twin step, whose trace cannot see it read")
    rules = ("validate", "lumilangcheck's rules hold, and every shipped document passes them")
    check(unaffected(*rules, ["lumilang/motion.py", "lumilang/engine/lumilang.c"]) and unaffected(*rules, ["lumilang/include/lumilang.h"]) is None
          and unaffected(*rules, ["lumilang-tools"]) is None and unaffected(*rules, ["plugin/plugins/x/x.lumi.json"]) is None,
          "the corpus check reads lumilangcheck, the documents and three panel headers, not the renderer or lumilang's python")
    fmt = ("logic", "The LumiLang formatter")
    check(unaffected(*fmt, ["research/x/y.lumi.json"]) is None and unaffected(*fmt, ["lumilang/theme.py"]) is not None,
          "the formatter reads every document in the tree, and no python")
    prints = ("logic", "No firmware prints a password")
    check(all(unaffected(*prints, [path], frame_compared=True) is None for path in (
        "probe/main/console.c", "loader/main/link.c", "plugin/plugins/mqtt-link/mqtt_link.c", "plugin/caps/cap_keep/cap_keep.c",
        "probe/CMakeLists.txt", "loader/CMakeLists.txt", "tools/quiet_secrets.cmake", "lumilang-tools")) and unaffected(*prints, ["docs/x.md"]),
          "an edit of any firmware's source runs the password test, a document does not")
    check(touches("a/b/c", "a/") and touches("a/b", "a") and not touches("ab", "a") and touches("x/y.json", "*.json"),
          "a pattern is a prefix, a path with its tree, or an fnmatch")
    selftest_listing(check)
    selftest_logic(check)
    selftest_os(check)


def selftest_listing(check):
    """A `DIR/+` read: an entry added to or removed from DIR runs it."""
    check(touches("boards/x.yml", "boards/+", {"boards/x.yml"}) and not touches("boards/x.yml", "boards/+", set())
          and touches("boards/x.yml", "boards/+") and not touches("boards/a/x.yml", "boards/+", {"boards/a/x.yml"})
          and touches("boards/a", "boards/+", {"boards/a"}) and touches("x.yml", "+", {"x.yml"}) and not touches("a/x.yml", "+", {"a/x.yml"}),
          "a listed directory is run by an entry added to or removed from it, an edit of one it did not read is not")


def selftest_os(check):
    """The OS jobs' traced steps: a .github/ edit is ci_when's frame comparison's to judge, an action or an install runs them."""
    nine = ("os-e2e", "Nine documents at five geometries lay out the way they did")
    check(unaffected(*nine, [".github/ci-checks.yml"], frame_compared=True) == OS_JOB_GROUP
          and unaffected(*nine, [".github/actions/os-host-tier/action.yml"], frame_compared=True) is None
          and unaffected(*nine, [".github/ci-requirements.txt"], frame_compared=True) is None
          and unaffected(*nine, [".github/ci-checks.yml"]) is None,
          "an OS traced step leaves a .github/ edit to ci_when's frame comparison, and runs for any action or install")
    check(unaffected("os-e2e-web", "The browser simulator is assembled from the built module", [".github/workflows/build.yml"],
                     frame_compared=True) is None, "any build.yml edit builds the simulator, since any starts the docs editor that downloads it")
    import ci_when
    started = [*DOCS_EDITOR_READS, *ci_when.pointers(DOCS_EDITOR_READS)]
    built = [name for name in SIMULATOR_STEPS if ("os-e2e-web", name) in STEPS]
    check(built and all(unaffected("os-e2e-web", name, [path], frame_compared=True) is None for name in built for path in started),
          "whatever starts the docs editor, the engine's pin included, starts every step that builds the simulator it downloads")
    check(all(name in OS_READS and unaffected("os-e2e-web", name, [ENGINE_PIN], frame_compared=True) is None for name in PIN_GATES),
          "a pull request that moves the engine's pin runs both frozen ceilings")


def selftest_logic(check):
    """The logic job's traced steps: what starts them, and that every action the job uses is one of LOGIC_ACTIONS."""
    import ci_workflow
    check(len(LOGIC_READS) >= 50, "tools/logic-reads.json holds the logic job's host steps")
    quiet = next(name for name, reads in LOGIC_READS.items() if "*" not in reads and not any(
        touches(path, read) for read in reads for path in (".github/ci-checks.yml", ".github/workflows/build.yml", "README.md")))
    step = ("logic", quiet)
    check(unaffected(*step, ["lumilang-tools"]) is None and unaffected(*step, ["lumilang-fleet-api"]) is None,
          "a submodule pointer runs every logic step, whose trace cannot see it read")
    check(unaffected(*step, [".github/ci-checks.yml"], frame_compared=True) == LOGIC_GROUP
          and unaffected(*step, [".github/ci-checks.yml"]) is None,
          "an edit under .github/ that ci_when's frame comparison judges starts no logic step there, and every step in the local gate")
    check(all(unaffected(*step, [path], frame_compared=True) is None for path in LOGIC_SELF if not path.endswith("*")),
          "an edit of an action logic uses, its installs or the gate's own tools runs every logic step")
    for job, actions in (("logic", LOGIC_ACTIONS),):
        used = {f".github/actions/{found}/" for found in re.findall(r"uses:\s*\./\.github/actions/([\w.-]+)",
                                                                       json.dumps(ci_workflow.load()["jobs"][job]).replace('"uses": "', "uses: "))}
        check(used and used <= set(actions), f"every action the {job} job uses is in its actions list: " + " ".join(sorted(used - set(actions))))
