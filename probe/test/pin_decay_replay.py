#!/usr/bin/env python3
"""Turn a captured `decay` transcript into the comparison it exists to answer.

The probe's decay sweep (`main/pinchar.c`, HW-12) logs and interprets nothing.
This is the interpretation, kept outside the firmware so it can be changed and
re-run against transcripts already taken - which is the whole reason the
firmware logs raw counts and not derived farads or amps.

  python3 probe/test/pin_decay_replay.py <transcript> [...]
  python3 probe/test/pin_decay_replay.py --compare LABEL=<transcript> ...
  python3 probe/test/pin_decay_replay.py --selftest

THE QUESTION. `DETECTION-STRATEGY.md` S6: the pin inventory collapses the
candidate field by ~40x, but it does it with ONE BIT per pin - loaded or free -
and on a 4-6 pin SPI or e-paper map that bit is not enough. nm-epd-420 ranked
138th of 146 because four of its six display pins read `free`. So:

    does a graded quantity separate the pins the inventory called `loaded`
    from the ones it called `free`, on a real board?

A beautiful capacitance figure that does not separate the two classes is a
negative result, and this script is written to report one rather than to find
a signal. Every column gets the same treatment and none is privileged.

RETRACTION, 2026-09-19: BUNDLE CLUSTERING WAS THE HEADLINE AND IT WAS WRONG.
This file used to say the primary output was bundle membership - pins routed
together share trace length and load, so matched values group a bus. The first
transcript appeared to show exactly that. A second board retired it. Across
two unrelated ESP32-S3 boards every measurable pin at GPIO >= 38 reads
3644/3650 cycles while every pin in 1-21 reads ~3849, and WHICH of them is
measurable flips between the boards while the value follows the pin number.
That is a pad-region property of the die, not a bundle: a cluster found within
one run near that run's own baseline carries no board information at all.
`~/research/reports/pin-capacitance-probe.md` has the data.

SO THE HEADLINE IS MAGNITUDE OUTLIERS AGAINST THE RUN'S OWN MEDIAN. The median
is the silicon; a pin several times off it is the board. On the e-paper board
GPIO 8, 11 and 9 read 30x, 24x and 14x the median while nothing else exceeds
1.01x - and those are pins the inventory independently called `active` and
`analog`. Two measurements that share no mechanism agreeing is the evidence.
Clustering is still printed, as supporting detail and with its alternative
explanation beside it, and corpus narrowing is driven off outlier cardinality
rather than off near-baseline buckets.

A CLUSTER OR AN OUTLIER FOUND IN ONE RUN HAS TWO OTHER EXPLANATIONS, and
`--compare` is how you tell them apart: two boards in the same order separate
silicon from board, and one board in both directions separates pin identity
from measurement order. What is common across runs is uninformative; what
differs is the signal.

WHAT ELSE IT REPORTS, AND WHY EACH.

  AUC - the probability that a randomly chosen loaded pin reads higher than a
  randomly chosen free one. 0.5 is no information; 0 and 1 are both perfect
  (0 just means the column runs the other way). It is the right statistic here
  because it is rank-based: it needs no threshold, no calibration, no units,
  and no assumption that the internal pull is 45 kohm. Computed exactly, with
  ties at half credit - not sampled, so there is no seed to change the answer.

  Overlap - the plainer version of the same thing: the best single threshold,
  and how many pins it gets wrong. An AUC of 0.8 with every pin misclassified
  at the best threshold is a column that ranks and does not decide, and the
  run should be told which it has.

  Spread across repeats - max/min per pin. The firmware never emits a mean,
  because a pin that averages to a plausible number while swinging wildly is
  exactly the clean-looking wrong data that survives review. A column whose
  within-pin spread is comparable to its between-class gap has not measured
  anything, whatever its AUC says, and that check is printed first.

  Outcome codes as their own classes. "Never fell", "never rose", "could not
  be brought to the starting level" and "would not stabilise" are measurements
  of different circuits, not missing values, and a resistive attachment is
  expected to be a LOUDER signal than any capacitance here. They are counted
  per class rather than dropped; a code that only ever appears on loaded pins
  is a perfect discriminator and would be invisible to a numeric AUC.

  The pulled-row asymmetry. rise_pu_cyc and fall_pd_cyc measure the same
  capacitance through different resistors, so on a linear net they track. Where
  they do not, something asymmetric is attached, and asymmetric means a diode -
  the ESD clamp. This ratio needs the two internal pulls only to match each
  other, never to be any particular value, so it is the one figure here that
  does not rest on the weakest number in the scheme.

No third-party dependency: plain stdlib, so it runs on a tinylab's python3.
"""
import argparse
import collections
import contextlib
import io
import json
import os
import sys

# The firmware's sentinels. main/pinchar.c defines these; they are repeated
# here rather than parsed out of the C because a transcript is the interface,
# and the `begin` line carries them in prose for a human reading the log.
CODES = {
    -1: "no_cross",   # still at the starting level when the ceiling expired
    -2: "no_start",   # the pull could not bring it to the starting level
    -3: "declined",   # a strap, a reserved pin, a live panel
    -4: "unstable",   # retired 2026-09-19; transcripts taken before it carry it
}

# A summary's [min,max] collapses every code to -1, so a code read out of one
# cannot be named. Kept distinct from `no_cross` rather than guessed at.
CODE_FROM_SUMMARY = "code (a summary range does not say which)"

# How far two readings may differ and still be called the same value. The die's
# own pad-group step is 5.3%, so this has to sit well below it to see one.
SAME_PCT = 2.0

# Beyond this ratio to the run's own median, a pin is an outlier: the median is
# the silicon, so what is several times off it is the board. Deliberately far
# above the 5.3% pad-group step and far below the 14x-30x the e-paper board
# produced, because those are the two magnitudes this has to tell apart.
OUTLIER_X = 2.0

# The four cells of the grid, in the order the firmware measures them.
CELLS = [
    ("rise_float_us", "no pull, rising from 0      ~ C/I"),
    ("rise_pu_cyc",   "pull-up, rising from 0      ~ R*C"),
    ("fall_pd_cyc",   "pull-down, falling from 3.3 ~ R*C"),
    ("fall_float_us", "no pull, falling from 3.3   ~ C/I"),
]


def _read_tagged(paths, tag):
    """Every well-formed `{"t":"<tag>"...}` object pasted into these files, and
    counts of what was not.

    Shared by every `t` this module reads: transcripts are pasted by hand out
    of a serial console, so they carry prompt echoes, partial lines and
    whatever else the operator caught. A line that does not parse is skipped
    and counted - never guessed at - and the count is printed, because "the
    parser silently ate half the run" is the failure this reports rather than
    suffers.
    """
    needle = '{"t":"%s"' % tag
    recs, skipped, lines = [], 0, 0
    raws = []
    for path in paths:
        with open(path, "r", errors="replace") as fh:
            raws.extend(fh.read().splitlines())
    for raw in raws:
        # A console line may carry a prompt or a timestamp before the JSON.
        start = raw.find(needle)
        if start < 0:
            continue
        lines += 1
        try:
            # raw_decode, not loads: the same paste that puts a prompt before
            # the record puts the next one after it, and loads rejects
            # trailing data outright rather than reading the object it has.
            rec, _ = json.JSONDecoder().raw_decode(raw[start:])
        except ValueError:
            skipped += 1
            continue
        recs.append(rec)
    return recs, skipped, lines


def _split_headers(recs):
    """Every record split into `phase` begin/done headers and the rest -
    shared by every `t` this module reads."""
    headers, rest = [], []
    for rec in recs:
        (headers if rec.get("phase") in ("begin", "done") else rest).append(rec)
    return headers, rest


def read_records(paths):
    """Every {"t":"decay"} object in the given files, split by shape."""
    recs, skipped, lines = _read_tagged(paths, "decay")
    headers, rest = _split_headers(recs)
    trials, summaries = [], []
    for rec in rest:
        if rec.get("summary"):
            summaries.append(rec)
        elif "trial" in rec:
            trials.append(rec)
    return trials, summaries, headers, skipped, lines


def both_classes(pos, neg):
    """Is there something to compare? An empty class is the common case on a
    board where every pin of one kind timed out, and it is reported as such
    rather than as a suspiciously perfect score."""
    return bool(pos) and bool(neg)


def auc(pos, neg):
    """P(a random `pos` reads higher than a random `neg`), ties at half.

    The exact rank statistic, not a sample: every pair is counted, so there is
    no seed and no confidence interval to argue about at these sample sizes
    (a board has tens of pins, not thousands). Returns None when either class
    is empty, which is the common case on a board where every pin timed out.
    """
    if not both_classes(pos, neg):
        return None
    wins = 0.0
    for a in pos:
        for b in neg:
            if a > b:
                wins += 1.0
            elif a == b:
                wins += 0.5
    return wins / (len(pos) * len(neg))


def best_threshold(pos, neg):
    """The single threshold that misclassifies fewest pins, and how many.

    Returns (threshold, wrong, direction) where direction is '>' when loaded
    pins read higher. Brute force over every observed value: the sample is
    tens of pins, so there is nothing to optimise and nothing to get subtly
    wrong in a cleverer search.
    """
    if not both_classes(pos, neg):
        return None
    def misses(thr, up):
        hi, lo = (pos, neg) if up else (neg, pos)
        return sum(1 for v in hi if v < thr) + sum(1 for v in lo if v >= thr)
    best = None
    for thr in sorted(set(pos) | set(neg)):
        for up in (True, False):
            # `>=`, which is what `misses` scores: printing `>` named a rule
            # that misclassifies the pin sitting exactly on the threshold,
            # beside an error count that says it does not.
            cand = (thr, misses(thr, up), ">=" if up else "<")
            if best is None or cand[1] < best[1]:
                best = cand
    return best


class Run(object):
    """One transcript, reduced to what every report below reads.

    `source` is per cell per pin and is either "trial" or "summary", because a
    summary's `[min,max]` is a RANGE and not a sample: the spread check means
    something different against one, and a code inside one cannot be named. No
    figure is printed without saying which it came from.
    """

    def __init__(self, label="run"):
        self.label = label
        self.numeric = collections.defaultdict(lambda: collections.defaultdict(list))
        self.codes = collections.defaultdict(lambda: collections.defaultdict(list))
        self.source = collections.defaultdict(dict)
        self.state = {}
        self.loaded = {}
        self.seq = {}
        self.headers = []
        self.skipped = 0
        self.lines = 0
        self.n_trials = 0
        self.n_summaries = 0
        self.seq_assumed = False

    @property
    def pins(self):
        return sorted(self.state)

    def order(self):
        """`ascending`/`descending` off the begin header, or inferred."""
        for h in self.headers:
            if h.get("order"):
                return h["order"]
        if self.seq_assumed:
            return "ascending (assumed: this transcript predates `order`)"
        if len(self.seq) >= 2:
            by_seq = sorted(self.seq, key=lambda p: self.seq[p])
            return "ascending" if by_seq == sorted(by_seq) else "descending"
        return "ascending (assumed: this transcript predates `order`)"

    def sources_used(self):
        used = set()
        for cells in self.source.values():
            used.update(cells.values())
        return sorted(used)


def _split(rec, cell, run, pin, source):
    """One cell of one record into the numeric list or the code list.

    A code is not a small number and must never be averaged with one - that is
    the single mistake that would make this whole analysis quietly wrong, so
    the split happens once, here, and nothing downstream sees a mixed list.
    """
    v = rec.get(cell)
    if isinstance(v, list):                     # a summary's [min, max]
        _split_range(v, cell, run, pin, source)
        return
    if not isinstance(v, int) or isinstance(v, bool):
        return
    if v < 0:
        run.codes[pin][cell].append(CODES.get(v, "code%d" % v))
    else:
        run.numeric[pin][cell].append(v)
    run.source[pin][cell] = source


def _split_range(pair, cell, run, pin, source):
    """A summary's [min, max]: both ends, because on a summary-only transcript
    that range is the only spread there is. Keeping the minimum alone left
    every spread check with one value while the banner above it promised the
    range was the check. A code collapses to -1 inside a range and can only
    ever be named "a code"."""
    ends = [x for x in pair if isinstance(x, int) and not isinstance(x, bool)]
    if not ends:
        return
    if ends[0] < 0:
        run.codes[pin][cell].append(CODE_FROM_SUMMARY)
    else:
        run.numeric[pin][cell].extend(x for x in ends if x >= 0)
    run.source[pin][cell] = source


def _identify(rec, run, override):
    """gpio, plus the state/loaded/seq that travel with it. None if unpinned.

    `override` is the per-trial pass, which wins over a summary saying
    something different about the same pin.
    """
    pin = rec.get("gpio")
    if pin is None:
        return None
    if override or pin not in run.state:
        run.state[pin] = rec.get("state", "?")
        run.loaded[pin] = bool(rec.get("loaded"))
    if isinstance(rec.get("seq"), int) and (override or pin not in run.seq):
        run.seq[pin] = rec["seq"]
    return pin


def collect(trials, summaries, label="run"):
    """Per pin per cell: the numeric readings and the codes, kept apart.

    Per-trial records where there are any, the summary's own `[min,max]` range
    where there are not - so a summary-only transcript is a first-class input
    and not an error. The minimum is the estimator either way: preemption and
    interrupts can only make a reading longer.
    """
    run = Run(label)
    run.n_trials, run.n_summaries = len(trials), len(summaries)
    # Pins with per-trial records, so their summary is skipped as the weaker
    # source. Only those: two `decay` sweeps pasted into one capture give a
    # pin two summaries, and dropping the second discarded a whole run.
    from_trials = set()
    for source, recs in (("trial", trials), ("summary", summaries)):
        for rec in recs:
            pin = _identify(rec, run, source == "trial")
            if pin is None or (source == "summary" and pin in from_trials):
                continue
            if source == "trial":
                from_trials.add(pin)
            for cell, _ in CELLS:
                _split(rec, cell, run, pin, source)
    if not run.seq:
        # A transcript from before `seq` existed: position in the sweep is the
        # order the records appear in, which for those runs is ascending pin.
        # Flagged, because inferring it back out of this fill would report an
        # assumption as a measured fact - a descending run would read up.
        run.seq_assumed = True
        for i, pin in enumerate(run.pins):
            run.seq[pin] = i
    return run


# The cardinalities that name a bus on this corpus. A bundle is pins routed
# together to one connector, so they share trace length and load and therefore
# capacitance - which is why matched values group a bundle without driving
# anything. The counts come from the corpus's own median map sizes
# (DETECTION-STRATEGY.md S6): rgb 21, i80 13, spi 6, qspi 7, mipi_dsi 2.
BUS_BY_SIZE = [
    (16, 22, "rgb - data plus sync; nothing else on this corpus has that shape"),
    (11, 15, "i80"),
    (7, 10, "i80 8-bit, or qspi with its controls"),
    (3, 6, "spi, or an e-paper control group"),
    (2, 2, "a pair - see whether both carry a strong external pull-up"),
]


def bus_for(n):
    for lo, hi, what in BUS_BY_SIZE:
        if lo <= n <= hi:
            return what
    return "no bus on this corpus has this shape"


def externally_pulled_up(pins, codes):
    """Pins something external holds high against the internal pull-down.

    `rise_pu_cyc` parks a pin with the internal pull-down and waits for 0, so
    `no_start` in that column is the internal 45k losing to an external
    4.7-10k pull-up. `fall_pd_cyc` is the opposite park, and `no_start` there
    means the pin is held LOW - the inverse answer. `no_cross` on
    `fall_float_us` is not evidence either way: it is what an ordinary
    low-leakage floating pin returns inside the ceiling.

    Per-trial records only. A summary's [min,max] collapses every code to -1,
    so no code in one can be named at all."""
    return [p for p in pins if "no_start" in codes[p].get("rise_pu_cyc", [])]


def bundle_pullups(pins, codes, state):
    """Pins an external pull-up holds against the internal pull-down.

    The cheapest win here and the one that needs no numbers at all: two
    such pins are the I2C signature, identified by their passives with no
    transaction attempted. The one board three sessions identified was
    identified by its GT911 (DETECTION-STRATEGY.md S5). Returns the sizes
    worth narrowing the corpus on."""
    found = []
    pulled_up = externally_pulled_up(pins, codes)
    print("\n  pins an external pull-up holds against the internal pull-down:")
    if pulled_up:
        print("    %s" % [(p, state[p]) for p in pulled_up])
        if len(pulled_up) == 2:
            found.append(2)
            print("    exactly two - the I2C signature. Scan them: `i2c %d %d`"
                  % (pulled_up[0], pulled_up[1]))
        elif len(pulled_up) > 2:
            print("    more than two, so this is pull-ups generally (resets,")
            print("    buttons, boot straps) and not an I2C pair on its own.")
    else:
        print("    none")

    return found

def group_by_ratio(vals, step=1.3):
    """Split pins into groups whose values agree within a ratio step.

    A bundle is pins that AGREE, so the break is a ratio and not a distance.
    1.3x is deliberately loose: trace lengths inside one bundle differ, and a
    tight threshold would split a real bus in half."""
    order = sorted(vals, key=lambda q: vals[q])
    groups, cur = [], [order[0]]
    for q in order[1:]:
        if vals[q] > step * vals[cur[-1]]:
            groups.append(cur)
            cur = []
        cur.append(q)
    groups.append(cur)
    return groups


def print_group(g, vals, state):
    """One candidate bundle: the pins, the tightness that is the evidence, and
    the bus its cardinality suggests."""
    vs = [vals[q] for q in g]
    spread = max(vs) / float(min(vs)) if min(vs) else 0
    print("    %2d pins %s" % (len(g), sorted(g)))
    print("       values %s  spread %.2fx  -> %s" % (vs, spread, bus_for(len(g))))
    print("       states %s" % ", ".join("%d:%s" % (q, state[q]) for q in sorted(g)))


def bundle_clusters(pins, numeric, state):
    """Pins whose capacitance agrees, which is what a bundle looks like.

    rise_pu_cyc is the cleanest capacitance proxy in the grid - one resistor,
    one direction, interrupts off."""
    found = []
    for cell in ("rise_pu_cyc", "fall_pd_cyc"):
        vals = {p: min(numeric[p][cell]) for p in pins
                if numeric[p].get(cell) and min(numeric[p][cell]) > 0}
        if len(vals) < 3:
            continue
        groups = group_by_ratio(vals)
        print("\n  %s, grouped on value:" % cell)
        for g in sorted(groups, key=len, reverse=True):
            if len(g) > 1:
                found.append(len(g))
                print_group(g, vals, state)
        alone = sorted(g[0] for g in groups if len(g) == 1)
        if alone:
            print("    clustering with nothing: %s" % alone)
            print("       an isolated pin is informative too - a single control")
            print("       line, a lone strap, or a pin going nowhere.")
    return found


def cell_values(run, cell):
    """The minimum reading per pin for one cell, numeric only."""
    return {p: min(run.numeric[p][cell]) for p in run.pins
            if run.numeric[p].get(cell) and min(run.numeric[p][cell]) > 0}


def median(vals):
    ordered = sorted(vals)
    return ordered[len(ordered) // 2]


def outliers(run, cell, factor=OUTLIER_X):
    """(median, [(pin, value, ratio)]) for one cell, ratio against the median.

    The median IS the silicon - the pad, the package, the internal pull, shared
    by every pin on the die - so a pin several times off it is a load on the
    board rather than a property of the part. That is the one comparison here
    that a second board cannot take away.
    """
    vals = cell_values(run, cell)
    if len(vals) < 3:
        return None, []
    med = median(vals.values())
    if med <= 0:
        return None, []
    out = []
    for p in sorted(vals):
        ratio = vals[p] / float(med)
        if ratio >= factor or ratio <= 1.0 / factor:
            out.append((p, vals[p], ratio))
    return med, sorted(out, key=lambda t: -t[2])


def report_outliers(run):
    """The headline: what is several times off this run's own median."""
    print("\n== OUTLIERS AGAINST THIS RUN'S OWN MEDIAN ==")
    print("   the median is the silicon - one die, one pull, one threshold,")
    print("   one temperature. A pin %gx off it is a load on the BOARD."
          % OUTLIER_X)
    print("   Clustering NEAR the median is clustering the silicon; see the")
    print("   bundles section and the confounds printed with it.")
    found = []
    for cell, what in CELLS:
        med, out = outliers(run, cell)
        if med is None:
            print("\n  %-14s fewer than 3 numeric readings; nothing to take a "
                  "median of" % cell)
            continue
        vals = cell_values(run, cell)
        print("\n  %s   %s" % (cell, what))
        print("    median %d over %d pins" % (med, len(vals)))
        if not out:
            print("    no pin is %gx off it. On this column this run has no "
                  "outlier," % OUTLIER_X)
            print("    which is a result: the board is not distinguishable "
                  "from the die here.")
            continue
        agree = 0
        for p, v, ratio in out:
            word = run.state.get(p, "?")
            # The record's own `loaded`, not a list of words retyped here: the
            # firmware calls anything but `free` and `reserved` loaded, and a
            # retyped list missed `unstable`, `unusable` and `busy`.
            marks = bool(run.loaded.get(p))
            agree += 1 if marks else 0
            print("    gpio %-3d %10d  %6.2fx  state %-10s %s%s"
                  % (p, v, ratio, word, "loaded" if run.loaded.get(p) else "free",
                     "" if marks else "   <- the inventory saw nothing here"))
        found.append(len(out))
        print("    %d of %d outliers are pins the INVENTORY independently "
              "called loaded." % (agree, len(out)))
        print("    That agreement is the evidence: the two measurements share")
        print("    no mechanism. Where they disagree, neither is settled.")
    return sorted(set(found), reverse=True)


def report_confounds(run):
    """What a cluster or an outlier found in ONE run cannot distinguish.

    Printed here rather than in the caveats at the bottom, because a reader who
    stops after the cluster list has taken the wrong thing away - which is what
    happened on the first transcript.
    """
    print("\n  WHAT THIS CANNOT DISTINGUISH, AND THE CONTROL FOR EACH")
    print("   1. SILICON, not wiring. SETTLED, and the answer was silicon:")
    print("      across two unrelated S3 boards every measurable pin at")
    print("      GPIO >= 38 reads 3644/3650 while 1-21 read ~3849, and which")
    print("      pins are measurable flips between boards while the VALUE")
    print("      follows the pin number. A near-baseline cluster is a pad")
    print("      region of the die and carries no board information.")
    print("      Control: a second board, same sweep.")
    print("        pin_decay_replay.py --compare boardA=a.log boardB=b.log")
    print("   2. ORDER, not identity. STILL OPEN. This sweep ran %s, so pin"
          % run.order())
    print("      number and measurement position are the same axis. Isolation")
    print("      is WITHIN a measurement; it does not make inert a device")
    print("      enabled two pins earlier that stayed on.")
    print("      Control: the same board swept the other way.")
    print("        decay order=down, then")
    print("        pin_decay_replay.py --compare up=a.log down=b.log")
    print("   Until the control that applies has come back, a cluster here is")
    print("   a candidate and not a bus.")


def bundles(pins, numeric, codes, state):
    """Which pins form a bundle, which is the thing a bus actually is.

    The goal is not "is this pin connected" but "which pins belong together and
    which bus is that". A bus is a RELATION, and the physics reaches it more
    directly than it reaches single-pin classification: pins routed together to
    one connector share trace length and load, so they share capacitance, so
    they cluster - and the cardinality of a cluster is close to a bus-type
    classifier on this corpus.

    That is a different kind of evidence from a loaded/free set, and it is
    exactly what a 6-pin e-paper map cannot supply today: "these six pins form
    one bundle, plus a separate two-pin pull-up pair" is a structural
    constraint the corpus can be matched against even when no individual pin is
    identifiable. DETECTION-STRATEGY.md S6 is the case it is aimed at.

    It is also the decision criterion for the deferred pairwise sweep: if
    bundles fall out of these independent per-pin readings, confirming them
    pairwise is worth building; if nothing clusters here, it will not help.
    """
    found = []
    print("\n== BUNDLES: which pins look routed together ==")
    print("   a bus is a relation, not a per-pin property. Pins going to one")
    print("   connector share trace length and load, so they share capacitance")
    print("   and cluster. The TIGHTNESS of a cluster is the evidence and its")
    print("   CARDINALITY suggests the bus. Nothing is driven to learn this.")

    found += bundle_pullups(pins, codes, state)
    found += bundle_clusters(pins, numeric, state)
    return sorted(set(found), reverse=True)



def corpus_boards(corpus_path):
    """The corpus's board list, or None with the reason already printed.

    Every way of having no boards is reported as itself - missing, malformed,
    empty - because "narrowed to 0 of 0" is the shape of a false result."""
    try:
        import yaml
    except ImportError:
        print("\n== corpus narrowing ==\n   needs PyYAML (present on a tinylab)")
        return None
    try:
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(
            os.path.abspath(__file__)))), "tools", "harvest_boards"))
        import store
        doc = store.load_corpus(corpus_path)
    except (IOError, OSError):
        print("\n== corpus narrowing ==\n   %s not found" % corpus_path)
        return None
    except yaml.YAMLError as err:
        print("\n== corpus narrowing ==\n   %s does not parse: %s"
              % (corpus_path, err))
        return None
    boards = (doc or {}).get("boards") or []
    if not boards:
        print("\n== corpus narrowing ==\n   %s carries no boards, so there is"
              " nothing to narrow" % corpus_path)
        return None
    return boards


def corpus_narrowing(sizes, corpus_path, controlled=False):
    """Does an observed structure narrow the corpus, and by how much?

    The same discriminability question the removed `probe/test/corpus_discriminability.py`
    answers for the binary inventory, asked of bundle CARDINALITY instead - so
    it is deliberately the same shape, reading the same file. Fold it into that
    script when the two land together rather than keeping two analyses.

    A figure of the form "bundle structure alone cuts 261 boards to N" is what
    decides whether any of this is worth building on.
    """
    boards = corpus_boards(corpus_path)
    if boards is None:
        return
    print("\n== corpus narrowing, on OUTLIER cardinality ==")
    print("   %d boards in %s" % (len(boards), corpus_path))
    print("   Outliers, not near-baseline bucket sizes: a cluster at the")
    print("   median is the die's own pad groups and would narrow the corpus")
    print("   to whatever the die happens to look like. That is the mistake")
    print("   this line used to make.")
    if not controlled:
        print("   CONDITIONAL. Every figure below holds only if the control")
        print("   for the confound that applies has come back - see the")
        print("   confounds printed above. Nothing here identifies a bus off")
        print("   one transcript.")

    def map_size(b):
        pins = b.get("pins") or {}
        n = 0
        for v in pins.values():
            if isinstance(v, list):
                n += len([x for x in v if isinstance(x, int) and x >= 0])
            elif isinstance(v, int) and v >= 0:
                n += 1
        return n

    hist = collections.Counter(map_size(b) for b in boards)
    if not sizes:
        print("   no pin was %gx off this run's median, so this run offers"
              % OUTLIER_X)
        print("   nothing to narrow on. That is a result, and on a board with")
        print("   nothing attached it is the correct one.")
        print("   For reference, the corpus's own display-map sizes:")
        for n in sorted(hist):
            print("     %2d pins  %3d boards" % (n, hist[n]))
        return
    for n in sizes:
        # +-2 pins, because a real group loses a pin the grid could not
        # measure (a strap, a reserved pin) and gains one that shares a rail.
        survivors = [b for b in boards if abs(map_size(b) - n) <= 2]
        print("   a %d-pin group (+-2) leaves %d of %d boards  (%.0f%% cut)"
              % (n, len(survivors), len(boards),
                 100.0 * (1 - len(survivors) / float(len(boards)))))
        if len(survivors) <= 12:
            print("     %s" % sorted(b.get("id", "?") for b in survivors))


# ---- cross-run differential ----------------------------------------------
#
# The same shape UI-39 uses: a configuration that CANNOT have the property is
# the oracle. Two boards cannot share a board-specific value, so what they
# share is the die. One board swept both ways cannot change its wiring between
# the runs, so a value that moves with position is the sweep and not the pin.
# This is the analysis that retired the bundle result, so it is a mode rather
# than something somebody has to think of.


def agrees(a, b, pct=SAME_PCT):
    lo, hi = (a, b) if a <= b else (b, a)
    return lo > 0 and (hi - lo) * 100.0 / lo <= pct


def keyed(run, cell, by):
    """{key: value} for one cell, keyed on the pin or on its place in the sweep."""
    vals = cell_values(run, cell)
    if by == "gpio":
        return vals
    return {run.seq[p]: v for p, v in vals.items() if p in run.seq}


def agreement(runs, cell, by):
    """(agreeing, compared) over the keys every run has a reading for."""
    maps = [keyed(r, cell, by) for r in runs]
    shared = set(maps[0])
    for m in maps[1:]:
        shared &= set(m)
    ok = sum(1 for k in shared
             if all(agrees(maps[0][k], m[k]) for m in maps[1:]))
    return ok, len(shared)


def report_differential_cell(runs, cell, what):
    vals = [cell_values(r, cell) for r in runs]
    shared = set(vals[0])
    for v in vals[1:]:
        shared &= set(v)
    print("\n  %s   %s" % (cell, what))
    if not shared:
        print("    no pin has a numeric reading in every run")
        return
    common, differ = [], []
    for p in sorted(shared):
        vs = [v[p] for v in vals]
        (common if all(agrees(vs[0], x) for x in vs[1:]) else differ).append((p, vs))
    print("    COMMON to every run (%d pins) - the die, or the measurement "
          "itself," % len(common))
    print("    never the board: %s" % [p for p, _ in common])
    if not differ:
        print("    DIFFER: none. Nothing in this column distinguishes the runs.")
        return
    print("    DIFFER (%d pins) - the informative half:" % len(differ))
    for p, vs in differ:
        states = "/".join(r.state.get(p, "?") for r in runs)
        print("      gpio %-3d %-34s  %s"
              % (p, " vs ".join(str(v) for v in vs), states))


def report_order_effect(runs, cell):
    """Does this column track the pin, or its place in the sweep?

    Only runs swept in different directions can answer it. Swept the same way,
    pin and place are the same partition, so every column agrees with itself
    and the answer printed is "not explained by sweep order" for a run that is
    entirely explained by it."""
    if len({r.order().split()[0] for r in runs}) < 2:
        return
    g_ok, g_n = agreement(runs, cell, "gpio")
    s_ok, s_n = agreement(runs, cell, "seq")
    if not g_n and not s_n:
        return
    print("    keyed on gpio  %d of %d agree   |   keyed on seq  %d of %d agree"
          % (g_ok, g_n, s_ok, s_n))
    if s_n and g_n and s_ok > g_ok:
        print("      -> values track POSITION IN THE SWEEP better than pin")
        print("         identity. On runs that swept different directions that")
        print("         is an order artefact and the per-pin result does not")
        print("         survive it.")
    elif g_n and g_ok >= s_ok:
        print("      -> values track PIN IDENTITY at least as well as position,")
        print("         so this column is not explained by sweep order.")


def run_from(trials, summaries, headers, skipped, lines, label="run"):
    """A Run carrying the transcript-level counts every report prints."""
    run = collect(trials, summaries, label)
    run.headers, run.skipped, run.lines = headers, skipped, lines
    return run


def report_compare(labelled):
    """Two or more transcripts: what is common, and what differs.

    No `--corpus`: narrowing is a single-run structure question, and taking
    the argument here without reading it accepted a path and ignored it."""
    runs = [run_from(*read_records(paths), label=label)
            for label, paths in labelled]
    print("== cross-run differential ==")
    for r in runs:
        print("  %-12s %3d pins  order=%-12s  %d trial / %d summary record(s)"
              "  source: %s"
              % (r.label, len(r.pins), r.order(), r.n_trials, r.n_summaries,
                 ", ".join(r.sources_used()) or "none"))
    if len(runs) < 2:
        print("\n  --compare needs two or more transcripts. With one, it is the")
        print("  single-run report that a --compare cannot improve on.")
        return 1
    orders = {r.order().split()[0] for r in runs}
    print("\n  WHAT A DIFFERENCE HERE WOULD MEAN")
    if len(orders) > 1:
        print("   these runs swept in DIFFERENT directions, so a value that")
        print("   follows position rather than pin identity is an ORDER")
        print("   artefact. That is the second confound, and this settles it.")
    else:
        print("   these runs swept in the SAME direction, so order is held")
        print("   constant and a difference is the BOARD. A value common to")
        print("   every run is the die and carries no board information.")
        print("   To settle order instead, sweep one board `decay order=down`")
        print("   and compare that against its own ascending run.")
    print("   A third reading of a difference, when the two runs are the same")
    print("   board in the same order but measured pin-by-pin against all-at-")
    print("   once: pins whose timing MOVES between the two share a net. The")
    print("   delta is then the coupling measurement, not an inconsistency.")
    for cell, what in CELLS:
        report_differential_cell(runs, cell, what)
        report_order_effect(runs, cell)
    print("\n  states, where the runs disagree about what a pin is:")
    # Pins every run measured. A pin missing from one run has no second word
    # to disagree with, and listing it here contradicts the note below.
    both = set(runs[0].pins).intersection(*[set(r.pins) for r in runs[1:]])
    moved = [(p, [r.state[p] for r in runs]) for p in sorted(both)
             if len({r.state[p] for r in runs}) > 1]
    if not moved:
        print("    none - every pin got the same word in every run")
    for p, words in moved:
        print("    gpio %-3d %s" % (p, " vs ".join(words)))
    print("\n  A pin measurable in one run and not another is not a")
    print("  disagreement about its value: the value simply was not taken.")
    report_caveats()
    return 0


def fmt_auc(v):
    if v is None:
        return "   --  (a class was empty)"
    # Distance from 0.5 is the information; the direction is separate.
    return "%5.3f  (%s)" % (v, "loaded reads higher" if v >= 0.5 else "free reads higher")


def report_spread(pins, numeric):
    """Within-pin spread, printed BEFORE any separation figure on purpose."""
    # Spread first, deliberately: a column whose within-pin spread swamps its
    # between-class gap has not measured anything, whatever its AUC says.
    print("\n== within-pin spread across repeats (max/min) ==")
    print("   a column whose spread is comparable to its class gap below has")
    print("   not measured anything, whatever its AUC says")
    for cell, _ in CELLS:
        ratios = []
        for p in pins:
            vs = numeric[p].get(cell, [])
            if len(vs) >= 2 and min(vs) > 0:
                ratios.append(max(vs) / float(min(vs)))
        if ratios:
            ratios.sort()
            med = ratios[len(ratios) // 2]
            print("  %-14s median %5.2fx   worst %6.2fx   over %d pins"
                  % (cell, med, ratios[-1], len(ratios)))
        else:
            print("  %-14s no pin produced two numeric repeats" % cell)


def report_cell_codes(cell, pins, codes, loaded):
    """Outcome codes counted per class. A code that only ever lands on one
    class is a perfect discriminator, and a numeric AUC cannot see it because
    it dropped those rows."""
    by = {"loaded": collections.Counter(), "free": collections.Counter()}
    for p in pins:
        for c in codes[p].get(cell, []):
            by["loaded" if loaded[p] else "free"][c] += 1
    if not (by["loaded"] or by["free"]):
        return
    print("    outcome codes      loaded %s | free %s"
          % (dict(by["loaded"]) or "-", dict(by["free"]) or "-"))
    for c in set(by["loaded"]) | set(by["free"]):
        only = None
        if by["loaded"][c] and not by["free"][c]:
            only = "loaded"
        elif by["free"][c] and not by["loaded"][c]:
            only = "free"
        if only:
            print("      '%s' appears only on %s pins - on this board that code "
                  "alone is the discriminator" % (c, only))


def report_cell_threshold(pos, neg):
    """The plainer version of the AUC: the best single threshold and how many
    pins it still gets wrong. An AUC of 0.8 with everything misclassified is a
    column that ranks and does not decide, and the run should be told which."""
    bt = best_threshold(pos, neg)
    if not bt:
        return
    thr, wrong, direction = bt
    n = len(pos) + len(neg)
    print("    best threshold     loaded if value %s %d  -  %d of %d pins wrong"
          % (direction, thr, wrong, n))
    if wrong == 0:
        verdict = "separates cleanly on this board"
    elif wrong <= max(1, n // 10):
        verdict = "separates with a few exceptions"
    else:
        verdict = "ranks at best; does not decide"
    print("    VERDICT            %s" % verdict)


def report_one_cell(cell, what, pins, numeric, codes, pos_pins, neg_pins, loaded):
    """One column: its distributions, its AUC, its threshold, and its codes."""
    # The minimum over repeats: preemption and interrupts can only make a
    # reading longer, never shorter, so min is the estimator - not mean, which
    # carries every scheduler tick straight into the answer.
    pos = [min(numeric[p][cell]) for p in pos_pins if numeric[p].get(cell)]
    neg = [min(numeric[p][cell]) for p in neg_pins if numeric[p].get(cell)]
    print("\n  %s   %s" % (cell, what))
    print("    numeric readings   loaded %d / free %d" % (len(pos), len(neg)))
    for name, vs in (("loaded", pos), ("free", neg)):
        if vs:
            print("    %-7s min %-9d median %-9d max %d"
                  % (name, min(vs), sorted(vs)[len(vs) // 2], max(vs)))
    print("    AUC                %s" % fmt_auc(auc(pos, neg)))
    report_cell_threshold(pos, neg)
    report_cell_codes(cell, pins, codes, loaded)



def report_separation(pins, numeric, codes, pos_pins, neg_pins, loaded):
    """Per cell: how well it separates the two classes the inventory named."""
    print("\n== separation, per cell ==")
    print("   AUC 0.5 is no information. 0 and 1 are both perfect.")
    for cell, what in CELLS:
        report_one_cell(cell, what, pins, numeric, codes,
                        pos_pins, neg_pins, loaded)

def pulled_ratios(pins, numeric):
    """fall_pd_cyc / rise_pu_cyc per pin: the same capacitance through the two
    different internal pulls, so on a linear net every pin shares one value."""
    out = {}
    for p in pins:
        up = numeric[p].get("rise_pu_cyc", [])
        dn = numeric[p].get("fall_pd_cyc", [])
        if up and dn and min(up) > 0 and min(dn) > 0:
            out[p] = min(dn) / float(min(up))
    return out


def report_asymmetry(pins, numeric, state, loaded, pos_pins, neg_pins):
    """The one comparison here that needs no calibration at all."""
    print("\n== pulled-row asymmetry: fall_pd_cyc / rise_pu_cyc ==")
    print("   the same capacitance through two different resistors, so a linear")
    print("   net tracks. Disagreement means something asymmetric is attached,")
    print("   and asymmetric means a diode - which is the clamp being hunted.")
    print("   This rests on the two internal pulls matching each other and")
    print("   never on either being 45 kohm.")
    ratios = pulled_ratios(pins, numeric)
    if not ratios:
        print("   no pin produced both pulled readings")
        return
    vals = sorted(ratios.values())
    med = vals[len(vals) // 2]
    print("   median ratio %.2f over %d pins (the die's own pull mismatch)"
          % (med, len(vals)))
    # The median IS the die's pull mismatch, so an outlier against it is a pin
    # with something asymmetric attached rather than a calibration error.
    outliers = [(p, r) for p, r in sorted(ratios.items())
                if med > 0 and (r / med > 2.0 or med / r > 2.0)]
    if not outliers:
        print("   no pin is more than 2x off the median: no asymmetry found")
    else:
        print("   pins more than 2x off that median:")
        for p, r in outliers:
            print("     gpio %-3d ratio %6.2f  state %-10s %s"
                  % (p, r, state[p], "loaded" if loaded[p] else "free"))
    print("   AUC                %s"
          % fmt_auc(auc([ratios[p] for p in pos_pins if p in ratios],
                        [ratios[p] for p in neg_pins if p in ratios])))


def report_unstable(trials, summaries):
    """Pins that would not settle - evidence in two opposite directions.

    Two eras of transcript, and both are read. Before 2026-09-19 the firmware
    put a -4 in the float column whenever a crossing bounced; it reports the
    first crossing now and calls a pin unstable on the SPREAD of first-crossing
    times, because a slow ramp through an input with no hysteresis bounces
    whatever is attached. A bounce count is still printed - it is what
    separates a driven pin from one picking up EMI - but it is no longer a
    verdict.
    """
    print("\n== pins that would not stabilise ==")
    print("   ambiguous on purpose: something DRIVING the pin (periodic, near")
    print("   full swing) is an active peripheral announcing itself; something")
    print("   driving NOTHING (irregular, small) is a high-Z node picking up")
    print("   EMI. The crossing timestamps are what tell them apart.")
    found = _unstable_verdicts(summaries)
    for rec in sorted(trials, key=lambda r: (r.get("gpio", 0), r.get("trial", 0))):
        for side in ("rise", "fall"):
            found |= _bounce_shape(rec, side)
    if not found:
        print("   none")


def _unstable_verdicts(summaries):
    """The firmware's own verdict per pin, and the number behind it."""
    found = False
    for rec in sorted(summaries, key=lambda r: r.get("gpio", 0)):
        if not rec.get("unstable"):
            continue
        found = True
        pct = rec.get("float_spread_pct")
        print("   gpio %-3d %s"
              % (rec.get("gpio"),
                 rec.get("why") or "reported unstable with no reason given"))
        if isinstance(pct, int):
            print("            first-crossing spread across repeats: %s"
                  % ("%d%%" % pct if pct >= 0 else "not comparable"))
    return found


def _bounce_shape(rec, side):
    """One trial's crossing pattern, where there was more than one crossing."""
    edges = rec.get("%s_edges" % side, 0)
    if rec.get("%s_float_us" % side) != -4 and edges < 2:
        return False
    at = [t for t in rec.get("%s_at" % side, []) if t is not None and t >= 0]
    gaps = [at[i + 1] - at[i] for i in range(len(at) - 1)]
    regular = len(gaps) >= 2 and max(gaps) <= 2 * max(1, min(gaps))
    print("   gpio %-3d trial %d %s: %d edges at %s over %s us - %s"
          % (rec.get("gpio"), rec.get("trial", -1), side, edges, at,
             rec.get("%s_watch_us" % side, "?"),
             "regular (looks driven)" if regular
             else "clustered/irregular (looks like threshold bounce or pickup)"))
    return True


def report_adc(summaries):
    """The settled divider, secondary, with its blind spot stated."""
    adc = [s for s in summaries if s.get("adc")]
    print("\n== settled voltage, where the pin has an ADC (secondary) ==")
    print("   BLIND SPOT: a POWERED display input is high-impedance with no DC")
    print("   path, so a static reading there is whatever the internal pull set")
    print("   and says nothing. No mv anomaly is NOT evidence a pin is")
    print("   unconnected. It sees resistive attachments, and it sees a")
    print("   connected-but-UNPOWERED input pinned near 0.6 V by its clamp.")
    if not adc:
        print("   no summary record reported a usable ADC channel")
    else:
        held = adc[0].get("adc_pull_held")
        if held != 1:
            print("   adc_pull_held=%s: the internal pull does NOT survive into a"
                  % held)
            print("   conversion on this part, so these are a floating pad and not")
            print("   a divider. Reported, not interpreted.")
        for s in sorted(adc, key=lambda r: r.get("gpio", 0)):
            up = s.get("mv_up", [])
            dn = s.get("mv_dn", [])
            flag = ""
            if len(up) == 2 and all(isinstance(v, int) and v >= 0 for v in up):
                if 300 <= min(up) <= 1200:
                    flag = "  <- pinned well below the rail under a pull-up: a clamp into a dead rail looks like this"
                if abs(up[0] - up[1]) > 150:
                    flag += "  <- the two readings disagree by >150 mV: moving, not settled"
            print("   gpio %-3d %-10s %-6s mv_up %-14s mv_dn %-14s%s"
                  % (s.get("gpio"), s.get("state", "?"),
                     "loaded" if s.get("loaded") else "free",
                     up, dn, flag))


# ---- N+1 coupling (HW-27) --------------------------------------------------
#
# A `couple` reading (H held, U released and watched) is the SAME experiment
# as the isolated rise_float_us/fall_float_us cells above (U released and
# watched with every pin Hi-Z), just with a neighbour held - so the two are
# directly comparable within one transcript, no unit conversion or model.

def couple_baseline_cell(direction):
    """Which isolated decay cell is the same experiment as this couple
    direction, run with H held instead of Hi-Z."""
    return "rise_float_us" if direction == "up" else "fall_float_us"


def read_couple_records(paths):
    """Every {"t":"couple"} object, split into `data` (a declined line or a
    (h, dir) reading) and `headers` (`phase` begin/done)."""
    recs, skipped, lines = _read_tagged(paths, "couple")
    headers, rest = _split_headers(recs)
    data = [rec for rec in rest if "declined" in rec or "u" in rec]
    return data, headers, skipped, lines


def find_couplings(run, data):
    """(h, dir, u, t_couple, iso_us) for every U that crossed, while H was
    held, faster than U ever crossed on its own in THIS transcript's own
    decay sweep.

    Two shapes, both raw firmware numbers and neither an inference this
    function is not entitled to: `iso_us` is None when the isolated sweep
    never saw U cross at all (no_cross, no_start, ...) and U crossed once H
    was held anyway - the qualitative case, no ratio needed. Otherwise a
    candidate needs OUTLIER_X - the same factor report_outliers() already
    uses for a pin against the run's own median - because a modest speed-up
    is what run-to-run jitter and a warmer die look like, not a signal.
    """
    out = []
    for rec in data:
        if "declined" in rec:
            continue
        h, direction = rec.get("h"), rec.get("dir")
        cell = couple_baseline_cell(direction)
        us_list = rec.get("u") or []
        first_us = rec.get("first_us") or []
        for u, t_couple in zip(us_list, first_us):
            if not isinstance(t_couple, int) or isinstance(t_couple, bool) \
               or t_couple < 0:
                continue                          # no_cross/no_start: no evidence
            iso_vals = run.numeric.get(u, {}).get(cell) or []
            if iso_vals:
                iso_us = min(iso_vals)
                if t_couple * OUTLIER_X <= iso_us:
                    out.append((h, direction, u, t_couple, iso_us))
            elif run.codes.get(u, {}).get(cell):
                out.append((h, direction, u, t_couple, None))
    return out


def report_couple(run, paths):
    """Section printed after the isolated-sweep report, when the same
    transcript also carries the HW-27 coupling phase. Absent entirely on a
    transcript predating it - that is reported, not treated as a failure."""
    data, headers, skipped, lines = read_couple_records(paths)
    print("\n== N+1 coupling (HW-27): does holding one pin move another? ==")
    print("  couple lines           %d" % lines)
    print("  unparseable, skipped   %d" % skipped)
    if not lines:
        print("  none - either this firmware predates HW-27, or `decay` was")
        print("  cut short before its second phase started.")
        return
    print_conditions(headers)

    candidates = find_couplings(run, data)
    if not candidates:
        print("\n  No (H, U) pair crossed faster with a neighbour held than U")
        print("  ever crossed alone in this transcript's own decay sweep.")
        print("  That is a fact about this run, not proof nothing on this")
        print("  board couples - see the caveats below.")
        return
    print("\n  %d candidate pair(s) - U moved faster with H held than U ever"
          % len(candidates))
    print("  moved on its own, in this same run:")
    for h, direction, u, t_couple, iso_us in sorted(
            candidates, key=lambda c: (c[0], c[1], c[2])):
        if iso_us is None:
            print("    H=%-3d dir=%-4s U=%-3d  %6d us held  (never crossed "
                  "isolated within its own cap)" % (h, direction, u, t_couple))
        else:
            print("    H=%-3d dir=%-4s U=%-3d  %6d us held vs %6d us isolated "
                  "(%.1fx)" % (h, direction, u, t_couple, iso_us,
                                float(iso_us) / max(t_couple, 1)))
    print("\n  A candidate here is where to point a multimeter next, on THIS")
    print("  board - not a proven enable/reset net. Two other pins routed to")
    print("  the same net, a shared decoupling cap, or plain EMI on a long")
    print("  floating trace can all look like this from one run.")


def report_caveats():
    """What a reader must not take this output to have established."""
    print("\n== what this does not establish ==")
    print("   Nothing here has been seen on hardware by whoever wrote it. Every")
    print("   figure above is a restatement of a transcript; two boards are")
    print("   comparable only where the conditions line printed at the top")
    print("   matches, and panel supply state is NOT in it because the firmware")
    print("   cannot read it. A cluster within one run is a candidate and not a")
    print("   bus - see the confounds and their controls, printed above and not")
    print("   buried here, because a reader who stopped at the cluster list is")
    print("   how the bundle result got believed in the first place.")


def print_conditions(headers):
    for h in headers:
        bits = []
        for k in ("chip", "rev", "cpu_mhz", "trials", "pull_cap_cyc",
                  "pull_cap_us", "float_cap_us", "watch_us", "parked",
                  "unparked", "order", "only_gpio", "spread_pct", "temp_dc",
                  "adc_pull_held", "pins", "unstable", "ms",
                  "cap_us", "settle_ms", "h_pins"):
            if k in h:
                bits.append("%s=%s" % (k, h[k]))
        if bits:
            print("  conditions             %s" % " ".join(bits))


def default_corpus():
    root = os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))))
    return os.path.join(root, "boards", "reference")


def report(paths, corpus=None):
    corpus = corpus or default_corpus()
    trials, summaries, headers, skipped, lines = read_records(paths)
    print("== transcript ==")
    print("  decay lines            %d" % lines)
    print("  unparseable, skipped   %d" % skipped)
    print("  per-trial records      %d" % len(trials))
    print("  per-pin summaries      %d" % len(summaries))
    print_conditions(headers)
    if not trials and not summaries:
        print("\nNo decay records found at all - neither per-trial nor summary.")
        print("Run `decay` on the board and capture the console output.")
        return 1

    run = run_from(trials, summaries, headers, skipped, lines)
    used = run.sources_used()
    print("  readings taken from    %s" % ", ".join(used))
    if used == ["summary"]:
        print("     SUMMARY ONLY. Every figure below comes from a [min,max]")
        print("     RANGE, not from a sample: the spread check is that range")
        print("     rather than a measured scatter, and a code inside one")
        print("     cannot be named - it is only known to be a code.")
        print("     Capture the per-trial lines for the rest.")
    pins = run.pins
    numeric, codes, state, loaded = run.numeric, run.codes, run.state, run.loaded
    pos_pins = [p for p in pins if loaded[p]]
    neg_pins = [p for p in pins if not loaded[p]]
    print("\n== the two classes, as the inventory called them ==")
    print("  loaded  %2d pins: %s" % (len(pos_pins), pos_pins))
    print("  free    %2d pins: %s" % (len(neg_pins), neg_pins))
    if not pos_pins or not neg_pins:
        print("\n  One class is empty, so nothing here can separate them. That is")
        print("  a fact about this board, not about the method.")

    sizes = report_outliers(run)
    report_spread(pins, numeric)
    report_separation(pins, numeric, codes, pos_pins, neg_pins, loaded)
    report_asymmetry(pins, numeric, state, loaded, pos_pins, neg_pins)
    bundles(pins, numeric, codes, state)
    report_confounds(run)
    corpus_narrowing(sizes, corpus)

    report_unstable(trials, summaries)
    report_adc(summaries)
    report_couple(run, paths)
    report_caveats()
    return 0



# ---- selftest ------------------------------------------------------------
#
# Synthetic records, not a recorded board: this checks the ARITHMETIC and the
# parser, and it is not evidence about any hardware. The distinction matters
# enough to be in the output, because a green selftest here has repeatedly
# been read in this project as a green run there.

SELFTEST = [
    '{"t":"decay","phase":"begin","chip":9,"rev":2,"cpu_mhz":240,"trials":3,'
    '"pull_cap_cyc":240000,"float_cap_us":20000,"watch_us":3000,"parked":34,'
    '"unparked":15,"adc_pull_held":1}',
    'garbage that is not json {"t":"decay" oops',
]
for _pin, _loaded, _rise, _fall in ((4, True, 900, 400), (5, True, 850, 420),
                                    (6, False, 120, 9000), (7, False, 140, 9500)):
    for _t in range(2):
        SELFTEST.append(
            '{"t":"decay","gpio":%d,"trial":%d,"state":"%s","loaded":%s,'
            '"idle":0,"rise_pu_cyc":%d,"fall_pd_cyc":%d,"rise_float_us":%d,'
            '"rise_edges":1,"rise_at":[%d,-1,-1],"rise_watch_us":3000,'
            '"fall_float_us":%d,"fall_edges":1,"fall_at":[%d,-1,-1],'
            '"fall_watch_us":3000,"pull_cap_cyc":240000,"float_cap_us":20000,'
            '"cpu_mhz":240,"iso":"all others Hi-Z, no pull"}'
            % (_pin, _t, "held_low" if _loaded else "free", str(_loaded).lower(),
               _rise, _fall, _rise * 10, _rise * 10, _fall * 10, _fall * 10))
SELFTEST.append(
    '{"t":"decay","gpio":8,"trial":0,"state":"free","loaded":false,"idle":1,'
    '"rise_pu_cyc":-1,"fall_pd_cyc":-2,"rise_float_us":-4,"rise_edges":6,'
    '"rise_at":[100,200,300],"rise_watch_us":3100,"fall_float_us":-1,'
    '"fall_edges":0,"fall_at":[-1,-1,-1],"fall_watch_us":20000,'
    '"pull_cap_cyc":240000,"float_cap_us":20000,"cpu_mhz":240}')
SELFTEST.append(
    '{"t":"decay","gpio":4,"summary":true,"state":"held_low","loaded":true,'
    '"idle":0,"trials_done":2,"unstable":false,"why":"","rise_pu_cyc":[900,900],'
    '"fall_pd_cyc":[400,400],"rise_float_us":[9000,9000],'
    '"fall_float_us":[4000,4000],"adc":true,"mv_up":[640,660],'
    '"mv_dn":[20,22],"adc_pull_held":1}')
# Two pins an external pull-up holds: the internal pull-down cannot reach 0,
# so `rise_pu_cyc` is no_start. gpio 8 above is the opposite case - held LOW,
# `fall_pd_cyc` no_start - and reading that column instead named these two
# wrong for as long as the detector existed. The second carries a trailing
# prompt echo, which is what a hand-pasted transcript actually looks like.
for _pin, _tail in ((30, ""), (31, "probe> ")):
    SELFTEST.append(
        '{"t":"decay","gpio":%d,"trial":0,"state":"free","loaded":false,'
        '"idle":1,"rise_pu_cyc":-2,"fall_pd_cyc":420,"rise_float_us":-1,'
        '"rise_edges":0,"rise_at":[-1,-1,-1],"rise_watch_us":20000,'
        '"fall_float_us":-1,"fall_edges":0,"fall_at":[-1,-1,-1],'
        '"fall_watch_us":20000}%s' % (_pin, _tail))
SELFTEST.append(
    '{"t":"decay","phase":"done","pins":7,"unstable":1,"ms":2400}')

# Summary records ONLY, which is what a transcript pasted out of a long
# console session usually is. A code inside a [min,max] collapses to -1 and
# cannot be named, so the parser must say "a code" and never "no_cross".
SUMMARY_ONLY = [
    '{"t":"decay","phase":"begin","chip":9,"rev":2,"cpu_mhz":160,"trials":3,'
    '"pull_cap_cyc":160000,"float_cap_us":20000,"order":"ascending",'
    '"only_gpio":-1,"temp_dc":412,"adc_pull_held":-1}',
]
for _pin, _seq, _st, _ld, _pu, _fl in ((1, 0, "free", False, 3849, 11569),
                                       (2, 1, "free", False, 3849, 12305),
                                       (8, 2, "active", True, 116840, -1),
                                       (19, 3, "held_high", True, -1, -1),
                                       (46, 4, "free", False, 3644, -1)):
    SUMMARY_ONLY.append(
        '{"t":"decay","gpio":%d,"seq":%d,"summary":true,"state":"%s",'
        '"loaded":%s,"idle":1,"trials_done":3,"unstable":false,'
        '"float_spread_pct":1,"why":"","rise_pu_cyc":[%d,%d],'
        '"fall_pd_cyc":[%d,%d],"rise_float_us":[-1,-1],'
        '"fall_float_us":[%d,%d],"rise_edges":[0,0],"fall_edges":[1,3],'
        '"adc":false,"mv_up":[-1,-1],"mv_dn":[-1,-1],"adc_pull_held":-1}'
        % (_pin, _seq, _st, str(_ld).lower(), _pu, _pu, _pu, _pu, _fl, _fl))
SUMMARY_ONLY.append('{"t":"decay","phase":"done","pins":5,"unstable":0,'
                    '"ms":2400,"temp_dc":448}')


PINS_8 = (10, 11, 12, 13, 20, 21, 22, 23)
# Eight values no two of which are within SAME_PCT of each other, so "these
# two agree" is never an accident of the numbers chosen.
VALUE_8 = (1000, 1200, 1500, 2000, 3000, 5000, 8000, 13000)


def _two_run_fixture(positional):
    """One board swept both ways, with a KNOWN answer.

    `positional`: every pin reports the value belonging to its PLACE in the
    sweep. That is what an order artefact looks like - reversing the sweep
    moves every per-pin value and leaves every per-place value alone.
    Otherwise every pin reports its own value whichever way the sweep ran,
    which is what a real per-pin measurement looks like. The two cases have to
    come out opposite ways round, or the differential is measuring nothing.
    """
    head = ('{"t":"decay","phase":"begin","chip":9,"cpu_mhz":160,'
            '"order":"%s","only_gpio":-1}')
    up, down = [head % "ascending"], [head % "descending"]
    for seq, pin in enumerate(PINS_8):
        for recs, reverse in ((up, False), (down, True)):
            place = (len(PINS_8) - 1 - seq) if reverse else seq
            v = VALUE_8[place] if positional else VALUE_8[seq]
            recs.append(
                '{"t":"decay","gpio":%d,"seq":%d,"summary":true,'
                '"state":"free","loaded":false,"idle":1,"trials_done":3,'
                '"unstable":false,"float_spread_pct":0,"why":"",'
                '"rise_pu_cyc":[%d,%d],"fall_pd_cyc":[%d,%d],'
                '"rise_float_us":[-1,-1],"fall_float_us":[-1,-1],'
                '"adc":false,"mv_up":[-1,-1],"mv_dn":[-1,-1],'
                '"adc_pull_held":-1}' % (pin, place, v, v, v, v))
    return up, down


def _write(lines):
    import tempfile
    fd, path = tempfile.mkstemp(suffix=".jsonl")
    with os.fdopen(fd, "w") as fh:
        fh.write("\n".join(lines) + "\n")
    return path


def _selftest_summary_only():
    path = _write(SUMMARY_ONLY)
    try:
        trials, summaries, _, _, _ = read_records([path])
        assert not trials and len(summaries) == 5, (len(trials), len(summaries))
        run = collect(trials, summaries)
        assert run.sources_used() == ["summary"], run.sources_used()
        # THE assertion that guards the whole analysis, on this path too.
        for pin in run.pins:
            for vs in run.numeric[pin].values():
                assert all(v >= 0 for v in vs), (pin, vs)
        # A summary cannot name the code it collapsed, and must not guess.
        assert CODE_FROM_SUMMARY in run.codes[19]["rise_pu_cyc"]
        assert "no_cross" not in run.codes[19]["rise_pu_cyc"]
        assert run.seq[8] == 2 and run.order() == "ascending"
        # Both ends of the [min,max], because that range is the only spread a
        # summary-only transcript has and report_spread needs two values.
        assert run.numeric[1]["rise_pu_cyc"] == [3849, 3849], \
            run.numeric[1]["rise_pu_cyc"]
        # The headline: 116840 against a median of 3849 is the one outlier.
        med, out = outliers(run, "rise_pu_cyc")
        assert med == 3849, med
        assert [p for p, _, _ in out] == [8], out
        assert report([path]) == 0
    finally:
        os.unlink(path)


def _selftest_differential():
    for positional in (True, False):
        up, down = _two_run_fixture(positional)
        pu, pd = _write(up), _write(down)
        try:
            a = collect(*read_records([pu])[:2], label="up")
            b = collect(*read_records([pd])[:2], label="down")
            assert a.order() == "ascending" and b.order() == "descending"
            g_ok, g_n = agreement([a, b], "rise_pu_cyc", "gpio")
            s_ok, s_n = agreement([a, b], "rise_pu_cyc", "seq")
            assert (g_n, s_n) == (8, 8), (g_n, s_n)
            if positional:
                # Every value belongs to a place, so reversing the sweep moves
                # all eight per-pin values and none of the per-place ones.
                assert (g_ok, s_ok) == (0, 8), (g_ok, s_ok)
            else:
                # Every value belongs to a pin, so the reverse changes nothing
                # per pin - and per place it changes everything.
                assert (g_ok, s_ok) == (8, 0), (g_ok, s_ok)
            assert report_compare([("up", [pu]), ("down", [pd])]) == 0
            # Two runs swept the SAME way cannot answer the order question:
            # pin and place are one partition there, so every column would
            # agree with itself and "not explained by sweep order" would
            # retire a confound that is still open. It prints nothing.
            same = [collect(*read_records([pu])[:2], label=x)
                    for x in ("a", "b")]
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                report_order_effect(same, "rise_pu_cyc")
            assert said.getvalue() == "", said.getvalue()
            # One transcript is not a comparison, and it must say so rather
            # than inventing a second side.
            assert report_compare([("only", [pu])]) == 1
        finally:
            os.unlink(pu)
            os.unlink(pd)


def _selftest_couple():
    """Three U pins against one held H: one that never crossed alone at all
    (qualitative case), one that crossed 36x slower alone than held (ratio
    case), and one whose isolated and held readings agree - which must NOT
    be reported, since nothing here says its coupling detector is trigger
    happy."""
    lines = [SELFTEST[0]]  # the decay begin header, borrowed for a fresh run
    # (gpio, isolated rise_float_us, rise_edges, rise_at[0]) - only the rise
    # column varies here, since every candidate below is dir="up".
    for _pin, _rise_us, _rise_edges, _rise_at in (
            (20, -1, 0, -1),        # never crossed alone at all: qualitative
            (21, 18000, 1, 18000),  # crossed, but 36x slower than held: ratio
            (22, 600, 1, 600)):     # agrees with the held reading: not a candidate
        lines.append(
            '{"t":"decay","gpio":%d,"trial":0,"state":"free","loaded":false,'
            '"idle":0,"rise_pu_cyc":900,"fall_pd_cyc":400,"rise_float_us":%d,'
            '"rise_edges":%d,"rise_at":[%d,-1,-1],"rise_watch_us":20000,'
            '"fall_float_us":9000,"fall_edges":1,"fall_at":[9000,-1,-1],'
            '"fall_watch_us":3000}' % (_pin, _rise_us, _rise_edges, _rise_at))
    lines.append('{"t":"decay","phase":"done","pins":3,"unstable":0,"ms":100}')
    lines.append('{"t":"couple","phase":"begin","cap_us":5000,"settle_ms":1,'
                 '"only_gpio":-1}')
    lines.append('{"t":"couple","h":14,"dir":"up","n":3,'
                 '"u":[20,21,22],"first_us":[300,500,580]}')
    lines.append('{"t":"couple","h":14,"dir":"down","declined":"strap"}')
    lines.append('garbage that is not json {"t":"couple" oops')
    lines.append('{"t":"couple","phase":"done","h_pins":1,"ms":10}')
    path = _write(lines)
    try:
        trials, summaries, headers, skipped, lines_n = read_records([path])
        run = run_from(trials, summaries, headers, skipped, lines_n)
        data, cheaders, cskipped, clines = read_couple_records([path])
        assert cskipped == 1, cskipped           # the garbage line, and only it
        assert len(cheaders) == 2, cheaders      # begin, done
        assert len(data) == 2, data              # the reading, and the decline
        found = find_couplings(run, data)
        # gpio 20: no numeric isolated baseline at all (no_cross) - qualitative.
        # gpio 21: 500 us held vs 18000 us isolated, 36x - well past OUTLIER_X.
        # gpio 22: 580 vs 600 us isolated - agrees, must not appear.
        assert sorted((h, d, u) for h, d, u, _, _ in found) == \
            [(14, "up", 20), (14, "up", 21)], found
        rc = report([path])
        assert rc == 0
    finally:
        os.unlink(path)


def selftest():
    path = _write(SELFTEST)
    try:
        trials, summaries, headers, skipped, lines = read_records([path])
        assert skipped == 1, "the unparseable line must be counted, not guessed at"
        assert len(trials) == 11, len(trials)
        assert len(summaries) == 1, len(summaries)
        run = collect(trials, summaries)
        numeric, codes = run.numeric, run.codes
        # A code must never reach the numeric list - the one mistake that would
        # make every figure above quietly wrong.
        assert numeric[8] == {} or all(v >= 0 for vs in numeric[8].values() for v in vs)
        assert "unstable" in codes[8]["rise_float_us"]
        assert "no_cross" in codes[8]["fall_float_us"]
        # The external-pull-up detector reads the column that answers the
        # question: gpio 8, which something holds LOW, must not be in it.
        assert externally_pulled_up(sorted(codes), codes) == [30, 31], \
            externally_pulled_up(sorted(codes), codes)
        # Per-trial records win over the summary for a pin that has both.
        assert run.source[4]["rise_pu_cyc"] == "trial", run.source[4]
        # A transcript with no `seq` still gets one, from the record order -
        # and says so, because a descending sweep with neither `seq` nor an
        # `order` header is indistinguishable from an ascending one.
        assert run.seq and min(run.seq.values()) == 0
        assert "assumed" in run.order(), run.order()
        # AUC arithmetic, including ties at half credit.
        assert auc([2, 3], [0, 1]) == 1.0
        assert auc([0, 1], [2, 3]) == 0.0
        assert auc([1, 1], [1, 1]) == 0.5
        assert auc([], [1]) is None
        thr, wrong, direction = best_threshold([10, 11], [1, 2])
        assert wrong == 0 and direction == ">=", (thr, wrong, direction)
        # A column that genuinely does not separate must report that it does not.
        assert best_threshold([1, 3], [2, 4])[1] > 0
        # The die's own 5.3% pad-group step must not read as "the same value",
        # or the differential would call a silicon difference a board one.
        assert agrees(3849, 3860) and not agrees(3849, 3644)
        rc = report([path])
        assert rc == 0
    finally:
        os.unlink(path)
    _selftest_summary_only()
    _selftest_differential()
    _selftest_couple()
    print("\nselftest: the arithmetic and the parser, over per-trial records,")
    print("summary-only records, a two-run differential and the HW-27 coupling")
    print("section, each with a known answer. Synthetic records, so this is")
    print("NOT evidence about any board - only that a real transcript would be")
    print("read correctly.")
    return 0


def labelled_paths(args):
    """`LABEL=path` arguments, grouped so one label may take several files."""
    out = collections.OrderedDict()
    for spec in args:
        label, sep, path = spec.partition("=")
        if not sep:
            raise SystemExit("--compare takes LABEL=<transcript>, not %r. The "
                             "label is what the output calls that run, and a "
                             "differential nobody can read the sides of is "
                             "worse than none." % spec)
        out.setdefault(label, []).append(path)
    return list(out.items())


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("transcript", nargs="*", help="captured console output")
    ap.add_argument("--corpus", help="boards/reference (corpus.yaml and boards/<id>.yaml)")
    ap.add_argument("--compare", nargs="+", metavar="LABEL=PATH", default=None,
                    help="two or more labelled transcripts: report what is "
                         "common across them (silicon, or the measurement) "
                         "and what differs (the board, the sweep order, or "
                         "coupling between pins)")
    ap.add_argument("--selftest", action="store_true",
                    help="check the arithmetic against synthetic records")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if args.compare:
        if args.corpus:
            ap.error("--corpus is for the single-run report; a differential "
                     "narrows nothing. Run one transcript with --corpus.")
        return report_compare(labelled_paths(args.compare))
    if not args.transcript:
        ap.error("give a transcript, --compare LABEL=path ..., or --selftest")
    return report(args.transcript, args.corpus)


if __name__ == "__main__":
    import signal
    signal.signal(signal.SIGPIPE, signal.SIG_DFL)   # `| head` is not an error
    sys.exit(main())
