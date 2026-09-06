#!/usr/bin/env python3
"""benchcheck — is this benchmark record one somebody else could argue with?

`MEASURING.md` at the root of this tree is the doctrine and the argument for
every field; this program enforces the half of it a machine can see.

What it can check is that a judgement was not omitted by accident: that every
required field is present and is not still the placeholder `benchmarks/
TEMPLATE.yml` shipped, that a record with no figure says it could not be
measured rather than leaving a reader to read the absence as zero, that a
`none` answer to `baseline` or `rederived_by` carries a reason, and that every
requirement id in `cites` resolves in `requirements.yml` — so that changing a
number surfaces the decisions resting on it, the way `reqtrace impact` already
does for code.

What it cannot check is whether any of it is true. It cannot tell a real
`boundary` from a plausible sentence, cannot tell whether the
`negative_control` was run, and cannot tell an honest `error_sources` from an
empty gesture. Those fields are prose because the failures they answer are
judgements, and this program does not pretend otherwise.

    benchcheck check          every record in benchmarks/
    benchcheck show <id>      one record, as parsed
    benchcheck selftest       break a good record eight ways and confirm each
                              one is caught

`selftest` is here rather than in a test file because MEASURING.md's own rule
applies to this program before anything else: a harness must be shown able to
fail before a pass from it counts, and `check` passed the worked example on the
first run, which is exactly what the three broken passes in case four also did.

Exit status: 0 every record is well-formed, 1 at least one is not, 2 the
question could not be asked (no benchmarks/, no records, no register to resolve
`cites` against). 2 is deliberately not 0, for the reason idfcheck.py gives:
"I could not check" and "I checked and it is fine" are different answers and CI
should be able to tell them apart.

@req MEA-1
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BENCH = ROOT / "benchmarks"
TEMPLATE = BENCH / "TEMPLATE.yml"
REG = ROOT / "requirements.yml"

# Every field MEASURING.md argues for. A record missing one of these is not a
# stricter record with a gap in it; it is the bare integer this whole exercise
# exists to stop travelling.
REQUIRED = ("id", "title", "taken", "by", "why", "measured", "unit",
            "boundary", "outcome", "value", "unmeasurable_because", "baseline",
            "where", "how", "negative_control", "doubt", "invalidated_by",
            "rederived_by", "committed_because", "cites", "artifacts")
BLOCKS = {"where": ("host", "target", "toolchain", "tree", "config", "asserted"),
          "doubt": ("confidence", "assumed", "not_controlled", "error_sources")}

OUTCOMES = ("measured", "could-not-measure")
CONFIDENCE = ("high", "medium", "low")

# Fields whose answer may be negative, but only with a reason after it.
# Deciding there is no baseline is a different act from forgetting to look.
MAY_BE_NONE = ("baseline", "rederived_by")

PLACEHOLDER = "TODO"


# --- the same deliberately small YAML reader reqtrace.py and idfcheck.py have,
# --- for the same reason: nothing in this tree's images ships PyYAML, and a
# --- check that cannot run in the lab it is about is no check.
def load_record(path):
    """A record as {key: str} with the two nested blocks as {key: {sub: str}}."""
    out, key, sub, buf, block = {}, None, None, [], None

    def flush():
        nonlocal key, sub, buf
        if key and buf:
            text = " ".join(x.strip() for x in buf).strip()
            if sub:
                out[key][sub] = text
            else:
                out[key] = text
        buf = []

    for raw in path.read_text().splitlines():
        if raw.lstrip().startswith("#"):
            continue
        m = re.match(r"^([a-z_]+):\s*(.*)$", raw)
        if m:                                     # a top-level key
            flush()
            key, sub, block = m.group(1), None, None
            v = m.group(2).strip()
            if key in BLOCKS and not v:
                out[key], block = {}, key
            elif v in (">", "|"):
                out[key] = ""
            elif v.startswith("["):
                out[key] = [x.strip() for x in v.strip("[]").split(",") if x.strip()]
            else:
                out[key] = v
            continue
        if block and re.match(r"^  [a-z_]+:", raw):
            flush()
            sm = re.match(r"^  ([a-z_]+):\s*(.*)$", raw)
            sub = sm.group(1)
            v = sm.group(2).strip()
            out[block][sub] = "" if v in (">", "|") else v
            key = block
            continue
        if raw.strip() and key:                   # a folded continuation line
            buf.append(raw)
    flush()
    return out


def register_ids():
    """Every id the register defines - through reqtrace's loader, because the
    register is several files and only the loader knows which (REG-1); a
    scan of the root file's `- id:` lines would miss an included one."""
    if not REG.exists():
        return None
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import reqtrace
    return {r["id"] for r in reqtrace.load_register()}


def values(rec):
    """Every leaf string in a record, with the path that reaches it."""
    for k, v in rec.items():
        if isinstance(v, dict):
            for sk, sv in v.items():
                yield f"{k}.{sk}", sv
        elif isinstance(v, list):
            yield k, " ".join(v)
        else:
            yield k, v


def check_record(path, rec, ids, is_template):
    """Complaints about one record, as a list of strings."""
    bad = []

    for f in REQUIRED:
        if f not in rec:
            bad.append(f"missing required field `{f}`")
    for b, subs in BLOCKS.items():
        if isinstance(rec.get(b), dict):
            for s in subs:
                if s not in rec[b]:
                    bad.append(f"`{b}` is missing `{s}`")
        elif b in rec:
            bad.append(f"`{b}` must be a block with {', '.join(subs)}")

    # The template is the skeleton: it must carry every field and nothing but
    # placeholders. Checking it here is what stops the template and this
    # program drifting apart while both look fine on their own.
    if is_template:
        for name, v in values(rec):
            if PLACEHOLDER not in str(v) and name != "unmeasurable_because":
                bad.append(f"`{name}` in the template is not a placeholder — "
                           f"the skeleton must not carry an answer")
        return bad

    for name, v in values(rec):
        if PLACEHOLDER in str(v):
            bad.append(f"`{name}` is still the template placeholder")
        elif not str(v).strip():
            bad.append(f"`{name}` is empty")

    if rec.get("id") and rec["id"] != path.stem:
        bad.append(f"`id` is {rec['id']} but the file is {path.name} — "
                   f"a record is cited by its filename")

    outcome = rec.get("outcome", "")
    if outcome not in OUTCOMES:
        bad.append(f"`outcome` is {outcome!r}, not one of {', '.join(OUTCOMES)}")
    elif outcome == "measured":
        if str(rec.get("value", "")).strip().lower() in ("", "none"):
            bad.append("`outcome: measured` with no `value` — say "
                       "`could-not-measure` rather than leaving a reader to "
                       "read the absence as zero")
    else:
        if str(rec.get("value", "")).strip().lower() != "none":
            bad.append("`outcome: could-not-measure` but `value` carries a figure")
        if str(rec.get("unmeasurable_because", "")).strip().lower() in ("", "n/a"):
            bad.append("`outcome: could-not-measure` with no "
                       "`unmeasurable_because` — say what was in the way")

    conf = str(rec.get("doubt", {}).get("confidence", "")).strip()
    head = re.split(r"[\s,;:—-]", conf, maxsplit=1)[0].lower()
    if head not in CONFIDENCE:
        bad.append(f"`doubt.confidence` opens with {head!r}; it is a verdict, "
                   f"one of {', '.join(CONFIDENCE)}, followed by the reason")
    elif len(conf) - len(head) < 12:
        bad.append("`doubt.confidence` states a verdict with no reason after it")

    for f in MAY_BE_NONE:
        v = str(rec.get(f, "")).strip()
        if v.lower().startswith("none") and len(v) < 20:
            bad.append(f"`{f}` answers `none` with no reason — deciding there "
                       f"is none is a different act from not looking")

    cites = rec.get("cites") or []
    if not isinstance(cites, list) or not cites:
        bad.append("`cites` is empty — a record exists because a decision leans "
                   "on the number; name it, or leave this in ~/research/")
    else:
        for c in cites:
            if c not in ids:
                bad.append(f"`cites` names {c}, which requirements.yml "
                           f"does not define")
    return bad


def cmd_check(_args):
    if not BENCH.is_dir():
        print(f"could not ask: no {BENCH.relative_to(ROOT)}/ directory")
        return 2
    ids = register_ids()
    if ids is None:
        print("could not ask: no requirements.yml to resolve `cites` against")
        return 2
    records = sorted(BENCH.glob("*.yml"))
    if not records:
        print(f"could not ask: no records in {BENCH.relative_to(ROOT)}/")
        return 2

    bad = 0
    for path in records:
        complaints = check_record(path, load_record(path), ids,
                                  path.name == TEMPLATE.name)
        if complaints:
            bad += 1
            print(f"\n{path.relative_to(ROOT)}:")
            for c in complaints:
                print(f"  {c}")
    if bad:
        print(f"\n{bad} of {len(records)} record(s) are not well-formed")
        return 1
    print(f"ok — {len(records)} record(s), every field answered, "
          f"every citation resolves")
    return 0


def cmd_selftest(_args):
    """Break a known-good record one way at a time; each break must be caught.

    The rule this answers is the one MEASURING.md states about every harness in
    this tree, and this program is a harness. `check` passing on the first run
    is not evidence that it works; it is evidence that it ran."""
    good = BENCH / "wasm-closure-esp32c3.yml"
    ids = register_ids()
    if not good.exists() or ids is None:
        print("could not ask: need the worked example and the register")
        return 2

    def mutate(fn):
        rec = load_record(good)
        fn(rec)
        return rec

    breaks = [
        ("a required field removed",
         lambda r: r.pop("boundary")),
        ("the template placeholder left in place",
         lambda r: r.update(why=f"{PLACEHOLDER} — say why")),
        ("a figure claimed but absent",
         lambda r: r.update(value="none")),
        ("could-not-measure carrying a figure anyway",
         lambda r: r.update(outcome="could-not-measure")),
        ("a confidence that is not a verdict",
         lambda r: r["doubt"].update(confidence="pretty sure, it looked right")),
        ("a bare `none` for the baseline",
         lambda r: r.update(baseline="none")),
        ("a citation that resolves to nothing",
         lambda r: r.update(cites=["NOSUCH-1"])),
        ("a block field with a sub-field missing",
         lambda r: r["where"].pop("toolchain")),
    ]

    bad = 0
    if check_record(good, load_record(good), ids, False):
        bad += 1
        print("  FAIL  the unmodified record does not pass — the control "
              "itself is broken")
    else:
        print("  ok    the unmodified record passes")
    for what, fn in breaks:
        complaints = check_record(good, mutate(fn), ids, False)
        if complaints:
            print(f"  ok    caught: {what}")
        else:
            bad += 1
            print(f"  FAIL  not caught: {what}")
    if bad:
        print(f"\n{bad} control(s) failed — a pass from `check` means nothing "
              f"until this is green")
        return 1
    print(f"\nok — {len(breaks)} deliberate breaks, all caught")
    return 0


def cmd_show(args):
    path = BENCH / f"{args.id}.yml"
    if not path.exists():
        print(f"could not ask: no record at {path.relative_to(ROOT)}")
        return 2
    for k, v in load_record(path).items():
        if isinstance(v, dict):
            print(f"{k}:")
            for sk, sv in v.items():
                print(f"  {sk}: {sv}")
        else:
            print(f"{k}: {v}")
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd")
    sub.add_parser("check").set_defaults(fn=cmd_check)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    s = sub.add_parser("show")
    s.add_argument("id")
    s.set_defaults(fn=cmd_show)
    args = p.parse_args()
    if not getattr(args, "fn", None):
        p.print_help()
        return 2
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
