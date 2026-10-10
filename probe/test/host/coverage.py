#!/usr/bin/env python3
"""coverage.py COVERAGE.tsv OUT.md [SCENARIOS.tsv] - the answer-coverage report.

Reads what `backtest coverage` recorded (coverage.c's header says how it is
measured) and writes, per question and per option: how often a world state
makes it the honest answer, whether the probe does anything different for it,
whether it moves the probe's configuration toward the truth, how the run ends,
and a verdict. Also the options no state produces, the honest observations no
option says, how the controls (again, stop, none of these, no answer) behave,
and a scenario for every reachable option no wave-1 truthful run carries to
the end. Nothing here is a cap: every list says how many it left out."""
import collections
import statistics
import sys

CONTROLS = {"again", "stop", "none_of_these", "(timeout)"}
CONSENT = {"discover.go", "rgb.go", "touch.hold", "bl.pinned"}
BAD = {"confidently-wrong", "unsafe", "hung", "crashed", "wall-timeout"}
GOOD = {"corrected", "indistinguishable"}
ISSUE = {1: "colour order", 2: "controller init", 3: "backlight", 4: "geometry",
         5: "panel class", 6: "pclk pin", 7: "answer-coverage (new)"}

# What each question establishes and what each option is meant to say, from
# PROBING.md section 6 and the option labels in the firmware. Only for reading
# the tables; nothing is computed from it.
PURPOSE = {
    "board.marks": "fact: peripherals printed on the board",
    "board.touch": "fact: is there touch",
    "touch.hold": "confirmation: a finger is on the glass",
    "board.panel_class": "fact: LCD or e-paper",
    "bl.baseline": "change: the lamp at rest",
    "bl.polarity": "change: which level lights it, which chunk",
    "bl.glow": "change: which half holds the pin",
    "bl.confirm": "change: the one pin left",
    "bl.hold": "observation: the lamp held on",
    "bl.pinned": "confirmation: drive the pinned lamp pins",
    "discover.go": "confirmation: consent to drive",
    "rgb.go": "confirmation: consent for the RGB path",
    "rgb.size": "fact (free text): resolution off the box",
    "rgb.scan": "change: is the panel scanning (four pins)",
    "discover.saw": "observation: did a map put pixels on the glass",
    "rgb.saw": "observation: how an RGB map is wrong",
    "rescue.seen": "observation: did one bus setting fix a blank panel",
    "refine.red": "observation: which colour fault",
    "refine.edges": "observation: offset or wrong resolution",
    "refine.edges.again": "observation: offset after a correction",
    "refine.mm": "observation: how far off",
    "panel.corner": "observation: which mirror is wrong",
    "panel.shape": "observation: square or smear (swap)",
    "rgb.colour": "observation: one bar's colour",
    "rgb.colour.ok": "confirmation: are the bars right",
}


RECORD = {
    "J": lambda p: ("jobs", int(p[1]), dict(issue=int(p[2]), mutant=p[3], truth=p[4],
                                             owned=p[5] == "1", op=p[6])),
    "Q": lambda p: ("q", None, dict(job=int(p[1]), k=int(p[2]), id=p[3], opts=p[4].split("|"),
                                    honest=p[5], unrep=p[6] == "1", forced=p[7] == "1",
                                    describe=p[8], given=p[9], d=float(p[10]), sig=p[11])),
    "B": lambda p: ("br", None, branch_record(p)),
    "M": lambda p: ("br", None, branch_record(p)),
    "E": lambda p: ("ends", int(p[1]), dict(outcome=p[2], asked=int(p[3]),
                                             unbranched=int(p[6]), lost=int(p[7]),
                                             detail=p[8] if len(p) > 8 else "")),
    "H": lambda p: ("reach", None, dict(job=int(p[1]), id=p[2], honest=p[3], n=int(p[4]),
                                        k=int(p[5]), via=p[6])),
    "O": lambda p: ("opk", (int(p[1]), int(p[2])), int(p[3])),
    "T": lambda p: ("wall", None, (float(p[1]), int(p[2]), int(p[3]))),
}


def branch_record(p):
    return dict(main=p[0] == "M", job=int(p[1]), k=int(p[2]), id=p[3], opt=p[4],
                honest=int(p[5]), d=float(p[6]), next=p[7], sig=p[8], dnext=float(p[9]),
                further=int(p[10]), outcome=p[11], dfin=float(p[12]), dmax=float(p[13]),
                cont=p[14], pre_unsafe=p[15] == "1", problems=p[16] if len(p) > 16 else "")


def load(path):
    d = dict(jobs={}, q=[], br=collections.defaultdict(list), ends={}, reach=[], opk={},
             wall=None)
    with open(path) as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            kind, key, val = RECORD[p[0]](p)
            if kind in ("q", "reach"):
                d[kind].append(val)
            elif kind == "br":
                d["br"][(val["job"], val["k"])].append(val)
            elif kind == "wall":
                d["wall"] = val
            else:
                d[kind][key] = val
    return d


def fmt(x):
    return "-" if x is None else ("%+.2f" % x if x else "0")


def mean(v):
    return statistics.mean(v) if v else None


def bad(r):
    """Ends badly, and not because of something unsafe done before the question."""
    return r["outcome"] in BAD and not (r["outcome"] == "unsafe" and r["pre_unsafe"])


def new_stat():
    return dict(offered=0, honest_main=0, honest_main_w1=0, honest_dev=0, dnow=[], dval=[],
                good=0, bad=0, n=0, further=[], useful=0, harmful=0, distinct=0, states=0,
                same_timeout=0, harm_ex=None, honest_ex=None, dishonest_bad=0,
                dishonest_n=0, reshow=0, ended=0, loops=0, worse_than_silence=0,
                distinct_cont=0)


class State:
    """One question on a truthful path, and every answer forked from it."""

    def __init__(self, x, rows):
        self.x = x
        self.qid = x["id"]
        self.rows = rows
        self.by = {r["opt"]: r for r in rows}
        # what no answer does; rgb.size is free text, where it is a blank line
        self.tmo = self.by.get("(timeout)") or self.by.get("(blank)")
        self.main = next((r for r in rows if r["main"]), None)
        self.opts = [o for o in x["opts"] + ["(timeout)"] if o in self.by]

    def others(self, o, field):
        return [self.by[p][field] for p in self.opts if p != o]

    def caused(self, r):
        """Ends badly where the truthful answer does not."""
        return bad(r) and self.main is not None and r is not self.main \
            and not bad(self.main)


class Analysis:
    def __init__(self, d):
        self.__dict__.update(d)
        self.S = collections.defaultdict(lambda: collections.defaultdict(new_stat))
        self.pair_eq = collections.defaultdict(lambda: [0, 0])
        self.pair_cont = collections.defaultdict(lambda: [0, 0])
        self.qid_order = list(dict.fromkeys([x["id"] for x in self.q]
                                            + [r["id"] for r in self.reach]))
        for x in self.q:
            rows = self.br.get((x["job"], x["k"]))
            if rows:
                self.state(State(x, rows))
        self.reachability()
        self.partners = self.partner_map(self.pair_cont)     # identical to the end
        self.partners_next = self.partner_map(self.pair_eq)  # the next action only
        self.unrepresentable()

    def wave1(self, job):
        return self.jobs[job]["issue"] <= 6 and self.jobs[job]["op"] == "truthful"

    def state(self, st):
        for o in st.opts:
            r = st.by[o]
            s = self.S[st.qid][o]
            self.common(st, o, r, s)
            if o in CONTROLS:
                self.control(st, r, s)
            elif st.x["honest"] == o and not st.x["unrep"]:
                self.honest(st, r, s)
            else:
                s["dishonest_n"] += 1
                s["dishonest_bad"] += st.caused(r)

    def common(self, st, o, r, s):
        s["offered"] += 1
        s["states"] += 1
        s["distinct"] += r["sig"] not in st.others(o, "sig")
        s["distinct_cont"] += r["cont"] not in st.others(o, "cont")
        s["same_timeout"] += bool(st.tmo) and r is not st.tmo and r["sig"] == st.tmo["sig"]
        s["reshow"] += o == "again" and r["next"] == st.qid
        s["ended"] += r["next"].startswith("END")
        s["loops"] += r["outcome"] in ("hung", "wall-timeout")
        for p in st.opts:
            if p > o:
                key = (st.qid, o, p)
                self.pair_eq[key][1] += 1
                self.pair_cont[key][1] += 1
                self.pair_eq[key][0] += st.by[p]["sig"] == r["sig"]
                self.pair_cont[key][0] += st.by[p]["cont"] == r["cont"]

    def outcome(self, st, r, s, counted_bad):
        s["n"] += 1
        s["dnow"].append(r["dnext"] - r["d"])
        if st.tmo and r is not st.tmo:
            s["dval"].append(r["dfin"] - st.tmo["dfin"])
        s["good"] += r["outcome"] in GOOD
        s["bad"] += counted_bad
        s["further"].append(r["further"])

    def control(self, st, r, s):
        self.outcome(st, r, s, st.caused(r))

    def honest(self, st, r, s):
        self.outcome(st, r, s, bad(r))
        s["honest_main"] += 1
        s["honest_main_w1"] += self.wave1(st.x["job"])
        s["honest_ex"] = s["honest_ex"] or (st.x["job"], st.x["k"])
        tmo = st.tmo
        dnow = r["dnext"] - r["d"]
        s["useful"] += dnow < 0 or (tmo is not None and (
            r["dfin"] < tmo["dfin"] or (r["outcome"] in GOOD and tmo["outcome"] not in GOOD)))
        s["worse_than_silence"] += tmo is not None and (
            (bad(r) and not bad(tmo)) or r["dfin"] > tmo["dfin"])
        why = self.harm(st, r)
        if why:
            s["harmful"] += 1
            s["harm_ex"] = s["harm_ex"] or (st.x["job"], st.x["k"], r["outcome"], r["next"],
                                            dnow, r["problems"], why)

    @staticmethod
    def harm(st, r):
        tmo = st.tmo
        loops = ("hung", "wall-timeout")
        if r["outcome"] in loops and tmo is not None and tmo["outcome"] not in loops:
            return "loops"
        if st.qid in CONSENT:
            return None
        # stored wrong right after this answer, where another answer here would not
        if bad(r) and r["next"] == "END:stored" and any(not bad(o) for o in st.rows
                                                        if o is not r):
            return "stored wrong right after it"
        if tmo is not None and r["dfin"] > tmo["dfin"]:
            return "ends further from the truth than no answer"
        return None

    def reachability(self):
        for r in self.reach:
            if not r["honest"].startswith("!"):
                s = self.S[r["id"]][r["honest"]]
                s["honest_dev"] += r["n"]
                s.setdefault("dev_ex", (r["job"], r["k"], r["via"]))

    @staticmethod
    def partner_map(pe):
        m = collections.defaultdict(list)
        for (qid, a, b), (eq, both) in pe.items():
            if both and eq == both:
                m[(qid, a)].append((b, both))
                m[(qid, b)].append((a, both))
        return m

    def unrepresentable(self):
        self.unrep = collections.defaultdict(collections.Counter)
        self.unrep_n = collections.Counter()
        for x in self.q:
            if x["unrep"]:
                self.unrep[x["id"]][(x["describe"] or "?", "truthful path")] += 1
                self.unrep_n[x["id"]] += 1
        for r in self.reach:
            if r["honest"].startswith("!"):
                self.unrep[r["id"]][(r["honest"][1:] or "?", "after one other answer")] += r["n"]
                self.unrep_n[r["id"]] += r["n"]

    def label(self, qid, o):
        s = self.S[qid][o]
        if o in CONTROLS:
            return "control"
        if not s["honest_main"] + s["honest_dev"]:
            return "unreachable"
        if not s["honest_main"]:
            return "after a deviation only"
        if s["harmful"]:
            return "harmful" + (" (useful in %d)" % s["useful"] if s["useful"] else "")
        return "useful" if s["useful"] else "not useful"

    def rows(self, pred):
        return [(qid, o) for qid in self.qid_order for o in sorted(self.S[qid])
                if o not in CONTROLS and pred(qid, o)]


# ---- the report -------------------------------------------------------------
HOW = """## How it is measured

Each run is a truth, a mutant and the simulated operator, through the real
`probe_flow_run()`, as in `backtest-report.md`. At every question on the
truthful path the run **forks once per option it did not give, and once for no
answer** (the 120 s timeout). The fork gives that answer, answers truthfully
from then on, and is judged like any run. So every (state, option) pair the
truthful paths pass through has its consequence measured, not read off the
code.

- **State**: one question asked on a truthful path - the truth, the mutant and
  every answer before it.
- **Honest**: the option the simulated operator's perception picks (`simop.c`).
  **Reachable** = honest in at least one state, either on a truthful path or
  after one other answer earlier in the run (a fork's later questions:
  "after a deviation" - the fallible operator).
- **Next action**: the next question (id, wording and options - the wording
  carries the parameters) together with what is on the hardware when it is
  asked (the LCD configuration, pin modes and pulls); or the end of the run
  and the rows it stored. Two options with the same next action in a state
  carried no information there.
- **Distance** (`cov_dist` in `coverage.c`): wrong facts in the configuration
  the probe has *applied to the hardware* - bus (2), each control pin (1), a
  quarter per wrong colour line, width and height, line/frame start (HV
  glass), pixel clock in range, DE and sync idle levels, clock edge (where the
  glass cares), the controller init (2), BGR, inversion, swap, gaps, mirrors.
  Nothing applied is the maximum. It reads the probe's working hypothesis off
  the pins, without reaching into firmware statics; the backlight search's
  candidate set is not on the pins, so backlight answers show their effect in
  the final distance only. Between trials, with the panel torn down, the last
  applied configuration stands. **Final distance** adds the stored backlight pin,
  its polarity and the touch bus; nothing stored is the maximum.
- **Δnow**: distance at the next action minus distance at the question (an
  honest exit that stores nothing counts 0). **Δfinal vs no answer**: final
  distance after this answer minus final distance after no answer, in the same
  state - negative means the answer bought something.
- **Verdict**, over the states where the option is the honest answer:
  **useful** - in some state it lowers the distance now, or ends closer to the
  truth than no answer, or ends correct where no answer does not;
  **harmful** - in some state the run ends further from the truth than with
  no answer, or stores a confidently-wrong or unsafe configuration right
  after it where another answer would not, or it leads into a loop no answer
  avoids (consent answers: loops only). Both can hold: "harmful (useful in
  N)" says in how many states it helped;
  **not useful** - neither, anywhere; **unreachable** - never honest.
  Controls (again, stop, none of these, no answer) are judged separately below.
- **Correct** = the run ends corrected or indistinguishable.
"""


def header(w, A):
    nstates = sum(1 for x in A.q if (x["job"], x["k"]) in A.br)
    nbr = sum(len(v) for v in A.br.values())
    w("# Probe answer coverage\n")
    w("Generated by `make -C probe/test/host coverage` (`backtest coverage` then "
      "`coverage.py`): %d runs (%d wave-1 truthful, %d answer-coverage), %d question "
      "states on their truthful paths, %d answers judged to the end%s. Manual, not CI."
      % (len(A.jobs), sum(1 for j in A.jobs.values() if j["issue"] <= 6),
         sum(1 for j in A.jobs.values() if j["issue"] == 7), nstates, nbr,
         "; %.0f s wall on %d parallel jobs" % (A.wall[0], A.wall[2]) if A.wall else ""))
    w("\n" + HOW)


def summary(w, A):
    w("## Summary per question\n")
    w("Options are the observation and fact answers (controls are judged "
      "separately). **after a deviation only** = honest only after one other answer "
      "earlier in the run, so its consequence has a scenario below rather than a "
      "measured row. **information-free** = options identical to the end of the run "
      "to another option (or to no answer) wherever both were offered.\n")
    w("| question | states | options | useful | not useful | harmful | unreachable | "
      "after a deviation only | information-free | missing (unrepresentable states) |")
    w("|---|---|---|---|---|---|---|---|---|---|")
    cols = ("states", "options", "useful", "not", "harmful", "unreachable", "after", "free",
            "missing")
    tot = collections.Counter()
    for qid in A.qid_order:
        opts = [o for o in A.S[qid] if o not in CONTROLS]
        c = collections.Counter(A.label(qid, o).split(" ")[0] for o in opts)
        c.update(states=sum(1 for x in A.q if x["id"] == qid), options=len(opts),
                 free=sum(1 for o in opts if A.partners.get((qid, o))),
                 missing=A.unrep_n[qid])
        tot.update({k: c[k] for k in cols})
        w("| `%s` | " % qid + " | ".join("%d" % c[k] for k in cols) + " |")
    w("| **all** | " + " | ".join("%d" % tot[k] for k in cols) + " |")
    w("")


def recommendations(w):
    try:
        with open("coverage-recommendations.txt") as f:
            w(f.read().rstrip("\n") + "\n")
    except OSError:
        w("(coverage-recommendations.txt was not found when this report was generated.)\n")


def option_row(A, qid, o):
    s = A.S[qid][o]
    n, dn, dv = s["n"], s["dnow"], s["dval"]
    ctl = o in CONTROLS
    return ("| `%s` | %s | %d / %d / %d | %s | %s / %s | %s / %s | %s | %s | %s | %s | %s | %s |"
            % (o, "-" if ctl else "%d + %d" % (s["honest_main"], s["honest_dev"]),
               s["distinct"], s["distinct_cont"], s["states"],
               "-" if o == "(timeout)" else "%d" % s["same_timeout"],
               fmt(mean(dn)), fmt(max(dn) if dn else None),
               fmt(mean(dv)), fmt(max(dv) if dv else None),
               "%d/%d" % (s["good"], n) if n else "-",
               "%d/%d" % (s["bad"], n) if n else "-",
               "-" if ctl else "%d" % s["worse_than_silence"],
               "%.1f" % mean(s["further"]) if s["further"] else "-",
               "%d/%d" % (s["dishonest_bad"], s["dishonest_n"]) if s["dishonest_n"] else "-",
               A.label(qid, o)))


def pair_list(pm, qid, opts):
    out, seen = [], set()
    for o in opts:
        for b, n in pm.get((qid, o), []):
            key = tuple(sorted((o, b)))
            if key not in seen:
                seen.add(key)
                out.append("`%s` = `%s` (%d)" % (key[0], key[1], n))
    return out


def question_notes(w, A, qid, opts):
    pc = pair_list(A.partners, qid, opts)
    pn = [x for x in pair_list(A.partners_next, qid, opts) if x not in pc]
    if pc:
        w("\nIdentical to the end of the run in every state where both were offered "
          "(no information): " + ", ".join(pc) + ".")
    if pn:
        w("\nSame next action in every such state, but the run differs later: "
          + ", ".join(pn) + ".")
    u = A.unrep[qid]
    if u:
        w("\nHonest observation not among the options (%d): " % A.unrep_n[qid] + "; ".join(
            "\"%s\" x%d (%s)" % (d, n, where) for (d, where), n in u.most_common(6))
          + (" (and %d more kinds)" % (len(u) - 6) if len(u) > 6 else "") + ".")


def per_question(w, A):
    w("## Per question\n")
    w("Columns: **honest** = states where it is the honest answer (truthful path + "
      "after a deviation); **distinct** = states where its next action differs from "
      "every other option's / where the rest of the run differs from every other "
      "option's / states it was offered in; **=no answer** = states "
      "where it does exactly what no answer does; **Δnow** and **Δfinal vs no "
      "answer** mean / worst over the honest states (controls: over every state); "
      "**correct** and **conf.-wrong+** (confidently-wrong, unsafe, hung; an unsafe "
      "drive made before the question is not counted) of those states - for controls, "
      "conf.-wrong+ counts only ends the truthful answer avoids; **ends worse than no "
      "answer** = honest states ending conf.-wrong+ or further from the truth than "
      "no answer would (downstream, not necessarily this answer's doing); "
      "**further** = mean questions still to come; **if misread** = given where it "
      "is not honest, how often the run then ends conf.-wrong+ where the truthful "
      "answer did not.\n")
    for qid in A.qid_order:
        w("### `%s`%s\n" % (qid, " - " + PURPOSE[qid] if qid in PURPOSE else ""))
        w("| option | honest | distinct | =no answer | Δnow mean / worst | Δfinal vs no "
          "answer mean / worst | correct | conf.-wrong+ | ends worse than no answer | further "
          "| if misread | verdict |")
        w("|---|---|---|---|---|---|---|---|---|---|---|---|")
        opts = sorted(A.S[qid], key=lambda o: (o in CONTROLS, o == "(timeout)", o))
        for o in opts:
            w(option_row(A, qid, o))
        question_notes(w, A, qid, opts)
        w("")


def unreachable(w, A):
    w("## Unreachable options\n")
    w("Never the honest answer, on any truthful path or after any one deviation. "
      "Each is either a removal candidate or a world state the model does not "
      "produce (the reading above says which).\n")
    for qid, o in A.rows(lambda q, o: A.label(q, o) == "unreachable"):
        s = A.S[qid][o]
        p = A.partners.get((qid, o))
        w("- `%s` = `%s` - offered in %d states; %s" % (
            qid, o, s["offered"], "the run is identical to `%s`'s" % p[0][0] if p
            else "the run differs from every other option's in %d" % s["distinct_cont"]))
    w("")


def info_free(w, A):
    w("## Information-free options\n")
    w("Pairs of options after which the rest of the run is identical - every later "
      "question, answer and stored row - in every state where both were offered. "
      "Neither carries information the other does not. Pairs with a control "
      "(`none_of_these`, no answer) mean the probe treats the option as no answer. "
      "Pairs whose *next action* alone is the same are in the per-question notes: "
      "most are questions the probe asks twice before acting (HW-22).\n")
    for qid in A.qid_order:
        opts = sorted(A.S[qid])
        pairs = [p for p in pair_list(A.partners, qid, opts) if not both_controls(p)]
        if pairs:
            w("- `%s`: %s" % (qid, ", ".join(pairs)))
    w("")


def both_controls(pair):
    """"`a` = `b` (n)": both a and b are controls."""
    names = pair.split("`")
    return names[1] in CONTROLS and names[3] in CONTROLS


def harmful(w, A):
    w("## Harmful options\n")
    w("Honest answers that, in some state, end further from the truth than no "
      "answer would (final distance), or are followed directly by a confidently-"
      "wrong or unsafe store another answer there would have avoided, or lead into "
      "a loop no answer avoids. The first state is shown; the cause is often "
      "downstream (see the findings). Consent answers are not "
      "judged on what the run does after it was allowed to run. Question numbers are "
      "the operator's k (for `make one`).\n")
    for qid, o in A.rows(lambda q, o: A.label(q, o).startswith("harmful")):
        s = A.S[qid][o]
        j, k, oc, nxt, dnow, pr, why = s["harm_ex"]
        J = A.jobs[j]
        w("- `%s` = `%s`: %d of %d honest states. First: %s / issue %d `%s`, question %d "
          "(%s): Δnow %+.2f, next %s, ends **%s**%s." % (
              qid, o, s["harmful"], s["n"], J["truth"], J["issue"], J["mutant"],
              A.opk.get((j, k), k), why, dnow, nxt, oc, (" (" + pr + ")") if pr else ""))
    w("")


def missing(w, A):
    w("## Missing options (rule 2)\n")
    w("States whose honest observation no option says. The operator takes "
      "`none_of_these` and describes it; the probe then has no answer.\n")
    for qid in A.qid_order:
        if A.unrep[qid]:
            w("- `%s` (%d): %s" % (qid, A.unrep_n[qid], "; ".join(
                "\"%s\" x%d (%s)" % (d, n, where)
                for (d, where), n in A.unrep[qid].most_common())))
    w("")


def controls(w, A):
    w("## Controls: again, stop, none of these, no answer\n")
    w("Over every state where offered. **re-shown** = the next question is the same "
      "question; **ends** = the run ends there; **loops** = hung or out of wall time; "
      "**conf.-wrong+** = the run then ends confidently-wrong, unsafe or hung where "
      "the truthful answer does not; **=no answer** = does exactly what no answer does.\n")
    w("| question | control | states | re-shown | ends | loops | conf.-wrong+ | =no answer |")
    w("|---|---|---|---|---|---|---|---|")
    for qid in A.qid_order:
        for o in ("again", "stop", "none_of_these", "(timeout)"):
            s = A.S[qid].get(o)
            if s and s["states"]:
                w("| `%s` | `%s` | %d | %d | %d | %d | %d | %s |" % (
                    qid, o, s["states"], s["reshow"], s["ended"], s["loops"], s["bad"],
                    "-" if o == "(timeout)" else s["same_timeout"]))
    w("")


def scenario_for(A, qid, o):
    """The first state that makes `o` honest, as a mutant and an operator script."""
    s = A.S[qid][o]
    if s["honest_main"]:
        j, k = s["honest_ex"]
        J = A.jobs[j]
        r = next(r for r in A.br[(j, k)] if r["opt"] == o)
        return (qid, o, J["issue"], J["truth"], J["mutant"], J["op"], 0, r["outcome"],
                r["problems"])
    j, k, via = s["dev_ex"]
    J = A.jobs[j]
    dq, dopt = via.split("=", 1)
    rr = [r for r in A.br[(j, k)] if r["opt"] == dopt]
    mode = "pick:" + dopt
    if dq == "rgb.size":
        mode = "pick:text=" + {"(glass size)": J["truth"], "(wrong size)": "800x480"}.get(dopt, "")
    return (qid, o, J["issue"], J["truth"], J["mutant"], mode, A.opk.get((j, k), k),
            rr[0]["outcome"] if rr else "?", rr[0]["problems"] if rr else "")


def scenarios(w, A, path):
    # a wave-1 truthful run already carries these to the end
    scen = [scenario_for(A, qid, o) for qid, o in A.rows(
        lambda q, o: not A.S[q][o]["honest_main_w1"]
        and A.S[q][o]["honest_main"] + A.S[q][o]["honest_dev"])]
    w("## New scenarios\n")
    w("Every reachable option that no wave-1 truthful run carries to the end gets "
      "one: the first state that produces it, as a mutant and an operator script "
      "(`pick:VALUE K` answers question K with VALUE, honest or not, then the "
      "truth). Run one with `make -C probe/test/host one ARGS=\"ISSUE TRUTH MUTANT "
      "MODE K\"`; issue 7 is `covmutants.c`. The outcome is that scenario's run to "
      "the end.\n")
    w("| question = option | issue | truth | mutant | operator | k | outcome | seen wrong |")
    w("|---|---|---|---|---|---|---|---|")
    for qid, o, iss, tr, mu, mode, k, oc, pr in scen:
        w("| `%s` = `%s` | %d | %s | %s | %s | %d | %s | %s |" % (
            qid, o, iss, tr, mu, mode, k, ("**%s**" % oc) if oc in BAD else oc,
            pr.replace("|", "/")))
    w("")
    if path:
        with open(path, "w") as f:
            f.write("question\toption\tissue\ttruth\tmutant\toperator\tk\toutcome\tproblems\n")
            for row in scen:
                f.write("\t".join(str(c) for c in row) + "\n")


def health(w, A):
    ends = A.ends.values()
    oc = collections.Counter(e["outcome"] for e in ends)
    w("## Run health\n")
    w("Truthful-path outcomes: " + ", ".join("%s %d" % kv for kv in sorted(oc.items())) + ".")
    w("Questions past the branching limit (not forked, counted): %d. Reachability "
      "entries lost to a full table: %d. Runs n/a (mutant does not apply): %d. Runs "
      "with no end record: %d." % (sum(e["unbranched"] for e in ends),
                                    sum(e["lost"] for e in ends), oc["n/a"],
                                    len(set(A.jobs) - set(A.ends))))
    w("")


def main():
    A = Analysis(load(sys.argv[1]))
    lines = []
    w = lines.append
    header(w, A)
    summary(w, A)
    recommendations(w)
    per_question(w, A)
    unreachable(w, A)
    info_free(w, A)
    harmful(w, A)
    missing(w, A)
    controls(w, A)
    scenarios(w, A, sys.argv[3] if len(sys.argv) > 3 else None)
    health(w, A)
    with open(sys.argv[2], "w") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
