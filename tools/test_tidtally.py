#!/usr/bin/env python3
"""tidtally: the tally's figures and refusals, and the replay's exit on a demoted truth. @req HW-112"""
import contextlib
import io
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tidtally  # noqa: E402

fails = []
INPUTS = tidtally.PACKAGE / "vectors" / "inputs"


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        fails.append(what)


def tid_line(technique="S", fired=True, found="FT6236", at="38/39:38", milliseconds=300, **more):
    return {"t": "tid", "tech": technique, "fired": fired, "found": found, "at": at, "ms": milliseconds, **more}


def export(folder, stem, bodies):
    path = Path(folder) / f"{stem}.jsonl"
    path.write_text("".join(json.dumps({"seq": index, "kind": "probe", "body": body}) + "\n" for index, body in enumerate(bodies)))
    return str(path)


def run(call, *args, **keywords):
    out, errors = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(errors):
        code = call(*args, **keywords)
    return code, out.getvalue(), errors.getvalue()


def tally(paths):
    return run(tidtally.tally, paths, tidtally.PACKAGE)


with tempfile.TemporaryDirectory() as folder:
    plain = [export(folder, name, [{"t": "hello"}]) for name in ("aaaaaaaa", "bbbbbbbb")]
    code, out, _ = tally(plain)
    check(code == 0 and out.startswith("0 tid lines in 2 sessions") and "not measured" in out, "no tid line is said plainly, not printed as zeros")
    check("fired" not in out, "no per-technique figure appears without a tid line")

    one = export(folder, "cccccccc", [tid_line(), tid_line("R", False, None, None, 0), tid_line("S", raw=[{"addr": "0x2c", "bytes": "01 02"}], found=None)])
    two = export(folder, "dddddddd", [tid_line(milliseconds=500, found="FT6236"), tid_line("S", raw=[{"addr": "0x2c", "bytes": "01 02"}], found=None)])
    code, out, _ = tally([one, two])
    row = next(text for text in out.splitlines() if text.startswith("S "))
    check(code == 0 and row.split()[1:5] == ["2", "4", "2", "300"], f"S: 2 sessions, 4 fired, 2 new, median 300 ms ({row.strip()})")
    check("unknown raw answer at 0x2c: 01 02 (2 sessions)" in out, "an unknown answer in two sessions is reported")

    wrong = export(folder, "eeeeeeee", [tid_line(found="FT6236", at="38/39:5d")])
    code, _, errors = tally([wrong])
    check(code == 1 and "not a part at address 0x5d" in errors, "a part named at an address it does not sit at fails the tally")
    unknown = export(folder, "ffffffff", [tid_line(found="NOSUCH1")])
    check(tally([unknown])[0] == 1, "a part the signature table lacks fails the tally")
    broken = export(folder, "99999999", [tid_line(technique="Z")])
    check(tally([broken])[0] == 1, "a tid line outside the schema fails the tally")

    idle = [export(folder, f"1000000{index}", [tid_line(found=None, at=None)]) for index in range(10)]
    check("REMOVE or opt-in: 10 sessions, no new identification" in tally(idle)[1], "ten fired sessions with no identification are named for removal")
    slow = export(folder, "20000000", [tid_line(milliseconds=600)])
    check("median 600 ms" in tally([slow])[1], "a median over 500 ms is named for removal")
    slow_owner = export(folder, "30000000", [tid_line("P", milliseconds=14000, found=None, at=None)])
    check("keep" in tally([slow_owner])[1], "P is held to 15 s of owner time")

    listen = export(folder, "40000000", [tid_line("B", True, "14,15", None, 9000), tid_line("B", False, None, None, 10000)])
    row = next(text for text in tally([listen])[1].splitlines() if text.startswith("B "))
    check(tally([listen])[0] == 0 and row.split()[1:5] == ["1", "1", "1", "9000"] and "keep" in row, f"B: a listen's pins are a string, its person-time is not slow ({row.strip()})")
    check(tally([export(folder, "50000000", [tid_line("B", True, ["14"], None, 9000)])])[0] == 1, "B with a list for found breaks the schema")

    owned = Path(folder) / "owned.md"
    owned.write_text("| Board file | Product | Session | Export | M | R | S | Truth label (DEV) |\n|---|---|---|---|---|---|---|---|\n"
                     "| dlc35010r | Elecrow | a552a3fe-db16-4afc-b66f-7269f478ce45 (2026) | x | m | r | s | labelled 2026-10-16 14:05: dlc35010r, owner_statement |\n"
                     "| esp32-4848s040c | Guition | cdb81b64-0be5-432b-82d9-d313c09c2446 (2026) | x | m | r | s | labelled (glass_confirmed, 2026-10-16) |\n"
                     "| unknown | Seeed | a3623d24-d4bd-44d4-96e0-e25fdf0fc026 (2026) | x | m | r | s | not labelled: owner to confirm |\n")
    labels = tidtally.owned_labels(owned)
    check(list(labels.values()) == ["dlc35010r", "esp32-4848s040c"], f"owned.md labels read from the label cell or the board file ({labels})")

    def fake(demote):
        def rank(record, lines):
            hit = any(line.get("t") == "tid" for line in lines)
            order = ["other", "dlc35010r"] if hit and demote else ["dlc35010r", "other"]
            return [{"id": name, "names": [name]} for name in order]
        return rank
    record = {"t": "fp", "chip": "ESP32-S3"}
    shown = export(folder, "a552a3fe", [record, tid_line()])
    check(run(tidtally.replay, [shown], owned, None, rank=fake(False))[0] == 0, "replay passes when the tid lines change nothing")
    code, out, errors = run(tidtally.replay, [shown], owned, None, rank=fake(True))
    check(code == 1 and "ranks lower" in errors and "1>2" in out, "replay exits 1 when a labelled truth ranks lower with the tid lines")
    unlabelled = export(folder, "a3623d24", [record, tid_line()])
    check(run(tidtally.replay, [unlabelled], owned, None, rank=fake(True))[0] == 0, "an unlabelled session cannot be demoted")

    owner = json.loads((INPUTS / "owner_dlc35010r.json").read_text())
    real = export(folder, "a552a3fe", [*owner["lines"], owner["record"]])
    code, out, _ = run(tidtally.replay, [real], owned, tidtally.PACKAGE)
    check(code == 0 and "dlc35010r" in out and "1>1" in out, "the real ranker puts the labelled dlc35010r first from the saved owner inputs")

print("FAIL" if fails else "ok", f"- {len(fails)} failed" if fails else "")
sys.exit(1 if fails else 0)
