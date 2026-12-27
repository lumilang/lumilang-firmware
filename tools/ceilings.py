#!/usr/bin/env python3
"""ceilings - the renderer's RAM and instructions stay under frozen ceilings, summed over one benchmark set on wasm32. @req CI-54 @req CI-55

    ceilings.py measure {ram|instructions} [--json]      the figures of HEAD's wasm32 module over the set, and what is not capped
    ceilings.py check   {ram|instructions} [--cap FILE]  HEAD against its cap file: exit 1 over the cap plus its exceptions, or when the set changed
    ceilings.py freeze  {ram|instructions} [--out FILE] --reason TEXT --at SHA   write the cap file: the level measured, and level x 1.005
    ceilings.py selftest                                 the comparison's controls, and each mutant of it must fail one

The set is benchmarks/ceiling-set.json (documents, boards, each document's one patch); a cap file records the set's id, so a changed
set is refused with a re-freeze, never read as a regression. RAM: the LumiLang heap after the build and its peak (summed over every
document and board) and the module's static data (.data + .bss less the LVGL pool array, which is a fixed board setting: shown,
never capped). Instructions: wasm32 instructions of tools/wasmsim/wasmmeter.py (one counted unit = one executed wasm instruction, structure
and the meter's own charges not counted), summed per phase; a proto frame is INSTRUCTIONS_PER_FRAME of them. The cap of a quantity is
floor(level x 1.005); only the maintainer's written yes changes it (`flash-go` label, `Cause:` line), a recorded exception adds to it, `critical-fix` with a
`Critical:` line passes over it loudly. The pull request's labels and body come from the event file of the run (GITHUB_EVENT_PATH), so a label added after the push is seen only by a new push. Nothing lowers a cap by itself.
"""
import argparse
import hashlib
import json
import operator
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SET_FILE = ROOT / "benchmarks" / "ceiling-set.json"
CAP_FILES = {"ram": ROOT / "benchmarks" / "ram-cap.json", "instructions": ROOT / "benchmarks" / "instruction-cap.json"}
MAP_FILE = ROOT / "tools" / "wasmsim" / "build" / "render.map"
INSTRUCTIONS_PER_FRAME = 2_500_000
ROOM_PER_THOUSAND = 5   # 0.5 %
CRITICAL_LABEL = "critical-fix"
PHASES = ("parse", "build", "draw", "patch", "settle")   # wasmmeter scopes ph_<phase>: settle is the 30 eased frames after the patch
RAM_ROWS = {"heap_after_build": "heap_live", "heap_peak": "heap_peak"}
POOL_SYMBOL = "lv_mem_init.work_mem_int"
SEGMENT = re.compile(r"^\s+[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+) (\.data|\.bss)$")
POOL_LINE = re.compile(r"^\s+[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+)\s+" + re.escape(POOL_SYMBOL) + "$")


class Refused(Exception):
    pass


def cap_of(level):
    """floor(level x 1.005), in integers."""
    return level * (1000 + ROOM_PER_THOUSAND) // 1000


def over(after, allowed):
    return after > allowed


# --- the set -------------------------------------------------------------------------------------------------------

def set_id(path=SET_FILE):
    return hashlib.sha1(Path(path).read_bytes()).hexdigest()[:12]


def load_set(path=SET_FILE):
    """The set file, checked: every document exists, a patch names a key and a value."""
    selection = json.loads(Path(path).read_text())
    for document in selection["documents"]:
        if not (ROOT / document["path"]).is_file():
            raise Refused(f"{path}: {document['name']}: {document['path']} is not a file")
        if "patch" in document and set(document["patch"]) != {"key", "value"}:
            raise Refused(f"{path}: {document['name']}: a patch is {{key, value}}")
    return selection


def state_of(document):
    named = document.get("state")
    path = ROOT / named if named else ROOT / document["path"].replace(".lumi.json", ".state.json")
    if named and not path.is_file():
        raise Refused(f"{document['name']}: state file {named} is not a file")
    return json.loads(path.read_text()) if path.is_file() else {}


# --- measuring -----------------------------------------------------------------------------------------------------

def static_bytes(map_text):
    """(.data + .bss less the LVGL pool array, the pool array) of a wasm-ld map: the pool is a board setting, so it is not counted."""
    segments = [int(match[1], 16) for match in map(SEGMENT.match, map_text.splitlines()) if match]
    pools = [int(match[1], 16) for match in map(POOL_LINE.match, map_text.splitlines()) if match]
    if len(segments) != 2 or len(pools) != 1:
        raise Refused(f"{MAP_FILE}: expected one .data, one .bss and the pool array {POOL_SYMBOL}: has the map's format changed?")
    return sum(segments) - pools[0], pools[0]


def build_module():
    import memhistory
    work = memhistory.work_dir()
    info = memhistory.build("HEAD", work, memhistory.Cache(work), True, lambda message: print(message, file=sys.stderr))
    if not info["ok"]:
        raise Refused(f"the wasm32 renderer did not build: {info['reason']}")
    return memhistory, work, Path(info["path"])


def measure_ram(selection):
    """({row: bytes}, {what is not capped: bytes}): heap summed over every document and board, the static data of the module."""
    history, work, wasm = build_module()
    run, folder = history.runner(work), work / "docs"
    folder.mkdir(exist_ok=True)
    sums, pool_high_water = dict.fromkeys(RAM_ROWS, 0), 0
    for document in selection["documents"]:
        text = history.panel_form(document["name"], (ROOT / document["path"]).read_text(), work)
        (folder / "doc.json").write_text(text)
        for board in selection["boards"]:
            status, numbers = history.render(run, wasm, folder, folder / "doc.json", board)
            if status != "ok":
                raise Refused(f"{document['name']} at {board}: the render is {status}, so no figure is taken")
            for row, column in RAM_ROWS.items():
                sums[row] += int(numbers[column])
            pool_high_water += int(numbers["pool_high_water"])
    static, pool = static_bytes(MAP_FILE.read_text())
    return {**sums, "static_data": static}, {"lvgl_pool_array_bytes": pool, "lvgl_pool_high_water_summed_bytes": pool_high_water}


def meter_run(module, document, board, scratch):
    """{phase: wasm32 instructions} of one document at one board: the build, the first draw, and the patch with its eased frames."""
    import rendercost
    state = state_of(document)
    change = []
    if "patch" in document:
        key, value = document["patch"]["key"], document["patch"]["value"]
        if key not in state or state[key] == value:
            raise Refused(f"{document['name']}: patching {key} to {value} changes nothing in its state")
        change = ["--again-state", json.dumps(dict(state, **{key: value}))]
    lowered = rendercost.libdoc.resolved_path(ROOT / document["path"], Path(scratch))
    arguments = rendercost.custom_args(board, state, change)
    result = subprocess.run(["node", str(rendercost.node_script(scratch)), str(module), str(lowered), "1", *arguments, "--phases", "4"],
                            capture_output=True, text=True)
    scopes = re.search(r"^@@METER (\{.*\})$", result.stdout, re.M)
    if result.returncode or not scopes:
        raise Refused(f"{document['name']} at {board}: the metered render failed: {result.stderr[-300:]}")
    counted = json.loads(scopes[1])
    counted["ph_build"] += counted["ph_theme"]   # the boot derivation was in the build when the cap froze: counted there until a new freeze
    return {phase: counted[f"ph_{phase}"] for phase in PHASES}


def measure_instructions(selection):
    """({phase: wasm32 instructions summed over the documents and boards}, {}): a document with no patch adds nothing to the patch phases."""
    import rendercost
    build_module()
    module = rendercost.metered_module()
    sums = dict.fromkeys(PHASES, 0)
    with tempfile.TemporaryDirectory() as scratch:
        for document in selection["documents"]:
            for board in selection["boards"]:
                for phase, count in meter_run(module, document, board, scratch).items():
                    sums[phase] += count
    return sums, {}


MEASURE = {"ram": measure_ram, "instructions": measure_instructions}


# --- the ceiling ---------------------------------------------------------------------------------------------------

def read_caps(resource, path=None):
    return json.loads(Path(path or CAP_FILES[resource]).read_text())


def rows_of(figures, caps):
    """Per capped quantity: the frozen main level, the figure after, the change, the cap with its exceptions and the room before and after."""
    allowed = {name: row["cap"] for name, row in caps["rows"].items()}
    for exception in caps["exceptions"]:
        for name in exception["rows"]:
            allowed[name] += exception["amount"]
    return [{"name": name, "unit": row["unit"], "main": row["main"], "after": figures[name], "change": figures[name] - row["main"],
             "cap": allowed[name], "room_before": allowed[name] - row["main"], "room_after": allowed[name] - figures[name]}
            for name, row in caps["rows"].items() if name in figures]


def body_line(body, label):
    lines = [line.strip() for line in (body or "").splitlines() if line.strip().lower().startswith(label + ":")]
    return lines[0] if lines else None


def judge(rows, labels, body):
    """(problems, loud): a row over its cap fails; `critical-fix` with a `Critical:` line passes over it, said loudly."""
    beyond = [row for row in rows if over(row["after"], row["cap"])]
    if not beyond:
        return [], []
    names = ", ".join(f"{row['name']} {-row['room_after']:,} {row['unit']}" for row in beyond)
    if CRITICAL_LABEL in [label.lower() for label in labels]:
        reason = body_line(body, "critical")
        if not reason:
            return [f"the `{CRITICAL_LABEL}` label needs a `Critical: <why>` line in the body"], []
        return [], [f"{CRITICAL_LABEL}: allowed over the cap by {names}, reason from the body line {reason}"]
    return [f"{row['name']}: {row['after']:,} {row['unit']} after the change (frozen level {row['main']:,}, {row['change']:+,}) is "
            f"{-row['room_after']:,} {row['unit']} over the cap of {row['cap']:,}: free the room first, a label does not lift the cap"
            for row in beyond], []


def value_text(value, unit, signed=False):
    text = f"{value:+,}" if signed else f"{value:,}"
    return f"{text} B" if unit == "B" else f"{text} wasm32 instr ({value / INSTRUCTIONS_PER_FRAME:{'+' if signed else ''},.2f} proto frames)"


def table(rows):
    heads = ("quantity", "frozen level", "now", "change", "cap", "room left")
    lines = ["| " + " | ".join(heads) + " |", "|---|" + "---:|" * (len(heads) - 1)]
    for row in rows:
        unit = row["unit"]
        lines.append(f"| {row['name']} | " + " | ".join([value_text(row["main"], unit), value_text(row["after"], unit), value_text(row["change"], unit, True),
                                                          value_text(row["cap"], unit), value_text(row["room_after"], unit, row["room_after"] < 0)]) + " |")
    return "\n".join(lines)


# --- commands ------------------------------------------------------------------------------------------------------

def figures_of(resource):
    selection = load_set()
    figures, uncapped = MEASURE[resource](selection)
    return selection, figures, uncapped


def command_measure(arguments):
    _, figures, uncapped = figures_of(arguments.resource)
    print(json.dumps({"figures": figures, "not_capped": uncapped, "set": set_id()}, indent=1) if arguments.json else
          "\n".join(f"{name}: {value:,}" for name, value in {**figures, **uncapped}.items()))
    return 0


def pull_request_text():
    """(label names, body) of the pull request event this run was started by, or ([], "") for a push: a rerun keeps the labels it started with."""
    try:
        event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text())["pull_request"]
    except (KeyError, OSError, ValueError):
        return [], ""
    return [label["name"] for label in event.get("labels") or []], event.get("body") or ""


def command_check(arguments):
    caps = read_caps(arguments.resource, arguments.cap)
    if caps["set"]["id"] != set_id():
        print(f"ceilings {arguments.resource}: the set changed (id {set_id()}, the cap file froze {caps['set']['id']}): re-freeze once on the new set "
              "(`ceilings.py freeze`, the maintainer's go), a set is never read as a regression")
        _, figures, uncapped = figures_of(arguments.resource)   # the new set's level, for the freeze to be checked against
        print(json.dumps({"figures": figures, "not_capped": uncapped, "set": set_id()}))
        return 1
    _, figures, uncapped = figures_of(arguments.resource)
    labels, body = pull_request_text()
    problems, loud = judge(rows_of(figures, caps), labels, body)
    missing = [name for name in caps["rows"] if name not in figures]
    problems += [f"{name}: the cap file holds a row the measure no longer produces" for name in missing]
    text = table(rows_of(figures, caps)) + "".join(f"\n- not capped: {name} {value:,} B" for name, value in uncapped.items())
    print(text)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a") as summary:
            summary.write(f"### {arguments.resource} ceiling\n{text}\n")
    for line in problems + loud:
        print(f"{'::error::' if line in problems else '::warning::'}{line}")
    return 1 if problems else 0


def command_freeze(arguments):
    selection, figures, uncapped = figures_of(arguments.resource)
    unit = "B" if arguments.resource == "ram" else "wasm32 instructions"
    document = {
        "schema": 1, "resource": arguments.resource,
        "quantity": QUANTITIES[arguments.resource], "set": {"file": str(SET_FILE.relative_to(ROOT)), "tier": selection["tier"], "id": set_id()},
        "frozen_at": arguments.at, "frozen_on": arguments.on, "reason": arguments.reason, "not_capped": uncapped, "note": NOTE,
        "rows": {name: {"unit": unit, "main": level, "cap": cap_of(level)} for name, level in figures.items()}, "exceptions": []}
    Path(arguments.out or CAP_FILES[arguments.resource]).write_text(json.dumps(document, indent=1) + "\n")
    print(table(rows_of(figures, document)))
    return 0


QUANTITIES = {
    "ram": "LumiLang heap after the build and LumiLang heap peak, each summed over every document and board of the set, and the module's static data "
           "(.data + .bss of render.wasm less the LVGL pool array, which is a fixed board setting and never counted as RAM saved), [wasm32], bytes",
    "instructions": "wasm32 instructions (tools/wasmsim/wasmmeter.py: one executed wasm instruction, structure and the meter's own charges not counted) "
                    "per phase summed over every document and board of the set: parse, build, first draw, patch, and the 30 eased frames after the patch",
}
NOTE = ("a cap is floor(level x 1.005); only the maintainer's written yes changes it, which needs the flash-go label and a Cause: line on its pull request, and the cap "
        "never moves by itself: a saving on main becomes room. An exception is {pr, rows, amount, reason}, added by a person after a critical fix. "
        "A changed set is frozen once again, never read as a regression")


# --- controls ------------------------------------------------------------------------------------------------------

def sample_caps(extra=()):
    return {"rows": {"a": {"unit": "B", "main": 1000, "cap": cap_of(1000)}, "b": {"unit": "wasm32 instructions", "main": 10_000_000, "cap": cap_of(10_000_000)}},
            "exceptions": list(extra)}


def controls():
    """(what, held) pairs of the comparison: inside the room passes, past it fails, each rule once."""
    caps = sample_caps()
    inside, edge, past = ({"a": low, "b": high} for low, high in ((1004, 10_049_999), (1005, 10_050_000), (1006, 10_050_001)))

    def judged(figures, labels=(), body="", held=caps):
        return judge(rows_of(figures, held), labels, body)

    excepted = sample_caps([{"pr": 1, "rows": ["a"], "amount": 5, "reason": "a boot loop"}])
    return [
        ("the cap is floor(level x 1.005)", cap_of(1000) == 1005 and cap_of(10_000_000) == 10_050_000 and cap_of(999) == 1003),
        ("a level inside the room passes", judged(inside) == ([], [])),
        ("the cap itself passes", judged(edge) == ([], [])),
        ("one past the cap fails each row, naming the room it is over", len(judged(past)[0]) == 2 and "1 B over the cap of 1,005" in judged(past)[0][0]),
        ("a saving passes: the cap does not move", judged({"a": 900, "b": 9_000_000}) == ([], [])),
        ("a label other than critical-fix does not lift the cap", len(judged(past, ["flash-go"], "Cause: x")[0]) == 2),
        ("critical-fix without a Critical: line is refused", "Critical:" in judged(past, [CRITICAL_LABEL])[0][0]),
        ("critical-fix with the line passes over the cap, loudly", judged(past, [CRITICAL_LABEL], "x\nCritical: a boot loop\n")[0] == []
         and "allowed over the cap by a 1 B, b 1 wasm32 instructions" in judged(past, [CRITICAL_LABEL], "Critical: a boot loop")[1][0]),
        ("an exception adds to its row's cap only", judged({"a": 1010, "b": 10_049_999}, held=excepted) == ([], []) and
         len(judged({"a": 1011, "b": 10_049_999}, held=excepted)[0]) == 1 and len(judged({"a": 1010, "b": 10_050_001}, held=excepted)[0]) == 1),
        ("a row with no figure is not judged here: check reports it", rows_of({"a": 1}, caps)[0]["name"] == "a" and len(rows_of({"a": 1}, caps)) == 1),
        ("an instruction row says its proto frames, a byte row does not", "4.02 proto frames" in value_text(10_050_000, "wasm32 instructions")
         and "proto" not in value_text(5, "B")),
        ("the pool array is read out of the static figure's map and never counted", static_bytes(SAMPLE_MAP) == (0x214 + 0x1e894 - 0x18000, 0x18000)),
        ("a map without the pool array is refused", refused(lambda: static_bytes(SAMPLE_MAP.replace(POOL_SYMBOL, "other")))),
        ("a pull request event gives its labels and body, a push gives none", event_text() == (["critical-fix", "bug"], "Critical: x") and no_event() == ([], "")),
    ]


SAMPLE_MAP = """   56ad0   13f182      214 .data
   56cf0    f86ac    1e894 .bss
   5cec0        0    18000         /x/lv_mem_core_builtin.o:(.bss.lv_mem_init.work_mem_int)
   5cec0        0    18000                 lv_mem_init.work_mem_int
"""


def event_text():
    with tempfile.TemporaryDirectory() as directory:
        event = Path(directory, "event.json")
        event.write_text(json.dumps({"pull_request": {"labels": [{"name": "critical-fix"}, {"name": "bug"}], "body": "Critical: x"}}))
        os.environ["GITHUB_EVENT_PATH"] = str(event)
        try:
            return pull_request_text()
        finally:
            del os.environ["GITHUB_EVENT_PATH"]


def no_event():
    event = os.environ.pop("GITHUB_EVENT_PATH", None)
    try:
        return pull_request_text()
    finally:
        if event is not None:
            os.environ["GITHUB_EVENT_PATH"] = event


def refused(function):
    try:
        function()
    except Refused:
        return True
    return False


def mutants():
    """Each wrong comparison below is put in place of the real one; the controls must then fail, or they prove nothing."""
    global over, cap_of
    real_over, real_cap = over, cap_of
    wrong = {"cap is exclusive": (operator.ge, real_cap), "over never fails": (lambda after, allowed: False, real_cap),
             "over fails inside the room": (lambda after, allowed: after > allowed - 10, real_cap),
             "room of 1 %": (real_over, lambda level: level * 1010 // 1000), "room rounded up": (real_over, lambda level: -(-level * 1005 // 1000))}
    survivors = []
    for name, (comparison, cap) in wrong.items():
        over, cap_of = comparison, cap
        try:
            if all(held for _, held in controls()):
                survivors.append(name)
        except (IndexError, KeyError):   # a control that cannot even read its result has failed
            pass
        finally:
            over, cap_of = real_over, real_cap
    return survivors


def command_selftest(_arguments):
    results = controls()
    for what, held in results:
        print(f"  {'ok  ' if held else 'FAIL'}  {what}")
    survivors = mutants()
    for name in survivors:
        print(f"  FAIL  mutant survives: {name}")
    print(f"\n{sum(not held for _, held in results) + len(survivors)} failed, {len(results)} controls, 5 mutants")
    return 1 if survivors or not all(held for _, held in results) else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for name, handler in (("measure", command_measure), ("check", command_check), ("freeze", command_freeze)):
        command = commands.add_parser(name)
        command.add_argument("resource", choices=sorted(CAP_FILES))
        command.set_defaults(handler=handler)
        if name == "measure":
            command.add_argument("--json", action="store_true")
        if name == "check":
            command.add_argument("--cap", help="a cap file other than benchmarks/")
        if name == "freeze":
            command.add_argument("--out")
            command.add_argument("--reason", required=True)
            command.add_argument("--at", required=True, help="the main commit the level is measured at")
            command.add_argument("--on", required=True, help="the date")
    commands.add_parser("selftest").set_defaults(handler=command_selftest)
    arguments = parser.parse_args()
    try:
        return arguments.handler(arguments)
    except Refused as why:
        print(f"ceilings: {why}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
