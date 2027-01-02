#!/usr/bin/env python3
"""test_cap_python_filter - the JSON filters of an app, against jq itself: every filter the panel takes is one the real jq runs
unchanged, with the same results.

jq_filters.json holds documents and the filters over them, and the filters the panel refuses with what the message names.
Each is run by `jq -c` here and by the panel's own interpreter (test_cap_python_dev.py's session, its `script` case), which
gets every document byte by byte, in random pieces and whole. Then --random makes documents and filters up and compares
those too. Where jq stops with an error the panel raises, after the same results.

    python3 plugin/test/test_cap_python_filter.py [--random N] [--seed S] [--also FILE] [--save FILE]

--also: a JSON list of more [filter, document]. --save: the panel's answers, [filter, document, results, error] each, for a stand-in to
be compared with (private-mcp test/fixtures/app-python/filters.json).

Needs jq (apt-get install jq). @req PLG-193
"""
import argparse
import json
import math
import os
import random
import shutil
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_cap_python_dev as session  # noqa: E402

TABLE = Path(__file__).resolve().parent / "jq_filters.json"
BATCH = 60   # runs in one session: its console holds that much

SCRIPT = """
import json
import lumilang

runs = []
reply = lumilang.http.request("GET", "http://127.0.0.1:%d/filters")
body = b""
piece = reply.read()
while piece:
    body += piece
    piece = reply.read()
state = 12345


def pieces(data, how):
    global state
    at = 0
    while at < len(data):
        if how == "random":
            state = (state * 1103 + 12345) %% 65521
            size = 1 + state %% 40
        else:
            size = 1 if how == "bytes" else len(data)
        yield data[at:at + size]
        at += size


def run(text, document, how):
    found = []
    try:
        stream = lumilang.json.stream(text)
        for piece in pieces(document, how):
            found += stream.feed(piece)
        found += stream.end()
    except Exception as error:
        return found, type(error).__name__ + ": " + str(error)
    return found, None


for number, (text, document) in enumerate(json.loads(body)):
    document = document.encode()
    found, error = run(text, document, "bytes")
    for how in ("random", "whole"):
        again = run(text, document, how)
        if again[1] != error or (error is None and again[0] != found):
            print("DIFFERS", number, how, again)
    for one in found:
        print("RESULT", number, json.dumps(one))
    print("RUN", number, json.dumps(error))
print("FINISHED")
"""


def same(ours, theirs) -> bool:
    """Equal, a number as near as the panel's single-precision float holds it."""
    if isinstance(theirs, bool) or isinstance(ours, bool) or theirs is None or ours is None:
        return ours is theirs
    if isinstance(theirs, (int, float)):
        return isinstance(ours, (int, float)) and math.isclose(ours, theirs, rel_tol=1e-6, abs_tol=1e-30)
    if type(ours) is not type(theirs) or len(ours) != len(theirs):
        return False
    if isinstance(theirs, str):
        return ours == theirs
    if isinstance(theirs, list):
        return all(same(one, other) for one, other in zip(ours, theirs))
    return ours.keys() == theirs.keys() and all(same(ours[key], theirs[key]) for key in theirs)


def jq(text: str, document: str) -> tuple:
    """jq's results, and what it said when it stopped; None for a filter it does not take."""
    run = subprocess.run(["jq", "-c", text], input=document.encode(), capture_output=True)
    if run.returncode not in (0, 5):
        return None, run.stderr.decode()
    return [json.loads(line) for line in run.stdout.decode().splitlines()], run.stderr.decode().strip() or None


def panel(binary: Path, port: str, runs: list) -> list:
    """The panel's (results, error) of each (filter, document)."""
    answers = {}
    for first in range(0, len(runs), BATCH):
        batch = runs[first:first + BATCH]
        session.FIXED["/filters"] = (json.dumps(batch, ensure_ascii=False).encode(), "application/json")
        with tempfile.NamedTemporaryFile("w", suffix=".py") as script:
            script.write(SCRIPT % int(port))
            script.flush()
            done = subprocess.run([str(binary), port, "script"], capture_output=True,
                                  env=dict(os.environ, SCRIPT_FILE=script.name, DEV_DUMP="1"))
        console = done.stdout.decode(errors="replace")
        if done.returncode or "FINISHED" not in console or "DIFFERS" in console:
            sys.exit(f"the session failed or a document in other pieces gave something else:\n{console[-3000:]}\n{done.stderr.decode(errors='replace')[-3000:]}")
        found = []
        for line in console.split("\n"):
            if line.startswith("RESULT "):
                _, number, result = line.split(" ", 2)
                found.append(json.loads(result))
            elif line.startswith("RUN "):
                _, number, error = line.split(" ", 2)
                answers[first + int(number)] = (found, json.loads(error))
                found = []
    return [answers[number] for number in range(len(runs))]


NAMES = ["a", "b", "c", "id", "odd key", "x.y"]


def random_value(chance: random.Random, depth: int):
    kind = chance.random()
    if depth and kind < 0.35:
        return {name: random_value(chance, depth - 1) for name in chance.sample(NAMES, chance.randint(0, 4))}
    if depth and kind < 0.65:
        return [random_value(chance, depth - 1) for _ in range(chance.randint(0, 4))]
    return chance.choice([None, True, False, 0, 7, -3, 2.5, "", "text", "ä \"q\" \\ \n", "0123456789abcdefghij"])


def random_name(chance: random.Random) -> str:
    name = chance.choice(NAMES)
    return f".{name}" if name.isalnum() and chance.random() < 0.8 else chance.choice([f'."{name}"', f'.["{name}"]'])


def random_path(chance: random.Random, elements: float, most=3) -> str:
    path = "".join("[]" if number and chance.random() < elements else random_name(chance) for number in range(chance.randint(1, most)))
    return ".[]" + path if chance.random() < elements else path


def paths_of(value, found: list, path: str, elements: bool, depth=0) -> list:
    """Paths that lead somewhere in this document; with `elements`, through `[]` too."""
    if path:
        found.append(path)
    if isinstance(value, dict) and depth < 4:
        for name, inner in value.items():
            paths_of(inner, found, path + (f".{name}" if name.isalnum() else f'."{name}"'), elements, depth + 1)
    if isinstance(value, list) and elements and depth < 4:
        for inner in value:
            paths_of(inner, found, (path or ".") + "[]", elements, depth + 1)
    return found


def values_at(document, path: str) -> list:
    """What a path of paths_of() leads to."""
    rows = [document]
    for step in path.replace(".\"odd key\"", ".odd_key").replace(".\"x.y\"", ".x_y").replace("[]", ".[]").split("."):
        name = {"odd_key": "odd key", "x_y": "x.y"}.get(step, step)
        if step == "[]":
            rows = [inner for row in rows if isinstance(row, (list, dict)) for inner in (row.values() if isinstance(row, dict) else row)]
        elif step:
            rows = [row.get(name) for row in rows if isinstance(row, dict)]
    return rows


def fitting_filter(chance: random.Random, document) -> str:
    """A filter over names the document has, so that most of these give results."""
    path = chance.choice(paths_of(document, ["."], "", True))
    rows = values_at(document, path)
    if chance.random() < 0.3 or not all(isinstance(row, dict) or row is None for row in rows):
        return path
    fields = []
    for number in range(chance.randint(1, 3)):
        row = chance.choice(rows) if rows else {}
        inner = chance.choice(paths_of(row, [".a"], "", False))
        listed = chance.choice(paths_of(row, [".b"], "", True))
        fields.append(f"f{number}: {inner}" if chance.random() < 0.5 else f"f{number}: [{listed}]" if chance.random() < 0.7 else
                      f"f{number}: [{listed} | {random_object(chance, 0)}]")
    return f"{path} | {{{', '.join(fields)}}}"


def random_object(chance: random.Random, nested: int) -> str:
    fields = []
    for name in chance.sample(NAMES, chance.randint(1, 3)):
        key = name if name.isalnum() else f'"{name}"'
        kind = chance.random()
        if kind < 0.35:
            fields.append(key)
        elif kind < 0.65 or not nested:
            fields.append(f"{key}: {random_path(chance, 0)}")
        else:
            fields.append(f"{key}: [{random_filter(chance, nested - 1)}]")
    return "{" + ", ".join(fields) + "}"


def random_filter(chance: random.Random, nested: int) -> str:
    kind = chance.random()
    if kind < 0.15:
        return random_object(chance, nested)
    path = "." if kind < 0.2 else random_path(chance, 0.45)
    return path if chance.random() < 0.4 else f"{path} | {random_object(chance, nested)}"


def values_of(chance: random.Random, count: int) -> list:
    """Half of the documents are lists of like records, so that a filter often finds something."""
    runs = []
    for _ in range(count):
        if chance.random() < 0.5:
            shape = {name: chance.randint(0, 2) for name in chance.sample(NAMES, 3)}
            rows = [{name: random_value(chance, depth) for name, depth in shape.items() if chance.random() < 0.85} for _ in range(chance.randint(0, 4))]
            document = {chance.choice(NAMES): rows} if chance.random() < 0.5 else rows
        else:
            document = random_value(chance, 4)
        text = random_filter(chance, 2) if chance.random() < 0.3 else fitting_filter(chance, document)
        runs.append((text, json.dumps(document, ensure_ascii=chance.random() < 0.5, indent=chance.choice([None, None, 1]))))
    return runs


def compare(runs: list, answers: list) -> tuple:
    """How many answers are not jq's, how many gave results, and in how many both raise."""
    fails = with_results = raised = 0
    for (text, document), (found, error) in zip(runs, answers):
        wanted, stopped = jq(text, document)
        if wanted is None:
            why = f"jq does not take it: {stopped}"
        elif not same(found, wanted):
            why = f"jq gives {wanted}"
        elif bool(error) != bool(stopped):
            why = f"jq says {stopped}"
        else:
            with_results += bool(wanted)
            raised += bool(stopped)
            continue
        fails += 1
        print(f"  FAIL  {text!r} over {document[:300]!r}: {found} {error}; {why}")
    return fails, with_results, raised


def not_refused(refused: list, answers: list) -> int:
    """How many filters outside this part of jq gave no message that names the part."""
    fails = 0
    for entry, (found, error) in zip(refused, answers):
        if found or not error or not error.startswith("ValueError: json: ") or entry["part"] not in error:
            fails += 1
            print(f"  FAIL  {entry['filter']!r} should be refused naming {entry['part']}: {found} {error}")
    return fails


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--random", type=int, default=600, metavar="N")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--also", type=Path)
    parser.add_argument("--save", type=Path)
    arguments = parser.parse_args()
    if not shutil.which("jq"):
        sys.exit("test_cap_python_filter needs jq, the reference: apt-get install -y jq")
    table = json.loads(TABLE.read_text())
    runs = [(text, group["document"]) for group in table["results"] for text in group["filters"]]
    runs += [tuple(entry) for entry in (json.loads(arguments.also.read_text()) if arguments.also else [])]
    chance = random.Random(arguments.seed)
    made_up = values_of(chance, arguments.random)
    refused = [(entry["filter"], "null") for entry in table["refused"]]

    session.start_ssdp_responders()
    server = session.http.server.ThreadingHTTPServer(("127.0.0.1", 0), session.Server)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = str(server.server_address[1])
    with tempfile.TemporaryDirectory() as temp:
        binary = session.build(Path(temp))
        if not binary:
            return 2
        answers = panel(binary, port, runs + made_up + refused)
    if arguments.save:
        rows = [[*run, *answer] for run, answer in zip(runs + made_up + refused, answers)]
        arguments.save.write_text("[\n" + ",\n".join(json.dumps(row, ensure_ascii=False) for row in rows) + "\n]\n")
    fails, with_results, raised = compare(runs + made_up, answers)
    fails += not_refused(table["refused"], answers[len(runs) + len(made_up):])
    print(f"{'FAIL' if fails else 'ok'}: {len(runs)} filters of the table and {len(made_up)} made up (seed {arguments.seed}) against {subprocess.run(['jq', '--version'], capture_output=True, text=True, check=True).stdout.strip()}, "
          f"{with_results} with results, {raised} where both raise; {len(refused)} refused; {fails} wrong")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
