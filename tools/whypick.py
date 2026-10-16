#!/usr/bin/env python3
"""
whypick — a recorded setup session told in plain English, step by step.

@req DEV-37

    tools/whypick.py <session.jsonl>    # the story on stdout
    tools/whypick.py --selftest         # the fixture, planted secrets, no network

Reads a DEV setup session export: a `{"session": ...}` line, then one trace
row per line (`probe`, `ranked`, `candidate`, `choice`, `ledger`, `ai`,
`attempt`). A step starts at each `choice` row and holds what follows until the
next one. It says what the probe measured, which boards were offered and the
matcher's explain (SRV-63), why the page took the step (SRV-64), what the owner
was asked and answered, and how the candidate order moved. A ranking, offer or
choice with no recorded reason says `no reason recorded` and marks its step.

Everything printed is redacted: MAC and IP addresses, Wi-Fi names and
passwords, tokens. Unreadable input exits 2 with the cause on stderr.
"""
import argparse
import json
import re
import sys
from pathlib import Path

FIXTURE = Path(__file__).resolve().parent / "whypick_fixture.jsonl"
NO_REASON = "no reason recorded"
SECRETS = (
    (re.compile(r"\b(?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}\b"), "<mac>"),
    (re.compile(r"\b(?:\d{1,3}\.){3}\d{1,3}\b"), "<ip>"),
    (re.compile(r"\beyJ[\w-]{8,}\.[\w-]{8,}\.[\w-]*"), "<token>"),
    (re.compile(r"(?i)\b(bearer|basic)\s+[\w.~+/=-]{8,}"), r"\1 <token>"),
    (re.compile(r"""(?i)\b(ssid|psk|pass(?:word|phrase)?|token|secret|api[_-]?key)(["']?\s*[=:]\s*)("[^"]*"|'[^']*'|\S+)"""), r"\1\2<redacted>"),
    (re.compile(r"(?i)\b(wi-?fi|network)\s+(?:named\s+)?[\"'][^\"']+[\"']"), r"\1 <redacted>"),
    (re.compile(r"\b[0-9A-Fa-f]{40,}\b"), "<token>"),
)
LEAKS = ("AA:BB:CC:DD:EE:FF", "192.168.1.20", "HomeNet", "hunter2", "planted-secret-0123456789")


class Unreadable(Exception):
    pass


def redact(text):
    for pattern, replacement in SECRETS:
        text = pattern.sub(replacement, text)
    return text


def load_export(path):
    """(session header, rows by seq); raises Unreadable with the cause."""
    try:
        text = Path(path).read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as problem:
        raise Unreadable(f"cannot read {path}: {problem}") from problem
    header, rows = {}, []
    for line_number, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        try:
            row = json.loads(line)
        except ValueError as problem:
            raise Unreadable(f"{path} line {line_number} is not JSON: {problem}") from problem
        if isinstance(row, dict) and isinstance(row.get("session"), dict):
            header = row["session"]
        elif isinstance(row, dict) and isinstance(row.get("body"), dict) and "kind" in row:
            rows.append(row)
        else:
            raise Unreadable(f"{path} line {line_number} is neither a session header nor a trace row")
    if not rows:
        raise Unreadable(f"{path} holds no trace rows")
    return header, sorted(rows, key=lambda row: row.get("seq", 0))


class Step:
    def __init__(self, title):
        self.title = title
        self.lines = []
        self.missing = False
        self.scans = []

    def say(self, text):
        self.lines.append(text)

    def say_once(self, text):
        if text not in self.lines:
            self.lines.append(text)

    def lack(self, text):
        self.lines.append(f"{text}: {NO_REASON}.")
        self.missing = True


def measure_silicon(body, step):
    flash = body.get("flash") or {}
    chip = body.get("chip")
    if chip:
        memory = f"{flash['mb']} MB flash" if flash.get("mb") else "flash size unknown"
        step.say(f"Read the chip: {chip}, {body.get('cores', '?')} cores, {memory}.")


def measure_adc(body, step):
    step.say(f"Checked the ADC reference pin: {body.get('mv_dn')} mV pulled down, {body.get('mv_up')} mV pulled up, evidence {body.get('evidence')}.")


def show_lamp(body, step):
    step.say(f"Lit the lamp for {body.get('map')}; the owner saw: {body.get('answer')}.")


def show_draw(body, step):
    step.say(f"Drew the {body.get('pattern')} pattern; the owner saw: {body.get('answer')}.")


def show_panel(body, step):
    step.say(f"The panel came up: {body.get('size')} {body.get('controller')} on {body.get('bus')}.")


def show_ask(body, step):
    step.say_once(f"Asked the owner: {body.get('id')}.")


def show_answer(body, step):
    step.say(f"The owner answered {body.get('id')}: {body.get('value')}.")


def show_consent(body, step):
    step.say(f"Consent to drive {body.get('board')}: {body.get('answer')}.")


def show_setup(body, step):
    step.say(f"Stored the configuration for {body.get('id')} and restarted into it.")


PROBE_HANDLERS = {"fp": measure_silicon, "board": measure_silicon, "charac_adc": measure_adc, "lamp": show_lamp,
                  "draw": show_draw, "panel": show_panel, "ask": show_ask, "answer": show_answer,
                  "consent": show_consent, "setup": show_setup}


def on_probe(body, story):
    kind = body.get("t")
    if kind == "i2cscan":
        story.step.scans.append(body.get("outcome", "?"))
    elif kind in PROBE_HANDLERS:
        PROBE_HANDLERS[kind](body, story.step)


def order_of(body):
    return [candidate.get("id") for candidate in sorted(body.get("candidates") or [], key=lambda candidate: candidate.get("rank", 0))]


def describe_move(order, previous):
    if previous is None:
        return "First ranking: " + ", ".join(f"{place} {name}" for place, name in enumerate(order[:5], 1)) + f" ({len(order)} offered)."
    moves = [f"{name} {previous.index(name) + 1} -> {place}" for place, name in enumerate(order[:5], 1) if name in previous and previous.index(name) + 1 != place]
    new = [name for name in order[:5] if name not in previous]
    if not moves and not new:
        return None
    return "Order changed: " + "; ".join(moves + [f"{name} entered" for name in new]) + "."


def explain_order(body, explained, step):
    header = (body.get("explain") or {}).get("summary")
    top = explained[0] if explained else {}
    if not (header or top.get("summary")):
        step.lack("Why this order")
        return
    step.say(f"Why this order: {header}." if header else "Why this order:")
    step.lines.extend(f"  {entry['summary']}" for entry in explained[:3] if entry.get("summary"))
    needs = sorted({item.get("needs") for item in top.get("unmeasured") or [] if item.get("needs")})
    if needs:
        step.say(f"  Not yet measured for the leader: {', '.join(needs)}.")


def on_ranked(body, story):
    order = order_of(body)
    move = describe_move(order, story.order)
    story.order = order
    if move is None:
        story.step.say_once("Ranking re-read; the order is unchanged.")
        return
    story.step.say(move)
    explain_order(body, [candidate.get("explain") or {} for candidate in body.get("candidates") or []], story.step)


def on_candidate(body, story):
    provenance = body.get("provenance") or {}
    explain = provenance.get("explain") or {}
    step = story.step
    step.say(f"Offered {body.get('board')} ({body.get('source')}, rank {body.get('rank')}{'' if body.get('score') is None else ', score ' + str(body['score'])}).")
    if body.get("why"):
        step.say(f"  Reason: {body['why']}")
    if explain.get("summary"):
        step.say(f"  Matcher: {explain['summary']}")
    elif str(provenance.get("via", "")).startswith("probe-rank") or not body.get("why"):
        step.lack("  Matcher explain")


def on_choice(body, story):
    step = Step(f"the page took step '{body.get('step') or body.get('chosen') or 'the fixed order'}'")
    story.steps.append(step)
    story.step = step
    who = {"chooser": "the chooser", "fixed_order": "the fixed order"}.get(body.get("by"), "the page")
    step.say(f"Decided by {who}; the chooser's pick was {body.get('chosen')}.")
    if body.get("rule"):
        step.say(f"  Rule {body.get('why')}: {body['rule']}")
    elif body.get("why"):
        step.lack(f"  Rule code {body['why']}, words")
    else:
        step.lack("  Rule")
    split = body.get("split") or {}
    if split:
        step.say(f"  It splits the shortlist into blocks {split.get('blocks')}; worst block {split.get('worst')}, expected left {split.get('expected_left')}.")
    validator = body.get("validator") or {}
    if validator.get("ok") is False:
        step.say(f"  The validator refused it: {validator.get('reason')}.")
    for beaten in (body.get("beat") or [])[:3]:
        step.say(f"  Beat {beaten.get('id')}: {beaten.get('bits')} bits, {beaten.get('cost_s')} s of the owner's time.")


def on_ledger(body, story):
    rules = [f"{entry.get('rule')} ({len(entry.get('ids') or [])})" for entry in body.get("excluded") or []]
    story.step.say("Ruled out boards by rule: " + (", ".join(rules[:5]) or "none") + ".")


def on_model_call(body, story):
    story.step.say(f"AI call ({body.get('kind')}): {body.get('status')}{', ' + body['reason'] if body.get('reason') else ''}.")


def on_attempt(body, story):
    seen = ", ".join(f"{item.get('kind')}={item.get('value')}" for item in body.get("observations") or [])
    story.step.say(f"Tried a setup line: {body.get('verdict')}{'; the owner saw ' + seen if seen else ''}.")


ROW_HANDLERS = {"probe": on_probe, "ranked": on_ranked, "candidate": on_candidate, "choice": on_choice,
                "ledger": on_ledger, "ai": on_model_call, "attempt": on_attempt}


class Story:
    def __init__(self):
        self.step = Step("the probe's first look")
        self.steps = [self.step]
        self.order = None


def flush_scans(step):
    if step.scans:
        counts = {outcome: step.scans.count(outcome) for outcome in sorted(set(step.scans))}
        step.lines.insert(0, f"Scanned {len(step.scans)} I2C pin pairs: " + ", ".join(f"{count} {outcome}" for outcome, count in counts.items()) + ".")


def outcome_of(header, rows):
    parts = [f"session state {header.get('state', 'unknown')}"]
    detection = header.get("detection") or {}
    if detection.get("best"):
        parts.append(f"best match {detection['best']} ({detection.get('decision')})")
    verdicts = [row["body"].get("verdict") for row in rows if row["kind"] == "attempt"]
    if verdicts:
        parts.append(f"{len(verdicts)} setup line(s) tried, the last {verdicts[-1]}")
    stored = [row["body"].get("id") for row in rows if row["kind"] == "probe" and row["body"].get("t") == "setup"]
    if stored:
        parts.append(f"configuration stored for {stored[-1]}")
    return "Outcome: " + "; ".join(parts) + "."


def tell(header, rows):
    story = Story()
    for row in rows:
        handler = ROW_HANDLERS.get(row["kind"])
        if handler:
            handler(row["body"], story)
    out = [f"Session {str(header.get('id', 'unknown'))[:8]}: origin {header.get('origin', 'unknown')}, state {header.get('state', 'unknown')}."]
    for number, step in enumerate(story.steps):
        flush_scans(step)
        out.append("")
        out.append(f"Step {number}: {step.title}" + (" [reason missing]" if step.missing else ""))
        out.extend(f"  {line}" for line in step.lines)
    gaps = sum(step.missing for step in story.steps)
    out.extend(["", outcome_of(header, rows), f"{gaps} of {len(story.steps)} steps have {NO_REASON}."])
    return redact("\n".join(out))


def selftest():
    """Break-and-catch: the fixture must show both reasons and the missing mark, and leak nothing."""
    text = tell(*load_export(FIXTURE))
    leaks = [secret for secret in LEAKS if secret in text]
    wanted = ("rank-explain says", "ruled out", f"Rule code drive_only, words: {NO_REASON}", "[reason missing]", "Order changed", "Beat lamp")
    absent = [phrase for phrase in wanted if phrase not in text]
    if leaks or absent:
        print(f"selftest FAILED: leaked {leaks}, missing {absent}", file=sys.stderr)
        return 1
    print("selftest ok")
    return 0


def main():
    parser = argparse.ArgumentParser(description="Tell a recorded DEV setup session in plain English.")
    parser.add_argument("export", nargs="?", help="session export, one JSON row per line")
    parser.add_argument("--selftest", action="store_true", help="run the fixture with planted secrets; no network")
    arguments = parser.parse_args()
    if arguments.selftest:
        return selftest()
    if not arguments.export:
        parser.error("give a session export file or --selftest")
    try:
        print(tell(*load_export(arguments.export)))
    except Unreadable as problem:
        print(f"whypick: {problem}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
