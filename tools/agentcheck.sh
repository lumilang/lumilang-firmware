#!/usr/bin/env bash
# agentcheck — which of this session's subagents are actually still working?
#
# A subagent reporting `running` is not evidence that it is running. On
# 2026-09-05 seven subagents froze mid-`Bash` and kept reporting `running`
# for between 2 h 37 and 12 h 15 each — 64.3 agent-slot-hours held for 27
# minutes of output, six briefs lost, 23 of the session's 110 follow-up
# messages sent into corpses and silently swallowed. It was found only
# because the user asked for a status. Nothing in the harness distinguishes
# a wedged agent from a working one, and the only thing that does — the
# agent's transcript — is tens of megabytes nobody opens.
#
# What this reads, and why those two files:
#
#   ~/.claude/jobs/<short>/state.json   the harness's own fan-out record:
#       one entry per subagent with `id`, `label`, `startedAt` and, once it
#       reports back, `doneAt`. This is the *reported* status, and it is what
#       keeps the sweep honest: an agent that has finished and is sitting
#       idle waiting for a follow-up also stops writing its transcript, so a
#       sweep on mtimes alone calls every completed agent wedged. Entries
#       without `doneAt` are the only ones asked about.
#
#   ~/.claude/projects/<project>/<session>/subagents/agent-<id>.jsonl
#       the transcript. Its *mtime* is the liveness signal: it is appended on
#       every tool call and every model turn, so it tracks activity to the
#       second. This program never opens it. Its contents are the reason the
#       failure went unnoticed for twelve hours and reading them here would
#       import that cost into the sweep.
#
# The same file is reachable as /tmp/claude-1000/<project>/<session>/tasks/
# <id>.output, which is a *symlink* created at launch. `stat -c %Y` does not
# follow symlinks, so that path reports the launch time and every agent looks
# stalled by exactly its own age. Hence `stat -Lc` throughout, and hence the
# real path first.
#
# This is a diagnostic and only a diagnostic. It kills nothing, writes
# nothing, and touches no file it reports on: killing an agent mid-write is
# how the work that is still recoverable gets lost, and the failure it
# addresses is not-knowing, not not-cleaning-up. What to do about a stalled
# agent is the reader's call.
#
#   agentcheck.sh              stalled agents only; silent when all are alive
#   agentcheck.sh show         every running agent with its transcript age
#   agentcheck.sh selftest     build a scratch session, wedge it every way it
#                              is known to wedge, confirm each verdict
#
#   --session <uuid|short>  a session other than the most recently active
#   --stale-min <n>         minutes of silence before `STALLED` (or the
#                           AGENTCHECK_STALE_MIN environment variable)
#
# Exit status: 0 nothing stalled, 1 at least one agent is stalled, 2 the
# question could not be asked (no state.json, no session). 2 is deliberately
# not 0, for the reason tools/idfcheck.py gives: "I could not check" and "I
# checked and it is fine" are different answers.

set -euo pipefail

# 20 minutes. A foreground Bash call is capped by the harness at 600 s — past
# that it is moved to a background task, which writes to the transcript — so
# 10 min is the ceiling on how long a *working* agent can be silent, and the
# measurement agrees: across 32,896 gaps between consecutive transcript
# records in the 80 subagents of session 2084ef60, the longest silence by an
# agent that was working was 10.1 min (twice, both of them a 600 s Bash
# timeout being moved to the background). Every longer gap in that session
# belonged either to an idle agent waiting on a follow-up — which `doneAt`
# excludes — or to one of the seven wedged agents, whose final silences ran
# 152 to 715 min. 20 min is double the harness's own ceiling: no agent in the
# record is a false positive at it, and the seven would each have surfaced
# within 20 minutes instead of within twelve hours.
STALE_MIN="${AGENTCHECK_STALE_MIN:-20}"

JOBS_DIR="${AGENTCHECK_JOBS_DIR:-$HOME/.claude/jobs}"
PROJECTS_DIR="${AGENTCHECK_PROJECTS_DIR:-$HOME/.claude/projects}"
SESSION=""
CMD="check"

die() { printf 'agentcheck: %s\n' "$1" >&2; exit 2; }

# The fan-out record, as `id<TAB>label<TAB>started_epoch` for agents that have
# not reported back. python3 rather than jq: jq is not on this host, and every
# other tool in tools/ already assumes python3.
running_agents() {
  python3 - "$1" <<'PY'
import json, sys
try:
    with open(sys.argv[1]) as fh:
        state = json.load(fh)
except Exception as exc:                       # unreadable state is not "nothing running"
    sys.exit("unreadable: %s" % exc)
for e in state.get("fan", []):
    if e.get("kind") != "agent" or e.get("doneAt") is not None:
        continue
    print("%s\t%s\t%d" % (e.get("id", "?"),
                          " ".join(str(e.get("label", "")).split())[:44],
                          int(e.get("startedAt", 0)) // 1000))
PY
}

session_id_of() {
  python3 - "$1" <<'PY'
import json, sys
with open(sys.argv[1]) as fh:
    print(json.load(fh).get("sessionId", "") or "")
PY
}

# The transcript, by whichever of the two paths exists. Empty if neither does.
transcript_of() {
  local session="$1" id="$2" p
  for p in "$PROJECTS_DIR"/*/"$session"/subagents/"agent-$id.jsonl" \
           /tmp/claude-*/*/"$session"/tasks/"$id.output"; do
    [ -e "$p" ] && { printf '%s\n' "$p"; return 0; }
  done
  return 0                                     # no transcript is an answer, not an error
}

# The state.json touched most recently — in a shell running under the session
# being swept, that is this session.
newest_state() {
  local newest="" f
  for f in "$JOBS_DIR"/*/state.json; do
    [ -f "$f" ] || continue
    if [ -z "$newest" ] || [ "$f" -nt "$newest" ]; then newest="$f"; fi
  done
  printf '%s\n' "$newest"
}

state_for() {
  local want="$1" f
  if [ -z "$want" ]; then newest_state; return; fi
  for f in "$JOBS_DIR"/"$want"/state.json "$JOBS_DIR"/"${want:0:8}"/state.json; do
    [ -f "$f" ] && { printf '%s\n' "$f"; return 0; }
  done
  return 0
}

cmd_check() {
  local show_all="$1" state session now stale rows="" id label started file age verdict n_stalled=0 n=0
  state="$(state_for "$SESSION")"
  [ -n "$state" ] && [ -f "$state" ] || die "no state.json under $JOBS_DIR${SESSION:+ for session $SESSION} — cannot tell which agents were launched"
  if ! session="$(session_id_of "$state" 2>/dev/null)" || [ -z "$session" ]; then
    die "$state is not a readable fan-out record (no sessionId)"
  fi

  now="$(date +%s)"
  stale=$(( STALE_MIN * 60 ))

  # Captured before the loop, not piped into it: read from a process
  # substitution that failed and the loop simply reads nothing, and the sweep
  # reports "0 stalled" — the false all-clear this program exists to remove.
  local fan
  if ! fan="$(running_agents "$state")"; then
    die "could not read the fan-out record in $state"
  fi

  while IFS=$'\t' read -r id label started; do
    [ -n "$id" ] || continue
    n=$(( n + 1 ))
    file="$(transcript_of "$session" "$id")"
    if [ -z "$file" ]; then
      age=$(( now - started ))
      # No transcript at all. Below the threshold the agent is simply still
      # starting; above it, nothing was ever written and that is the worst
      # case, not an unknown one.
      if [ "$age" -lt "$stale" ]; then verdict="starting"; else verdict="STALLED"; fi
    else
      age=$(( now - $(stat -Lc %Y "$file") ))
      if   [ "$age" -ge "$stale" ];        then verdict="STALLED"
      elif [ "$age" -ge $(( stale / 2 )) ]; then verdict="quiet"
      else verdict="working"; fi
    fi
    if [ "$verdict" = "STALLED" ]; then n_stalled=$(( n_stalled + 1 )); fi
    rows+="$(printf '%09d\t%s\t%s\t%s\t%s' \
      "$age" "$verdict" "$id" "$(( age / 60 ))" "$label")"$'\n'
  done <<< "$fan"

  if [ "$n_stalled" -eq 0 ] && [ "$show_all" != "all" ]; then
    return 0                                   # silent when everything is alive
  fi

  printf 'agentcheck: session %s — %d reporting running, %d stalled (>%d min silent)\n' \
    "${session:0:8}" "$n" "$n_stalled" "$STALE_MIN"
  printf '%-9s %-8s %6s  %s\n' 'AGENT' 'VERDICT' 'SILENT' 'BRIEF'
  # Oldest first: the ones worth acting on are the ones at the top.
  while IFS=$'\t' read -r _ verdict id mins label; do
    [ -n "$id" ] || continue
    [ "$show_all" = "all" ] || [ "$verdict" = "STALLED" ] || continue
    printf '%-9s %-8s %4s m  %s\n' "${id:0:8}" "$verdict" "$mins" "$label"
  done < <(printf '%s' "$rows" | sort -r)

  if [ "$n_stalled" -eq 0 ]; then return 0; fi
  printf '\n%d agent(s) have written nothing for %d minutes while reporting running.\n' \
    "$n_stalled" "$STALE_MIN"
  printf 'Read the last lines of the transcript before deciding — this tool kills nothing.\n'
  return 1
}

# --- selftest ---------------------------------------------------------------
#
# Three controls, and two of them are the false positives that would make a
# sweep worse than nothing: a finished agent idle on a follow-up (which stops
# writing its transcript exactly like a wedged one), and a transcript reached
# through a launch-time symlink (whose own mtime never advances).

cmd_selftest() {
  local tmp bad=0 out rc
  tmp="$(mktemp -d)"
  # shellcheck disable=SC2064
  trap "rm -rf '$tmp'" EXIT

  local sess="deadbeef-0000-0000-0000-000000000000"
  mkdir -p "$tmp/jobs/deadbeef" "$tmp/projects/-scratch/$sess/subagents" "$tmp/real"
  local sub="$tmp/projects/-scratch/$sess/subagents"
  local now; now="$(date +%s)"

  python3 - "$tmp/jobs/deadbeef/state.json" "$sess" "$now" <<'PY'
import json, sys
path, sess, now = sys.argv[1], sys.argv[2], int(sys.argv[3])
ms = lambda secs: (now - secs) * 1000
json.dump({"sessionId": sess, "fan": [
    {"id": "a1working0", "kind": "agent", "label": "fresh transcript",
     "startedAt": ms(3600)},
    {"id": "a2wedged00", "kind": "agent", "label": "silent for two hours",
     "startedAt": ms(7200)},
    {"id": "a3done0000", "kind": "agent", "label": "finished, idle on a follow-up",
     "startedAt": ms(7200), "doneAt": ms(3600) },
    {"id": "a4symlink0", "kind": "agent", "label": "reached through a launch symlink",
     "startedAt": ms(7200)},
    {"id": "a5nofile00", "kind": "agent", "label": "never wrote anything",
     "startedAt": ms(7200)},
    {"id": "b1shell000", "kind": "shell", "label": "a background shell, not an agent",
     "startedAt": ms(7200)},
]}, open(path, "w"))
PY

  : > "$sub/agent-a1working0.jsonl"
  : > "$sub/agent-a2wedged00.jsonl"; touch -d '2 hours ago' "$sub/agent-a2wedged00.jsonl"
  : > "$sub/agent-a3done0000.jsonl"; touch -d '2 hours ago' "$sub/agent-a3done0000.jsonl"
  : > "$tmp/real/live.jsonl"
  ln -s "$tmp/real/live.jsonl" "$sub/agent-a4symlink0.jsonl"
  touch -h -d '2 hours ago' "$sub/agent-a4symlink0.jsonl"

  set +e
  out="$(AGENTCHECK_JOBS_DIR="$tmp/jobs" AGENTCHECK_PROJECTS_DIR="$tmp/projects" \
        AGENTCHECK_STALE_MIN="$STALE_MIN" "$0" show --session deadbeef)"
  rc=$?
  set -e

  check() {  # name, pattern that must appear
    if printf '%s\n' "$out" | grep -qE "$2"; then
      printf '  ok    %s\n' "$1"
    else
      printf '  FAIL  %s\n' "$1"; bad=$(( bad + 1 ))
    fi
  }
  refute() {
    if printf '%s\n' "$out" | grep -qE "$2"; then
      printf '  FAIL  %s\n' "$1"; bad=$(( bad + 1 ))
    else
      printf '  ok    %s\n' "$1"
    fi
  }

  check  "a working agent is not called stalled"        '^a1workin +working'
  check  "a two-hour silence is caught"                 '^a2wedged +STALLED'
  refute "a finished agent is not reported at all"      'a3done'
  check  "a launch-time symlink is followed, not timed" '^a4symlin +working'
  check  "a transcript that was never written is caught" '^a5nofile +STALLED'
  refute "a background shell is not judged as an agent" 'b1shell'
  if [ "$rc" -eq 1 ]; then printf '  ok    exit 1 while an agent is stalled\n'
  else printf '  FAIL  exit %d, expected 1\n' "$rc"; bad=$(( bad + 1 )); fi

  # The two ways this could report an all-clear it has not earned. Both were
  # found by review on PR #222 and both are worse than a crash: a sweep that
  # says "0 stalled" because it could not read anything is the failure it was
  # written to remove.
  mkdir -p "$tmp/broken/deadbeef"
  printf 'this is not json' > "$tmp/broken/deadbeef/state.json"
  set +e
  out="$(AGENTCHECK_JOBS_DIR="$tmp/broken" AGENTCHECK_PROJECTS_DIR="$tmp/projects" \
        "$0" show --session deadbeef 2>/dev/null)"
  rc=$?
  set -e
  if [ "$rc" -eq 2 ] && [ -z "$out" ]; then
    printf '  ok    an unreadable fan-out record is exit 2, not an all-clear\n'
  else
    printf '  FAIL  unreadable state.json gave exit %d and %d bytes of output\n' \
      "$rc" "${#out}"; bad=$(( bad + 1 ))
  fi

  set +e
  "$0" --stale-min notanumber >/dev/null 2>&1
  rc=$?
  set -e
  if [ "$rc" -eq 2 ]; then
    printf '  ok    a threshold that is not a number is exit 2, not exit 1\n'
  else
    printf '  FAIL  --stale-min notanumber exited %d, expected 2\n' "$rc"; bad=$(( bad + 1 ))
  fi

  if [ "$bad" -ne 0 ]; then
    printf '\nwhat the sweep actually printed (exit %d):\n%s\n' "$rc" "$out"
    printf '\n%d control(s) failed — a silent run means nothing until this is green\n' "$bad"
    return 1
  fi
  printf '\nok — 9 controls, all held\n'
  return 0
}

while [ $# -gt 0 ]; do
  case "$1" in
    check|show|selftest) CMD="$1" ;;
    --session)   SESSION="${2:-}"; shift ;;
    --stale-min) STALE_MIN="${2:-}"; shift ;;
    -h|--help)   sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *)           die "unknown argument: $1" ;;
  esac
  shift
done

# Arithmetic on a non-integer aborts the shell with status 1, which reads as
# "an agent is stalled". A threshold that is not a whole number of minutes is
# a question that cannot be asked.
case "$STALE_MIN" in
  ''|*[!0-9]*) die "--stale-min takes whole minutes, not '$STALE_MIN'" ;;
esac

case "$CMD" in
  check)    cmd_check none ;;
  show)     cmd_check all ;;
  selftest) cmd_selftest ;;
esac
