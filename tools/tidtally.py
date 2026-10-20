#!/usr/bin/env python3
"""tidtally - what each identification technique earned, from saved session exports. @req HW-113

    tidtally.py tally EXPORT...                       per technique: sessions, fired, new identifications, median ms, the recurring unknown raw answers
    tidtally.py replay --owned owned.md EXPORT...     the ranker over the exports and the host truths, `tid` lines kept and removed

An export is a session's `.jsonl` (one `{"kind", "body"}` row per line). A `tid` line is
`{"t":"tid","tech":S|R|W|P|G|B|aux|usb|display_id,"fired":bool,"found":str|null,"ms":N}` with `verdict`, `at` ("38/39:38", "cs33")
and `raw` ([{"addr":"0x38","bytes":"01 02"}], the answers no part claims) optional. `found` at a stated address must be a part
the signature table (i2c_parts.json) holds at that address. `replay` calls lumilang-tools' board_rank.py and the host
simulation's `backtest golden`; it ranks nothing itself. Exit 1: a malformed or inconsistent line, an unreadable input,
or a labelled truth that ranks lower after. Exit 2: nothing to read. Rule: research/match-failures.md.
"""
import argparse
import json
import re
import statistics
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "lumilang-tools" / "packages" / "board-fingerprint"
BACKTEST_DIRECTORY = ROOT / "probe" / "test" / "host"
TECHNIQUES = ("S", "R", "W", "P", "G", "B", "aux", "usb", "display_id")
VERDICTS = ("match", "contradiction", "no_answer")
TRUTHS = {"lumip_t_display_s3": "esp32s3", "lumip_gt911_s3": "esp32s3", "lumip_expander_s3": "esp32s3", "lumip_esp32_classic": "esp32"}
REMOVE_SESSIONS = 10
SLOW_MILLISECONDS = {"P": 15000, "B": 60000}
SLOW_DEFAULT = 500
BUS_ADDRESS = re.compile(r"^\d+/\d+:([0-9a-f]+)$")


def read_export(path):
    """The probe bodies of one export; a line that is not JSON is a problem, not a skip."""
    bodies = []
    try:
        texts = Path(path).read_text().splitlines()
    except OSError as problem:
        raise SystemExit(f"tidtally: {problem}") from None
    for number, text in enumerate(texts, 1):
        if not text.strip():
            continue
        try:
            row = json.loads(text)
            if row.get("kind") == "probe" and isinstance(row["body"], dict):
                bodies.append((number, row["body"]))
        except (ValueError, KeyError, AttributeError) as problem:
            raise SystemExit(f"tidtally: {path}:{number}: not an export row ({problem})") from None
    return bodies


def part_matches(row_part, found):
    for token in re.findall(r"[A-Za-z0-9]+", row_part):
        if re.match(token.replace("x", ".").replace("X", "."), found, re.IGNORECASE):
            return True
    return False


def consistency_problem(line, parts):
    """The part a touch technique names must sit at the address it stated."""
    stated = BUS_ADDRESS.match(line.get("at") or "")
    if not (stated and line["found"] and line["tech"] in ("S", "R", "W", "G")):
        return None
    rows = [row for row in parts if part_matches(row["part"], line["found"])]
    if not rows:
        return f"found {line['found']} is no part in the signature table"
    if not any(stated.group(1) in row["addresses"] for row in rows):
        return f"found {line['found']} is not a part at address 0x{stated.group(1)}"
    return None


def schema_problem(line):
    if line.get("tech") not in TECHNIQUES:
        return f"tech {line.get('tech')!r} is none of {'|'.join(TECHNIQUES)}"
    if not isinstance(line.get("fired"), bool):
        return "fired is not a boolean"
    milliseconds = line.get("ms")
    if isinstance(milliseconds, bool) or not isinstance(milliseconds, (int, float)) or milliseconds < 0:
        return "ms is not a non-negative number"
    if not (line.get("found") is None or isinstance(line["found"], str)):
        return "found is neither a string nor null"
    if line.get("verdict") is not None and line["verdict"] not in VERDICTS:
        return f"verdict {line['verdict']!r} is none of {'|'.join(VERDICTS)}"
    raw = line.get("raw", [])
    if not (isinstance(raw, list) and all(isinstance(item, dict) and {"addr", "bytes"} <= set(item) for item in raw)):
        return "raw is not a list of {addr, bytes}"
    return None


def collect(paths, parts):
    """(session, line) pairs and the problems; a session is an export's file stem."""
    lines, problems = [], []
    for path in paths:
        session = Path(path).stem
        for number, body in read_export(path):
            if body.get("t") != "tid":
                continue
            problem = schema_problem(body) or consistency_problem(body, parts)
            if problem:
                problems.append(f"{path}:{number}: {problem}")
            else:
                lines.append((session, body))
    return lines, problems


def rule_verdict(technique, rows):
    fired = [line for _, line in rows if line["fired"]]
    sessions = {session for session, line in rows if line["fired"]}
    found = {session for session, line in rows if line["fired"] and line["found"]}
    if not fired:
        return "no data"
    median = statistics.median(line["ms"] for line in fired)
    if median > SLOW_MILLISECONDS.get(technique, SLOW_DEFAULT):
        return f"REMOVE or opt-in: median {median:g} ms"
    if len(sessions) >= REMOVE_SESSIONS and not found:
        return f"REMOVE or opt-in: {len(sessions)} sessions, no new identification"
    return f"keep ({len(sessions)}/{REMOVE_SESSIONS} sessions)"


def recurring_raw(lines):
    seen = defaultdict(set)
    for session, line in lines:
        for item in line.get("raw", []):
            seen[(item["addr"], item["bytes"])].add(session)
    return sorted((key, len(sessions)) for key, sessions in seen.items() if len(sessions) >= 2)


def print_tally(lines, session_count):
    print(f"{len(lines)} tid lines in {session_count} sessions")
    if not lines:
        print("not measured: no export carries a tid line, so no figure below exists")
        return
    by_technique = defaultdict(list)
    for session, line in lines:
        by_technique[line["tech"]].append((session, line))
    print(f"{'technique':<11}{'sessions':>9}{'fired':>7}{'new':>5}{'median ms':>11}  rule")
    for technique in TECHNIQUES:
        rows = by_technique.get(technique)
        if not rows:
            continue
        fired = [line for _, line in rows if line["fired"]]
        median = f"{statistics.median(line['ms'] for line in fired):g}" if fired else "-"
        new = sum(1 for line in fired if line["found"])
        print(f"{technique:<11}{len({name for name, _ in rows}):>9}{len(fired):>7}{new:>5}{median:>11}  {rule_verdict(technique, rows)}")
    for (address, payload), count in recurring_raw(lines):
        print(f"unknown raw answer at {address}: {payload} ({count} sessions)")


def tally(paths, package):
    parts = json.loads((Path(package) / "i2c_parts.json").read_text())["parts"]
    lines, problems = collect(paths, parts)
    for problem in problems:
        print(f"tidtally: {problem}", file=sys.stderr)
    print_tally(lines, len(paths))
    return 1 if problems else 0


def owned_labels(path):
    """session uuid -> labelled board, from owned.md's table (the board file column when the label cell names only the source)."""
    labels = {}
    for text in Path(path).read_text().splitlines():
        cells = [cell.strip() for cell in text.strip().strip("|").split("|")]
        session = re.search(r"[0-9a-f]{8}-[0-9a-f-]{27}", text)
        if not (text.startswith("|") and session and len(cells) >= 3):
            continue
        named = re.search(r"labelled \d{4}-[\d-]+ [\d:]+: ([\w-]+)", cells[-1])
        if named:
            labels[session.group(0)] = named.group(1)
        elif cells[-1].startswith("labelled ("):
            labels[session.group(0)] = cells[0].split()[0]
    return labels


def load_ranker(package):
    """The package's own board_rank.py as (record, lines) -> candidates."""
    sys.path.insert(0, str(Path(package) / "python"))
    import board_rank
    import fingerprint_data
    fingerprint_data.ensure()
    corpus = json.loads((Path(package) / "corpus.json").read_text())

    def rank(record, lines):
        ranked = board_rank.rank_pin_maps(board_rank.inventory_from_record(record, None, lines), corpus)
        return [{"id": row["id"], "names": [row["id"], *row.get("also_known_as", [])]} for row in ranked["candidates"]]
    return rank


def rank_of(candidates, label):
    for position, row in enumerate(candidates, 1):
        if label in row["names"]:
            return position
    return None


def worse(before, after):
    return before is not None and (after is None or after > before)


def compare(rank, name, bodies, label):
    """Rank the last `fp` record with the `tid` lines removed (before) and kept (after)."""
    records = [body for body in bodies if body.get("t") == "fp"]
    if not records:
        raise SystemExit(f"tidtally: {name}: no fp record, nothing to rank")
    others = [body for body in bodies if body is not records[-1]]
    before = rank(records[-1], [body for body in others if body.get("t") != "tid"])
    after = rank(records[-1], others)
    row = {"name": name, "label": label, "tid": sum(1 for body in others if body.get("t") == "tid"),
           "top_before": before[0]["id"] if before else None, "top_after": after[0]["id"] if after else None}
    row["rank_before"], row["rank_after"] = (rank_of(before, label), rank_of(after, label)) if label else (None, None)
    return row


def host_truths(backtests):
    """Each truth's console as the page reads it: the simulation's `backtest golden`, built for the truth's chip."""
    for name, target in TRUTHS.items():
        run = subprocess.run([str(backtests[target]), "golden", name], capture_output=True, text=True)
        if run.returncode:
            raise SystemExit(f"tidtally: backtest golden {name} exited {run.returncode}")
        yield name, [json.loads(text) for text in run.stdout.splitlines() if text.startswith("{")]


def print_replay(rows):
    print(f"{'input':<22}{'label':<24}{'tid':>4}  {'top before':<24}{'top after':<24}{'rank':>8}")
    for row in rows:
        shown = f"{row['rank_before'] or 'off'}>{row['rank_after'] or 'off'}" if row["label"] else "-"
        print(f"{row['name']:<22}{row['label'] or '(none)':<24}{row['tid']:>4}  {row['top_before'] or '-':<24}{row['top_after'] or '-':<24}{shown:>8}")
    labelled = [row for row in rows if row["label"]]
    first = [sum(1 for row in labelled if row[key] == 1) for key in ("rank_before", "rank_after")]
    print(f"labelled truth ranked first: before {first[0]} of {len(labelled)}, after {first[1]} of {len(labelled)}")
    if not any(row["tid"] for row in rows):
        print("no input carries a tid line and the ranker reads none yet: before equals after by construction (the baseline)")


def replay(paths, owned, package, rank=None, backtests=None):
    rank = rank or load_ranker(package)
    labels = owned_labels(owned)
    rows = []
    for path in paths:
        full = next((session for session in labels if session.startswith(Path(path).stem)), None)
        rows.append(compare(rank, Path(path).stem, [body for _, body in read_export(path)], labels.get(full)))
    if backtests:
        rows += [compare(rank, name, bodies, None) for name, bodies in host_truths(backtests)]
    print_replay(rows)
    demoted = [row["name"] for row in rows if row["label"] and worse(row["rank_before"], row["rank_after"])]
    if demoted:
        print(f"tidtally: a labelled truth ranks lower with the tid lines: {', '.join(demoted)}", file=sys.stderr)
    return 1 if demoted else 0


def build_backtests():
    built = {"esp32s3": "build/backtest", "esp32": "build/esp32/backtest"}
    for target, goal in built.items():
        run = subprocess.run(["make", "-C", str(BACKTEST_DIRECTORY), "-j4", f"TARGET={target}", goal], capture_output=True, text=True)
        if run.returncode:
            raise SystemExit(f"tidtally: building the host simulation for {target} failed:\n{run.stderr[-600:]}")
    return {target: BACKTEST_DIRECTORY / goal for target, goal in built.items()}


def main(argv=None):
    parser = argparse.ArgumentParser(prog="tidtally.py", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("tally", "replay"):
        command = commands.add_parser(name)
        command.add_argument("exports", nargs="+", help="session export .jsonl files")
        command.add_argument("--package", default=PACKAGE, help="lumilang-tools' board-fingerprint directory (default: the submodule)")
    commands.choices["replay"].add_argument("--owned", required=True, help="owned.md, the labelled truth per session")
    commands.choices["replay"].add_argument("--no-truths", action="store_true", help="skip the host truths (no cc needed)")
    args = parser.parse_args(argv)
    if args.command == "tally":
        return tally(args.exports, args.package)
    return replay(args.exports, args.owned, args.package, backtests=None if args.no_truths else build_backtests())


if __name__ == "__main__":
    sys.exit(main())
