#!/usr/bin/env python3
"""test_python_score - tools/python_score.py on the host: each class of verdict planted and seen, then the whole corpus held to the last row.

    python3 plugin/test/test_python_score.py

An app that raises on the panel, one that stops on a bound, one that ends different and one CPython rejects are each classed so; a
goal the panel passes, one it refuses and one it runs to other output are each classed so, and a goal CPython rejects, one that prints
differently in two CPython runs, one missing from the manifest and a runner that is not the panel's interpreter each stop the tool; a
construct the panel lacks fails its probe, one CPython rejects is set aside; a fall against the last row of benchmarks/python-score.jsonl
fails the run, and both files must parse on Python 3.11, the orchestrator's interpreter (CI-3). @req PLG-172
"""
import io
import json
import stat
import sys
import tempfile
import tokenize
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import python_score as score  # noqa: E402

PLANTED = {
    "fine": ("import lumilang\nlumilang.on('go', lambda: lumilang.set(b=2))\nlumilang.set(a=1)\n", "ok"),
    "raises": ("import lumilang\nimport math\nlumilang.set(a=math.gcd(12, 18))\n", "raises"),
    "bound": ("import lumilang\nlumilang.set(a='x' * 2000)\n", "limit"),
    "different": ("import lumilang, math\nlumilang.set(n=str(math.sqrt(2)))\n", "differs"),
    "rejected": ("import lumilang\nraise ValueError('x')\n", "cpython"),
}
PLANTED_GOALS = {"fine": ("print(2 ** 10)\n", "pass"), "refused": ("import math\nprint(math.gcd(12, 18))\n", "refused"), "different": ("import math\nprint(math.sqrt(2))\n", "different"),
                 "app": ("import lumilang\nlumilang.set(a=1)\n", "pass")}
STOPPING_GOALS = {"CPython rejects it": "raise ValueError('x')\n", "two runs differ": "import time\nprint(time.perf_counter_ns())\n"}
CONSTRUCTS = {"str.upper": "ok", "str.zfill": "refused", "syntax:dict_order": "differs", "math.gcd": "refused"}


def expect(failures: list, label: str, got, want) -> None:
    if got != want:
        failures.append(f"{label}: got {got!r}, want {want!r}")


def check_planted_apps(binary: Path, work: Path, failures: list) -> None:
    for name, (source, want) in PLANTED.items():
        path = work / f"{name}.py"
        path.write_text(source, encoding="utf-8")
        expect(failures, f"planted app {name}", score.run_app(binary, work, path)["status"], want)


def stops(call, *arguments) -> str:
    """The message of the SystemExit a call ends in, or '' when it returns."""
    try:
        call(*arguments)
    except SystemExit as stop:
        return str(stop)
    return ""


def check_planted_goals(binary: Path, work: Path, failures: list) -> None:
    for name, (script, want) in PLANTED_GOALS.items():
        expect(failures, f"planted goal {name}", score.judge_goal(binary, work, {"id": name, "area": "x", "apps": ["a", "b"], "script": script})["status"], want)
    for name, script in STOPPING_GOALS.items():
        message = stops(score.judge_goal, binary, work, {"id": "stopping", "area": "x", "apps": [], "script": script})
        expect(failures, f"a goal where {name} stops the tool", bool(message), True)
    impostor = work / "impostor"
    impostor.write_text(f"#!/bin/sh\nexec {sys.executable} -I \"$1\"\n", encoding="utf-8")
    impostor.chmod(impostor.stat().st_mode | stat.S_IXUSR)
    expect(failures, "a runner that is CPython stops the tool", bool(stops(score.check_panel_interpreter, impostor, work)), True)
    expect(failures, "the built runner passes the identity check", stops(score.check_panel_interpreter, binary, work), "")


def check_goal_files(work: Path, failures: list) -> None:
    folder = work / "goals"
    folder.mkdir()
    apps = {path.stem for path in score.corpus_paths()}
    app = sorted(apps)[0]
    (folder / "str.json").write_text(json.dumps([{"id": "str_a", "apps": [app], "script": "print(1)\n"}, {"id": "str_b", "apps": [], "script": "print(2)\n"}]))
    manifest = folder / "MANIFEST.json"
    original = score.GOALS
    score.GOALS = folder
    try:
        manifest.write_text(json.dumps({"goals": {"str": ["str_a"]}}))
        expect(failures, "a goal missing from the manifest is named", "str_b is missing" in stops(score.read_goals), True)
        manifest.write_text(json.dumps({"goals": {"str": ["str_a", "str_b", "str_c"]}}))
        expect(failures, "a manifest line without a goal is named", "str_c" in stops(score.read_goals), True)
        manifest.write_text(json.dumps({"goals": {"str": ["str_a", "str_b"]}}))
        expect(failures, "agreeing goals and manifest load", [goal["id"] for goal in score.read_goals()], ["str_a", "str_b"])
        (folder / "str.json").write_text(json.dumps([{"id": "str_a", "apps": ["no_such_app"], "script": "print(1)\n"}, {"id": "str_b", "apps": [], "script": ""}]))
        expect(failures, "an app that is not in the corpus is named", "no_such_app" in stops(score.read_goals), True)
    finally:
        score.GOALS = original
    figures = score.goal_figures([{"area": "a", "status": "pass", "apps": 2}, {"area": "a", "status": "refused", "apps": 3}, {"area": "b", "status": "pass", "apps": 0}])
    expect(failures, "goal figures per area and in total", figures, {"a": [1, 2, 2, 5], "all": [2, 3, 2, 5], "b": [1, 1, 0, 0]})


def check_planted_constructs(binary: Path, work: Path, failures: list) -> None:
    for key, want in CONSTRUCTS.items():
        expect(failures, f"construct {key}", score.judge_construct(binary, work, key)["status"], want)
    expect(failures, "a probe CPython rejects", score.probe_agrees(binary, work, "rejected", "r = undefined_name")[0], "cpython")


def check_ledger_rules(failures: list) -> None:
    row = {"corpus": "a", "tool_version": 2, "interpreter": "3.12", "apps_ok": 24, "constructs_pass": 100, "old_probes_ok": 11, "failing_apps": ["x"],
           "goals_ok": 500, "goals_weight_ok": 900, "failing_goals": {"g": 1}}
    expect(failures, "no drop on equal rows", score.silent_drops(row, row), [])
    expect(failures, "a fall is named", len(score.silent_drops({**row, "apps_ok": 23}, row)), 1)
    expect(failures, "a newly failing app is named", score.silent_drops({**row, "failing_apps": ["x", "y"]}, row), ["y newly fails"])
    expect(failures, "a fall of goals passed is named", score.silent_drops({**row, "goals_ok": 499}, row), ["goals_ok fell 500 -> 499"])
    expect(failures, "a newly failing goal is named", score.silent_drops({**row, "failing_goals": {"g": 1, "h": 2}}, row), ["goal h newly fails"])
    expect(failures, "another interpreter is not compared", score.silent_drops({**row, "interpreter": "3.11", "apps_ok": 1}, row), [])
    expect(failures, "another corpus is not compared", score.silent_drops({**row, "corpus": "b", "apps_ok": 1}, row), [])


def check_catalogue(failures: list) -> None:
    expect(failures, "every syntax probe has its census test", sorted(set(score.probes.SYNTAX) ^ set(score.SYNTAX_TESTS)), ["operator_modulo"])


def replacement_hazard(token, enclosing: list) -> bool:
    """A token inside a replacement field that Python 3.11 reads differently: a comment, a backslash, or a string with the f-string's own quote."""
    if token.type == tokenize.COMMENT:
        return True
    if token.type == tokenize.FSTRING_MIDDLE:
        return False
    quote = token.string.lstrip("rbfuRBFU") if token.type in (tokenize.STRING, tokenize.FSTRING_START) else ""
    return "\\" in token.string or any(quote.startswith(outer) for outer in enclosing)


def format_string_hazards(path: Path) -> list:
    """Replacement fields Python 3.11 rejects and 3.12 accepts."""
    source = path.read_text(encoding="utf-8")
    compile(source, str(path), "exec")
    if sys.version_info < (3, 12):
        return []
    open_strings, found = [], []   # [quote, brace depth] per open f-string
    for token in tokenize.generate_tokens(io.StringIO(source).readline):
        enclosing = [quote for quote, depth in open_strings if depth]
        if enclosing and replacement_hazard(token, enclosing):
            found.append(f"{path.name}:{token.start[0]} f-string field holds a backslash, comment or its own quote")
        if token.type == tokenize.FSTRING_START:
            open_strings.append([token.string.lstrip("rbfuRBFU"), 0])
        elif token.type == tokenize.FSTRING_END:
            open_strings.pop()
        elif token.type == tokenize.OP and open_strings and token.string in "{}":
            open_strings[-1][1] += 1 if token.string == "{" else -1
    return found


def check_portable_syntax(failures: list) -> None:
    for path in (ROOT / "tools" / "python_score.py", Path(__file__)):
        failures += format_string_hazards(path)


def main() -> int:
    failures: list = []
    check_ledger_rules(failures)
    check_catalogue(failures)
    check_portable_syntax(failures)
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        binary = score.build_runner(work)
        check_planted_apps(binary, work, failures)
        check_planted_goals(binary, work, failures)
        check_goal_files(work, failures)
        check_planted_constructs(binary, work, failures)
    result = score.measure(None)
    rows = score.read_ledger()
    row = score.ledger_row(result, "")
    failures += [f"fell against the last row: {drop}" for drop in score.silent_drops(row, rows[-1] if rows else None)]
    print(f"test_python_score: goals passed {row['goals_ok']} of {row['goals_total']}, apps run {row['apps_ok']} of {row['apps_total']}, weighted constructs {row['constructs_pass']} of "
          f"{row['constructs_total']}, old probes {row['old_probes_ok']} of {row['old_probes_total']}")
    print("\n".join(f"  FAIL  {line}" for line in failures) or "test_python_score: every check held")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
