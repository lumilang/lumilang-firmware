#!/usr/bin/env python3
"""tracestat — a Claude Code session's real cost, from its own Jaeger trace.

    python3 tools/tracestat.py <session-id>          full report
    python3 tools/tracestat.py                        most recent session seen
    python3 tools/tracestat.py <session-id> --json     machine-readable
    python3 tools/tracestat.py <session-id> --tags     also: every call under an
                                                        operation tag (TAG_RULES),
                                                        joined to its transcript
    python3 tools/tracestat.py <session-id> --record   append absolute metrics
                                                        (and, with --tags, per-tag
                                                        totals) to the trend log
    python3 tools/tracestat.py --trend                 recent recorded sessions,
                                                        absolute metrics and tags
    python3 tools/tracestat.py --selftest               pure-function checks,
                                                        no network

WHY THIS EXISTS: every number quoted about "this session was slow because X"
up to 2026-09-16 was found by hand - one Jaeger query, a scratch Python
script, thrown away after. Two real findings came out of doing that once (a
99.7% prompt-cache hit ratio, and two permission-check stalls 24.5s/86.8s
long against a ~10ms-2s norm for the same span type) and neither would be
caught automatically next time without this.

WHAT IT DOES NOT DO: know in advance what kind of anomaly to look for. It
computes a duration distribution (count/total/median/p90/max) per span
operation and flags whatever is a statistical outlier in THIS session's own
data - a call far past its own op's median, not a named problem checked for
by string-matching a tag value. The two anomalies above are what proved the
method works, not a hardcoded list of things to look for; a future session's
real outlier will be a different tag combination and this still finds it.

CACHE HIT RATIO IS CONTEXT, NOT A TARGET. It is reported for the same reason
a stack trace is reported with an error - to help explain a number - and
this file never flags a low or dropping ratio as a regression. Decided
2026-09-16: reducing the total *count* of LLM calls is one of the real
levers here, and succeeding at that legitimately lowers the ratio (each
remaining call carries proportionally more new content relative to
re-sent cached prefix) even as total cost and total time both go down. A
percentage cannot distinguish "worse at caching" from "stopped needing to
ask twice." The absolute numbers below - total LLM calls, total wall-clock
time, and a cost-weighted token total - are what a session is actually
judged against, here and via `--trend` over time.

COST WEIGHTS are approximate relative multipliers on Anthropic's published
per-token-type pricing ratios (cache read far cheaper than a fresh input
token, a cache write somewhat more, an output token substantially more) -
see COST_WEIGHTS below. They exist to make "which token type actually drove
the cost" comparable in one number, not to reproduce an exact invoice.

JAEGER: queries a Jaeger instance's HTTP API directly (default
http://localhost:16686, override with JAEGER_URL).
Generic to any Claude Code session that instance has traces for - nothing
here is display-fleet-specific, and this file has no repo-specific import.
"""
import argparse
import collections
import json
import os
import re
import statistics
import sys
import tempfile
import time
import urllib.parse
import urllib.request
from pathlib import Path

JAEGER = os.environ.get("JAEGER_URL", "http://localhost:16686")
SERVICE = "claude-code"
TREND_LOG = os.path.expanduser("~/research/session-efficiency-log.jsonl")

# Approximate relative unit costs, base input token = 1.0. Not exact pricing -
# see the module docstring. A cache-read token is far cheaper than a fresh
# input token; a cache-creation (write) token costs somewhat more than a
# plain input token; an output token costs substantially more than either.
COST_WEIGHTS = {"input": 1.0, "cache_read": 0.1, "cache_creation": 1.25, "output": 5.0}

# Never flag anything under this, regardless of ratio - a 50ms call that is
# "40x its op's median" is not the kind of thing worth a human's attention.
OUTLIER_MIN_ABS_S = 5.0
# A span at least this many times its own op's median duration is an outlier.
OUTLIER_RATIO = 8.0

TAG_NOISE = {
    "deployment.environment", "internal.span.format", "otel.scope.name",
    "otel.scope.version", "service.namespace", "span.kind", "user.account_id",
    "user.account_uuid", "user.email", "user.id", "organization.id", "k8s.pod",
    "terminal.type", "session.id",
}


def _get(path, **params):
    url = f"{JAEGER}{path}?{urllib.parse.urlencode(params)}"
    with urllib.request.urlopen(url, timeout=30) as r:
        return json.load(r)


def fetch_session(session_id, lookback="24h", limit=2000):
    tags = json.dumps({"session.id": session_id})
    d = _get("/api/traces", service=SERVICE, tags=tags, limit=limit, lookback=lookback)
    return d.get("data", [])


def most_recent_session(lookback="6h"):
    d = _get("/api/traces", service=SERVICE, limit=5, lookback=lookback)
    for t in d.get("data", []):
        for sp in t["spans"]:
            for tg in sp["tags"]:
                if tg["key"] == "session.id":
                    return tg["value"]
    return None


def flatten(traces):
    rows = []
    for t in traces:
        for sp in t["spans"]:
            tags = {tg["key"]: tg["value"] for tg in sp["tags"]}
            rows.append({"op": sp["operationName"], "start": sp["startTime"],
                         "dur_us": sp.get("duration", 0), "tags": tags})
    return rows


def _stats(durs_us):
    durs = sorted(durs_us)
    n = len(durs)
    if not n:
        return {"n": 0, "total_s": 0.0, "median_s": 0.0, "p90_s": 0.0, "max_s": 0.0}
    return {
        "n": n,
        "total_s": sum(durs) / 1e6,
        "median_s": statistics.median(durs) / 1e6,
        "p90_s": durs[min(n - 1, int(n * 0.9))] / 1e6,
        "max_s": durs[-1] / 1e6,
    }


def time_breakdown(rows):
    cats = {}
    for r in rows:
        cats.setdefault(r["op"], []).append(r["dur_us"])
    return {op: _stats(durs) for op, durs in cats.items()}


def find_outliers(rows):
    """Every span whose duration is a statistical outlier against its own
    operation's median in this session - not a check for any named problem.
    Reports the span's full tag set so a reader can spot the shared factor
    (a tag value, a tool name, anything) themselves."""
    by_op = {}
    for r in rows:
        by_op.setdefault(r["op"], []).append(r)
    outliers = []
    for op, group in by_op.items():
        durs = [g["dur_us"] for g in group]
        median_us = statistics.median(durs)
        floor_us = max(OUTLIER_MIN_ABS_S * 1e6, median_us * OUTLIER_RATIO)
        for g in group:
            if g["dur_us"] >= floor_us and g["dur_us"] >= OUTLIER_MIN_ABS_S * 1e6:
                outliers.append({
                    "op": op, "dur_s": g["dur_us"] / 1e6,
                    "median_s": median_us / 1e6,
                    "ratio": (g["dur_us"] / median_us) if median_us else None,
                    "tags": {k: v for k, v in g["tags"].items() if k not in TAG_NOISE},
                })
    outliers.sort(key=lambda o: -o["dur_s"])
    return outliers


# cache_creation spike detection: same outlier method as find_outliers() (ratio
# vs. median + absolute floor), applied to the cache_creation_tokens series of
# llm_request calls specifically, not the general per-op duration series.
CACHE_SPIKE_RATIO = 5.0
CACHE_SPIKE_ABS_FLOOR = 15_000


def find_cache_spikes(rows):
    """A cache_creation_tokens spike with no obvious legitimate cause is worth
    the same attention as a duration outlier - a real cache-invalidation bug
    looks exactly like "nothing changed, yet this call paid full write price."
    Today's ccache fix (PR #607, compiler_check=mtime silently breaking file
    hashes when a plain stat showed nothing changed) is the same failure shape
    on the build side; this is the LLM-prompt-cache analogue.

    A spike is legitimate by default only when it is the FIRST llm_request
    seen (in call order) for its own agent_id - a genuine cold start, the one
    case this session's own real spikes (up to 239,554 tokens, a fork's first
    call) all turned out to be. Anything else that spikes gets reported for a
    human/agent to judge - it may be a legitimate large-file read, but that is
    a judgment call this function does not have enough signal to make safely,
    so it reports rather than silently clearing it.
    """
    llm = sorted([r for r in rows if r["op"] == "claude_code.llm_request"],
                key=lambda r: r["start"])
    values = [int(r["tags"].get("cache_creation_tokens") or 0) for r in llm]
    nonzero = [v for v in values if v > 0]
    if len(nonzero) < 3:
        return []
    median = statistics.median(nonzero)
    floor_v = max(CACHE_SPIKE_ABS_FLOOR, median * CACHE_SPIKE_RATIO)
    seen_agents = set()
    spikes = []
    for r, v in zip(llm, values):
        agent_id = r["tags"].get("agent_id")  # None = the top-level session itself
        cold_start = agent_id not in seen_agents
        seen_agents.add(agent_id)
        if v >= floor_v:
            spikes.append({
                "cache_creation_tokens": v, "session_median_nonzero": median,
                "ratio": (v / median) if median else None,
                "context": r["tags"].get("llm_request.context"),
                "agent_id": agent_id, "start": r["start"],
                "likely_cold_start": cold_start,
            })
    spikes.sort(key=lambda s: (s["likely_cold_start"], -s["cache_creation_tokens"]))
    return spikes


# Adjacent same-leading-command Bash calls within one agent's own call
# sequence: a `cd`/`git`/`gh`/... call immediately followed by another call
# starting with the same command. This harness's Bash tool persists working
# directory and shell state between calls, so the split is very often a pure
# extra round trip, not two things that needed independent observation.
BATCH_MIN_REPEATS = 3


def find_batching_candidates(rows):
    """Groups Bash tool calls by agent_id (None = the top-level session),
    orders each agent's own calls by start time, and counts how often a call
    is immediately followed by another call sharing the same leading command
    (`bash_argv0`). Reports the leading commands most often issued as two (or
    more) separate calls in a row - a structural batching signal, found the
    same way `find_outliers`/`find_cache_spikes` are: by shape, not by a
    hardcoded list of tool names."""
    by_agent = {}
    for r in rows:
        if r["op"] != "claude_code.tool" or r["tags"].get("tool_name") != "Bash":
            continue
        argv0 = r["tags"].get("bash_argv0")
        if not argv0:
            continue
        by_agent.setdefault(r["tags"].get("agent_id"), []).append((r["start"], argv0))

    totals = {}
    adjacent = {}
    for calls in by_agent.values():
        calls.sort(key=lambda c: c[0])
        for _, argv0 in calls:
            totals[argv0] = totals.get(argv0, 0) + 1
        for i in range(len(calls) - 1):
            if calls[i][1] == calls[i + 1][1]:
                adjacent[calls[i][1]] = adjacent.get(calls[i][1], 0) + 1

    candidates = [
        {"argv0": argv0, "total_calls": totals[argv0], "adjacent_repeats": n}
        for argv0, n in adjacent.items() if n >= BATCH_MIN_REPEATS
    ]
    candidates.sort(key=lambda c: -c["adjacent_repeats"])
    return candidates


# First match wins (reports/efficiency/session-252e60d8.md §6c); spans lack the command, so join by tool_use_id.
TAG_RULES = [(tag, re.compile(pattern)) for tag, pattern in [
    ("ci-wait:prgate", r"prgate\.py[^|;&\n]*--wait"),
    ("ci-wait:gh-run-watch", r"gh run watch|until[^;]*gh (run|pr) (view|list|checks)"),
    ("ci:prgate", r"prgate\.py"),
    ("prepush", r"git push|labctl push"),
    ("labctl:close", r"labctl close|labctl rm"),
    ("labctl:portable-tiny", r"labctl portable-tiny"),
    ("labctl:tiny", r"labctl tiny"),
    ("labctl:new", r"labctl new"),
    ("labctl:grow", r"labctl (grow|shrink)"),
    ("labctl:query", r"labctl (ls|df|need)"),
    ("localgate", r"localgate\.py"),
    ("wait:task-output", r"(until|while)[^\n]*tasks/\w+\.output"),
    ("wait:poll", r"\b(until|while)\b[^\n]*\bsleep\b|timeout \d+ bash -c \"(until|while)"),
    ("test:fuzz", r"fuzz_lumilang|fuzz_seq|camp\w*\.sh|triage\.py|test_regress"),
    ("qemu", r"espsim|qemu|qchain"),
    ("build:plugc", r"plugc\.py"),
    ("build:idf", r"idf\.py|ninja|cmake --build|build4\.sh|cl-build"),
    ("test:ffa-npm", r"npm (test|ci|run)|npx tsc"),
    ("test:host", r"harness\.py|pytest|test_\w+\.py|make -C probe/test|render_harness"),
    ("check:reqtrace", r"reqtrace\.py"),
    ("check:reqidcheck", r"reqidcheck\.py"),
    ("check:namecheck", r"namecheck\.py"),
    ("check:other", r"(complexcheck|commentcheck|copycheck|cibudget|doccheck|msgcheck|lumilangcheck|uicheck)\.py"),
    ("review:post", r"code-review|/simplify"),
    ("gh:pr", r"\bgh pr (view|list|comment|edit|ready|merge|create|diff)"),
    ("gh:run-log", r"\bgh run (view|list|rerun)|gh api [^\n]*actions"),
    ("gh:api", r"\bgh (api|issue|release|repo)"),
    ("lab:put-get", r"\blab (put|get)\b"),
    ("lab:git", r"lab sh[^\n]*\bgit (status|log|diff|show|fetch|merge|checkout|add|commit)"),
    ("lab:read", r"lab sh[^\n]*\b(cat|sed -n|grep|head|tail|ls|wc|find)\b"),
    ("lab:sh-other", r"\blab sh\b|kubectl[^\n]*exec"),
    ("git:local", r"\bgit (status|log|diff|show|fetch|grep|rev-parse)"),
    ("read:local", r"^\s*(cat|sed -n|grep|head|tail|ls|wc|find)\b"),
]]
CAP_SECONDS = 595
LONG_REQUEST_SECONDS = 60
CACHE_EXPIRY_IDLE_SECONDS = 300
FREQUENT_PER_SESSION = 20
FREQUENT_PER_AGENT = 5
TWO_WORD_VERBS = {"git", "gh", "python3", "python", "labctl", "kubectl", "bash", "make", "npm", "lab"}
LEADING_NOISE = re.compile(r"^\s*(?:(?:export\s+)?\w+=\S*\s*(?:;|&&)?\s*|cd\s+[^;&]*?(?:&&|;)\s*)")
LAB_SHELL = re.compile(r"lab sh\s+(?:[\w-]+\s+--\s+)?['\"]?")


def command_tag(command):
    return next((tag for tag, pattern in TAG_RULES if pattern.search(command)), "bash:other")


def normalised_command(command):
    """The leading verb, past `export X=..;`, `cd .. &&` and a `lab sh '` wrapper."""
    text, prefix = command.strip(), ""
    while True:
        stripped = LEADING_NOISE.sub("", text, count=1)
        wrapper = LAB_SHELL.match(stripped)
        if wrapper and not prefix:
            prefix, stripped = "lab sh: ", stripped[wrapper.end():]
        if stripped == text:
            break
        text = stripped
    words = text.split()
    width = 2 if words and words[0] in TWO_WORD_VERBS else 1
    return (prefix + " ".join(words[:width])).strip()


def transcript_files(session_id, directory=None):
    roots = [Path(directory)] if directory else sorted((Path.home() / ".claude/projects").glob("*"))
    for root in roots:
        yield from root.glob(f"{session_id}.jsonl")
        yield from root.glob(f"{session_id}/subagents/*.jsonl")


def load_commands(paths):
    """tool_use_id -> (command, run_in_background) for every Bash call in the transcripts."""
    commands = {}
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as handle:
            for line in handle:
                if '"tool_use"' not in line:
                    continue
                try:
                    content = (json.loads(line).get("message") or {}).get("content")
                except ValueError:
                    continue
                for item in content if isinstance(content, list) else []:
                    if isinstance(item, dict) and item.get("type") == "tool_use" and item.get("name") == "Bash":
                        tool_input = item.get("input") or {}
                        commands[item.get("id")] = (tool_input.get("command") or "",
                                                    bool(tool_input.get("run_in_background")))
    return commands


def _request_labels(row, previous_end, agent):
    tags, seconds = row["tags"], row["dur_us"] / 1e6
    created = int(tags.get("cache_creation_tokens") or 0)
    context = created + int(tags.get("cache_read_tokens") or 0) + int(tags.get("input_tokens") or 0)
    idle_seconds = (row["start"] - previous_end[agent]) / 1e6 if agent in previous_end else 0
    previous_end[agent] = row["start"] + row["dur_us"]
    labels = ["llm:long"] if seconds > LONG_REQUEST_SECONDS else []
    if idle_seconds > CACHE_EXPIRY_IDLE_SECONDS and created * 2 > context:
        labels.append("llm:cache-expiry")
    return labels


def _tool_labels(row, commands):
    """(labels, command); a non-Bash tool's command is its name."""
    tags = row["tags"]
    if tags.get("tool_name") != "Bash":
        name = tags.get("tool_name") or "?"
        return [f"tool:{name}"], name
    if tags.get("tool_use_id") not in commands:
        return ["bash:unjoined"], ""
    command, background = commands[tags["tool_use_id"]]
    capped = row["dur_us"] / 1e6 >= CAP_SECONDS and not background
    return [command_tag(command)] + (["bash-cap-600s"] if capped else []), command


def tag_operations(rows, commands):
    """One entry per tool call and per long or cache-expired LLM request; tags[0] is primary."""
    operations = []
    previous_end = {}
    for row in sorted((row for row in rows if row["op"] in ("claude_code.tool", "claude_code.llm_request")),
                      key=lambda row: row["start"]):
        agent = row["tags"].get("agent_id") or "orch"
        if row["op"] == "claude_code.llm_request":
            labels, command = _request_labels(row, previous_end, agent), ""
        else:
            labels, command = _tool_labels(row, commands)
        if labels:
            operations.append({"tags": labels, "seconds": row["dur_us"] / 1e6, "agent": agent, "command": command})
    return operations


def tag_stats(operations):
    grouped = {}
    for operation in operations:
        for tag in operation["tags"]:
            grouped.setdefault(tag, []).append(operation)
    stats = {}
    for tag, group in grouped.items():
        seconds = [operation["seconds"] for operation in group]
        stats[tag] = {"count": len(group), "total_s": sum(seconds), "median_s": statistics.median(seconds),
                      "max_s": max(seconds),
                      "agents": collections.Counter(operation["agent"] for operation in group).most_common(6)}
    return dict(sorted(stats.items(), key=lambda item: -item[1]["total_s"]))


def frequent_operations(operations):
    """(primary tag, normalised command) seen often enough to batch or cache."""
    grouped = {}
    for operation in operations:
        if operation["command"]:
            key = (operation["tags"][0], normalised_command(operation["command"]))
            grouped.setdefault(key, []).append(operation)
    frequent = []
    for (tag, command), group in grouped.items():
        agent, per_agent = collections.Counter(operation["agent"] for operation in group).most_common(1)[0]
        if len(group) >= FREQUENT_PER_SESSION or per_agent >= FREQUENT_PER_AGENT:
            total = sum(operation["seconds"] for operation in group)
            frequent.append({"tag": tag, "command": command, "count": len(group), "total_s": total,
                             "mean_s": total / len(group), "top_agent": agent, "top_agent_count": per_agent})
    frequent.sort(key=lambda entry: -entry["total_s"])
    return frequent


def gather_tags(session_id, rows, transcripts):
    """Tag report, or None when Bash calls exist and no transcript joined: the join could not look."""
    commands = load_commands(transcript_files(session_id, transcripts))
    operations = tag_operations(rows, commands)
    bash = sum(1 for row in rows if row["op"] == "claude_code.tool" and row["tags"].get("tool_name") == "Bash")
    unjoined = sum(1 for operation in operations if "bash:unjoined" in operation["tags"])
    if bash and unjoined == bash:
        return None
    return {"stats": tag_stats(operations), "frequent": frequent_operations(operations),
            "bash_calls": bash, "unjoined": unjoined}


def token_totals(rows):
    llm = [r for r in rows if r["op"] == "claude_code.llm_request"]

    def tot(k):
        return sum(int(r["tags"].get(k) or 0) for r in llm)

    cr, cc, ii, oo = (tot("cache_read_tokens"), tot("cache_creation_tokens"),
                      tot("input_tokens"), tot("output_tokens"))
    cost = (ii * COST_WEIGHTS["input"] + cr * COST_WEIGHTS["cache_read"]
            + cc * COST_WEIGHTS["cache_creation"] + oo * COST_WEIGHTS["output"])
    hit_ratio = cr / (cr + ii) if (cr + ii) else None
    return {
        "llm_calls": len(llm), "cache_read": cr, "cache_creation": cc,
        "input": ii, "output": oo,
        "cost_weighted_tokens": cost,
        "cache_hit_ratio_context_only": hit_ratio,
    }


def absolute_summary(rows, token_stats):
    starts = [r["start"] for r in rows]
    wall_s = (max(starts) - min(starts)) / 1e6 if starts else 0.0
    tool_exec_s = sum(r["dur_us"] for r in rows if r["op"] == "claude_code.tool.execution") / 1e6
    llm_s = sum(r["dur_us"] for r in rows if r["op"] == "claude_code.llm_request") / 1e6
    perm_s = sum(r["dur_us"] for r in rows if r["op"] == "claude_code.tool.blocked_on_user") / 1e6
    return {
        "wall_s": wall_s, "llm_calls": token_stats["llm_calls"],
        "llm_time_s": llm_s, "tool_exec_time_s": tool_exec_s,
        "permission_check_time_s": perm_s,
        "cost_weighted_tokens": token_stats["cost_weighted_tokens"],
    }


def gather_report(sid, lookback):
    """Everything cmd_report needs, none of how to print it."""
    traces = fetch_session(sid, lookback=lookback)
    rows = flatten(traces)
    if not rows:
        return None
    tokens = token_totals(rows)
    return {
        "rows": rows,
        "breakdown": time_breakdown(rows),
        "tokens": tokens,
        "summary": absolute_summary(rows, tokens),
        "outliers": find_outliers(rows),
        "cache_spikes": find_cache_spikes(rows),
        "batching": find_batching_candidates(rows),
    }


def print_primary(summary):
    print("PRIMARY (compare these over time, not the cache ratio):")
    print(f"  LLM calls:              {summary['llm_calls']}")
    print(f"  LLM time:               {summary['llm_time_s']:.1f}s")
    print(f"  tool execution time:    {summary['tool_exec_time_s']:.1f}s")
    print(f"  permission-check time:  {summary['permission_check_time_s']:.1f}s")
    print(f"  cost-weighted tokens:   {summary['cost_weighted_tokens']:.0f} "
          f"(approx. relative units, see COST_WEIGHTS)")


def print_breakdown(breakdown):
    print("time by span type (s): n / total / median / p90 / max")
    for op, st in sorted(breakdown.items(), key=lambda kv: -kv[1]["total_s"]):
        print(f"  {op:32s} n={st['n']:4d} total={st['total_s']:8.1f} "
              f"median={st['median_s']:6.2f} p90={st['p90_s']:6.2f} max={st['max_s']:8.1f}")


def print_cache_ratio(tokens):
    if tokens["cache_hit_ratio_context_only"] is None:
        return
    print(f"cache hit ratio (context only, NOT a target - see docstring): "
          f"{tokens['cache_hit_ratio_context_only']*100:.1f}% "
          f"(cache_read={tokens['cache_read']}, input={tokens['input']}, "
          f"cache_creation={tokens['cache_creation']})")


def print_outliers(outliers):
    if not outliers:
        print("no duration outliers found")
        return
    print(f"{len(outliers)} duration outlier(s) "
          f"(>= {OUTLIER_RATIO:.0f}x own op's median AND >= {OUTLIER_MIN_ABS_S:.0f}s):")
    for o in outliers[:15]:
        ratio = f"{o['ratio']:.0f}x" if o["ratio"] else "?"
        print(f"  {o['dur_s']:7.1f}s  {o['op']:28s} ({ratio} median {o['median_s']:.2f}s)")
        print(f"           tags: {o['tags']}")


def print_cache_spikes(cache_spikes):
    if not cache_spikes:
        print("no cache_creation spikes found")
        return
    unexplained = [s for s in cache_spikes if not s["likely_cold_start"]]
    print(f"{len(cache_spikes)} cache_creation spike(s) "
          f"(>= {CACHE_SPIKE_RATIO:.0f}x the session's own nonzero median "
          f"AND >= {CACHE_SPIKE_ABS_FLOOR} tokens), "
          f"{len(unexplained)} with no obvious cold-start reason:")
    for s in cache_spikes:
        reason = "cold start (new agent_id)" if s["likely_cold_start"] else "no cold-start match — may be legitimate growth, worth a look"
        ratio = f"{s['ratio']:.0f}x" if s["ratio"] else "?"
        print(f"  {s['cache_creation_tokens']:8d} tok ({ratio} median)  "
              f"agent={s['agent_id']!s:10s} ctx={s['context']!s:10s}  {reason}")


def print_batching(candidates):
    if not candidates:
        print(f"no batching candidates found (>= {BATCH_MIN_REPEATS} adjacent same-command repeats)")
        return
    print(f"batching candidates (leading command issued as >= {BATCH_MIN_REPEATS} separate "
          f"adjacent calls within one agent's own sequence):")
    for c in candidates:
        print(f"  {c['argv0']:10s} {c['adjacent_repeats']:4d} adjacent repeats "
              f"(of {c['total_calls']} total calls)")


def print_tags(tags):
    print(f"operation tags ({tags['bash_calls']} Bash calls, {tags['unjoined']} with no transcript command): "
          "count / total min / median s / max s / agents")
    for tag, entry in tags["stats"].items():
        agents = ", ".join(f"{agent[:7]}({count})" for agent, count in entry["agents"])
        print(f"  {tag:22s} {entry['count']:5d} {entry['total_s'] / 60:8.1f} {entry['median_s']:8.1f} "
              f"{entry['max_s']:7.0f}  {agents}")
    print()
    print(f"frequent operations (>= {FREQUENT_PER_SESSION} in the session or >= {FREQUENT_PER_AGENT} in one agent): "
          "count / total min / mean s / most in one agent")
    for entry in tags["frequent"]:
        print(f"  {entry['tag']:22s} {entry['command'][:44]:44s} {entry['count']:5d} {entry['total_s'] / 60:7.1f} "
              f"{entry['mean_s']:7.1f}  {entry['top_agent'][:7]}:{entry['top_agent_count']}")


def cmd_report(args):
    sid = args.session_id or most_recent_session()
    if not sid:
        print("tracestat: no session found in the lookback window", file=sys.stderr)
        return 2
    data = gather_report(sid, args.lookback)
    if data is None:
        print(f"tracestat: no spans for session {sid}", file=sys.stderr)
        return 2
    tags = gather_tags(sid, data["rows"], args.transcripts) if args.tags else None
    if args.tags and tags is None:
        print(f"tracestat: no transcript holds the Bash calls of {sid}; pass --transcripts DIR", file=sys.stderr)
        return 2

    if args.json:
        print(json.dumps({"session_id": sid, "spans": len(data["rows"]),
                           "summary": data["summary"], "breakdown": data["breakdown"],
                           "tokens": data["tokens"], "outliers": data["outliers"],
                           "cache_creation_spikes": data["cache_spikes"],
                           "batching_candidates": data["batching"], "operation_tags": tags}, indent=2))
    else:
        print(f"session {sid} — {len(data['rows'])} spans, {data['summary']['wall_s']:.0f}s wall clock")
        print()
        print_primary(data["summary"])
        print()
        print_breakdown(data["breakdown"])
        print()
        print_cache_ratio(data["tokens"])
        print()
        print_outliers(data["outliers"])
        print()
        print_cache_spikes(data["cache_spikes"])
        print()
        print_batching(data["batching"])
        if tags:
            print()
            print_tags(tags)

    if args.record:
        _record(sid, data["summary"], tags)
        print(f"tracestat: recorded to {TREND_LOG}", file=sys.stderr)
    return 0


def _record(session_id, summary, tags=None):
    os.makedirs(os.path.dirname(TREND_LOG), exist_ok=True)
    entry = {"session_id": session_id, "recorded_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
              **summary}
    if tags:
        entry["tags"] = {tag: {key: figures[key] for key in ("count", "total_s", "median_s")}
                         for tag, figures in tags["stats"].items()}
    with open(TREND_LOG, "a") as f:
        f.write(json.dumps(entry) + "\n")


def tag_trend(entries, columns=6):
    """Per tag, total minutes in each of the last `columns` sessions recorded with --tags."""
    tagged = [entry for entry in entries if entry.get("tags")][-columns:]
    names = sorted({tag for entry in tagged for tag in entry["tags"]},
                   key=lambda tag: -tagged[-1]["tags"].get(tag, {}).get("total_s", 0))
    return tagged, [(tag, [entry["tags"].get(tag, {}).get("total_s", 0) / 60 for entry in tagged]) for tag in names]


def print_tag_trend(entries):
    tagged, rows = tag_trend(entries)
    if not tagged:
        print("no session recorded with --tags yet")
        return
    print("per-tag total minutes, oldest -> newest (sessions recorded with --tags):")
    print(f"  {'tag':22s} " + " ".join(f"{entry['session_id'][:8]:>8s}" for entry in tagged) + "     delta")
    for tag, minutes in rows:
        print(f"  {tag:22s} " + " ".join(f"{value:8.1f}" for value in minutes) + f" {minutes[-1] - minutes[0]:+9.1f}")


def cmd_trend(args):
    if not os.path.exists(TREND_LOG):
        print(f"tracestat: no trend log yet at {TREND_LOG} - run with --record first",
              file=sys.stderr)
        return 1
    with open(TREND_LOG) as f:
        entries = [json.loads(line) for line in f if line.strip()]
    entries = entries[-args.last:]
    print(f"{len(entries)} recorded session(s), absolute metrics only "
          f"(cache hit ratio deliberately omitted - see module docstring):")
    print(f"{'recorded_at':20s} {'session':10s} {'llm_calls':>9s} {'llm_s':>8s} "
          f"{'tool_s':>8s} {'perm_s':>7s} {'cost_tok':>10s}")
    for e in entries:
        print(f"{e['recorded_at']:20s} {e['session_id'][:8]:10s} {e['llm_calls']:9d} "
              f"{e['llm_time_s']:8.1f} {e['tool_exec_time_s']:8.1f} "
              f"{e['permission_check_time_s']:7.1f} {e['cost_weighted_tokens']:10.0f}")
    if len(entries) >= 2:
        first, last = entries[0], entries[-1]
        d_calls = last["llm_calls"] - first["llm_calls"]
        d_cost = last["cost_weighted_tokens"] - first["cost_weighted_tokens"]
        print()
        print(f"first -> last: llm_calls {d_calls:+d}, cost-weighted tokens {d_cost:+.0f}")
    print()
    print_tag_trend(entries)
    return 0


TAG_FIXTURES = [
    ("lab sh 'python3 tools/prgate.py 12 --wait'", "ci-wait:prgate"),
    ("python3 tools/prgate.py 12; echo done --wait", "ci:prgate"),
    ("git add a && git commit -m x && git push origin HEAD", "prepush"),
    ("labctl portable-tiny x", "labctl:portable-tiny"),
    ("until grep -q ok /tmp/claude/tasks/b1x.output; do sleep 30; done", "wait:task-output"),
    ("until gh pr view 3 --json state; do sleep 30; done", "ci-wait:gh-run-watch"),
    ("while true; do sleep 60; done", "wait:poll"),
    ("LAB=a lab sh 'cd /workspace && python3 tools/test_board.py'", "test:host"),
    ("LAB=a lab sh 'git diff --stat'", "lab:git"),
    ("LAB=a lab sh 'cd /workspace && grep -n x y'", "lab:read"),
    ("lab put /tmp/a < b", "lab:put-get"),
    ("cat /etc/hosts", "read:local"),
    ("echo hi", "bash:other"),
]
NORMALISED_FIXTURES = [
    ("export LAB=esp32-lab-x; lab sh 'cd /workspace && sed -n 1,5p a'", "lab sh: sed"),
    ("LAB=a lab sh 'python3 tools/prgate.py 3 --wait'", "lab sh: python3 tools/prgate.py"),
    ("cd /home/x && gh pr view 4", "gh pr"),
    ("  ls -la", "ls"),
]


def _tool_row(start, seconds, tool_use_id, agent="A", tool_name="Bash"):
    return {"op": "claude_code.tool", "start": start * 1_000_000, "dur_us": int(seconds * 1e6),
            "tags": {"tool_name": tool_name, "tool_use_id": tool_use_id, "agent_id": agent}}


def _selftest_tags():
    for command, expected in TAG_FIXTURES:
        assert command_tag(command) == expected, (command, command_tag(command), expected)
    for command, expected in NORMALISED_FIXTURES:
        assert normalised_command(command) == expected, (command, normalised_command(command))

    with tempfile.TemporaryDirectory() as directory:
        (Path(directory) / "s1" / "subagents").mkdir(parents=True)
        use = {"type": "tool_use", "id": "t9", "name": "Bash", "input": {"command": "echo hi", "run_in_background": True}}
        (Path(directory) / "s1" / "subagents" / "agent-a.jsonl").write_text(
            json.dumps({"message": {"content": [use]}}) + "\nnot json \"tool_use\"\n")
        assert load_commands(transcript_files("s1", directory)) == {"t9": ("echo hi", True)}

    commands = {f"w{index}": ("python3 tools/prgate.py 9 --wait", False) for index in range(5)}
    commands.update(bg=("python3 tools/localgate.py", True), fg=("python3 tools/localgate.py", False))
    rows = [_tool_row(index * 700, 300 + index, f"w{index}") for index in range(5)]
    rows += [_tool_row(4000, 600, "bg"), _tool_row(5000, 600, "fg"), _tool_row(6000, 1, "lost"),
             _tool_row(6100, 0.1, "r1", tool_name="Read")]
    long_request = {"op": "claude_code.llm_request", "dur_us": 70_000_000, "start": 0,
                    "tags": {"agent_id": "A", "cache_creation_tokens": "100", "cache_read_tokens": "900", "input_tokens": "1"}}
    expired = dict(long_request, start=1000 * 1_000_000, dur_us=2_000_000,
                   tags=dict(long_request["tags"], cache_creation_tokens="900", cache_read_tokens="100"))
    operations = tag_operations(rows + [long_request, expired], commands)
    by_tags = collections.Counter(tag for operation in operations for tag in operation["tags"])
    assert by_tags == {"ci-wait:prgate": 5, "localgate": 2, "bash-cap-600s": 1, "bash:unjoined": 1,
                       "tool:Read": 1, "llm:long": 1, "llm:cache-expiry": 1}, by_tags
    stats = tag_stats(operations)
    assert stats["ci-wait:prgate"]["median_s"] == 302 and stats["ci-wait:prgate"]["count"] == 5, stats
    frequent = frequent_operations(operations)
    assert [(entry["tag"], entry["command"], entry["count"]) for entry in frequent] == \
        [("ci-wait:prgate", "python3 tools/prgate.py", 5)], frequent
    assert gather_tags("none", [_tool_row(1, 1, "x")], "/nonexistent") is None

    entries = [{"session_id": "aaaaaaaa", "tags": {"qemu": {"total_s": 120}}},
               {"session_id": "bbbbbbbb"},
               {"session_id": "cccccccc", "tags": {"qemu": {"total_s": 60}, "prepush": {"total_s": 600}}}]
    tagged, trend_rows = tag_trend(entries)
    assert [entry["session_id"] for entry in tagged] == ["aaaaaaaa", "cccccccc"], tagged
    assert trend_rows == [("prepush", [0, 10]), ("qemu", [2, 1])], trend_rows


def cmd_selftest(_args):
    rows = [
        {"op": "a", "dur_us": 1_000_000, "tags": {"source": "config"}},
        {"op": "a", "dur_us": 1_100_000, "tags": {"source": "config"}},
        {"op": "a", "dur_us": 900_000, "tags": {"source": "config"}},
        {"op": "a", "dur_us": 86_000_000, "tags": {"source": "user_temporary"}},
        {"op": "b", "dur_us": 40_000, "tags": {}},
        {"op": "b", "dur_us": 41_000, "tags": {}},
    ]
    out = find_outliers(rows)
    assert len(out) == 1, out
    assert out[0]["tags"]["source"] == "user_temporary", out
    assert out[0]["op"] == "a", out

    llm_rows = [{"op": "claude_code.llm_request", "dur_us": 1_000,
                "tags": {"cache_read_tokens": "90", "input_tokens": "10",
                         "cache_creation_tokens": "0", "output_tokens": "5"}}]
    tok = token_totals(llm_rows)
    assert abs(tok["cache_hit_ratio_context_only"] - 0.9) < 1e-9, tok
    expected_cost = 10 * 1.0 + 90 * 0.1 + 0 * 1.25 + 5 * 5.0
    assert abs(tok["cost_weighted_tokens"] - expected_cost) < 1e-9, tok

    breakdown = time_breakdown(rows)
    assert breakdown["a"]["n"] == 4 and breakdown["b"]["n"] == 2, breakdown

    cache_rows = [
        {"op": "claude_code.llm_request", "start": 1, "tags": {"cache_creation_tokens": "20000", "agent_id": "A"}},
    ] + [
        {"op": "claude_code.llm_request", "start": 2 + i,
         "tags": {"cache_creation_tokens": str(400 + i * 10), "agent_id": "A"}}
        for i in range(8)
    ] + [
        {"op": "claude_code.llm_request", "start": 20, "tags": {"cache_creation_tokens": "30000", "agent_id": "A"}},
        {"op": "claude_code.llm_request", "start": 21, "tags": {"cache_creation_tokens": "25000", "agent_id": "B"}},
    ]
    spikes = find_cache_spikes(cache_rows)
    by_start = {s["start"]: s for s in spikes}
    assert 1 in by_start and by_start[1]["likely_cold_start"], by_start
    assert 21 in by_start and by_start[21]["likely_cold_start"], by_start
    assert 20 in by_start and not by_start[20]["likely_cold_start"], by_start
    assert 2 not in by_start and 9 not in by_start, by_start


    batch_rows = [
        {"op": "claude_code.tool", "start": 1, "tags": {"tool_name": "Bash", "bash_argv0": "cd", "agent_id": "A"}},
        {"op": "claude_code.tool", "start": 2, "tags": {"tool_name": "Bash", "bash_argv0": "cd", "agent_id": "A"}},
        {"op": "claude_code.tool", "start": 3, "tags": {"tool_name": "Bash", "bash_argv0": "git", "agent_id": "A"}},
        {"op": "claude_code.tool", "start": 4, "tags": {"tool_name": "Bash", "bash_argv0": "cd", "agent_id": "A"}},
        {"op": "claude_code.tool", "start": 5, "tags": {"tool_name": "Bash", "bash_argv0": "cd", "agent_id": "A"}},
        {"op": "claude_code.tool", "start": 6, "tags": {"tool_name": "Bash", "bash_argv0": "cd", "agent_id": "C"}},
        {"op": "claude_code.tool", "start": 7, "tags": {"tool_name": "Bash", "bash_argv0": "cd", "agent_id": "C"}},
        {"op": "claude_code.tool", "start": 8, "tags": {"tool_name": "Bash", "bash_argv0": "git", "agent_id": "B"}},
    ]
    batching = find_batching_candidates(batch_rows)
    by_argv0 = {c["argv0"]: c for c in batching}
    assert "cd" in by_argv0 and by_argv0["cd"]["adjacent_repeats"] == 3, batching
    assert by_argv0["cd"]["total_calls"] == 6, batching
    assert "git" not in by_argv0, batching  # each git call is isolated, no adjacency

    _selftest_tags()
    print("tracestat: selftest ok")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("session_id", nargs="?", default=None)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--lookback", default="24h")
    ap.add_argument("--record", action="store_true",
                     help="append this session's absolute metrics to the trend log")
    ap.add_argument("--tags", action="store_true",
                     help="tag every tool call (TAG_RULES) and list frequent operations; needs the transcripts")
    ap.add_argument("--transcripts", metavar="DIR",
                     help="project directory holding <session>.jsonl (default: search ~/.claude/projects)")
    ap.add_argument("--trend", action="store_true", help="recorded sessions, with per-tag totals")
    ap.add_argument("--last", type=int, default=20, help="with --trend, how many recent entries")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args(argv)
    if args.selftest:
        return cmd_selftest(args)
    if args.trend:
        return cmd_trend(args)
    return cmd_report(args)


if __name__ == "__main__":
    sys.exit(main())
