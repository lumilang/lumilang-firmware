#!/usr/bin/env python3
"""Turn a captured `decay` transcript into the comparison it exists to answer.

The probe's decay sweep (`main/pinchar.c`, HW-12) logs and interprets nothing.
This is the interpretation, kept outside the firmware so it can be changed and
re-run against transcripts already taken - which is the whole reason the
firmware logs raw counts and not derived farads or amps.

  python3 probe/test/pin_decay_replay.py <transcript> [...]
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

THE PRIMARY OUTPUT IS BUNDLES, NOT A RANKED PIN LIST. The goal is not "is
this pin connected" but "which pins form a bus, and which bus is it" - and a
bus is a RELATION, not a per-pin property. Pins routed together to one
connector share trace length and load and therefore capacitance, so matched
values group a bundle without anything being driven, and the cardinality of a
bundle is close to a bus-type classifier on this corpus. "These six pins form
one bundle, plus a separate two-pin pull-up pair" is a structural constraint a
6-pin e-paper map can supply and a loaded/free set cannot. Per-pin figures
below are supporting detail.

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
    -4: "unstable",   # crossed, and would not stay crossed
}

# The four cells of the grid, in the order the firmware measures them.
CELLS = [
    ("rise_float_us", "no pull, rising from 0      ~ C/I"),
    ("rise_pu_cyc",   "pull-up, rising from 0      ~ R*C"),
    ("fall_pd_cyc",   "pull-down, falling from 3.3 ~ R*C"),
    ("fall_float_us", "no pull, falling from 3.3   ~ C/I"),
]


def read_records(paths):
    """Every {"t":"decay"} object in the given files.

    Transcripts are pasted by hand out of a serial console, so they carry
    prompt echoes, partial lines and whatever else the operator caught. A line
    that does not parse is skipped and counted - never guessed at - and the
    count is printed, because "the parser silently ate half the run" is the
    failure this reports rather than suffers.
    """
    trials, summaries, headers, skipped, lines = [], [], [], 0, 0
    raws = []
    for path in paths:
        with open(path, "r", errors="replace") as fh:
            raws.extend(fh.read().splitlines())
    for raw in raws:
        # A console line may carry a prompt or a timestamp before the JSON.
        start = raw.find('{"t":"decay"')
        if start < 0:
            continue
        lines += 1
        try:
            rec = json.loads(raw[start:])
        except ValueError:
            skipped += 1
            continue
        if rec.get("phase") in ("begin", "done"):
            headers.append(rec)
        elif rec.get("summary"):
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
            cand = (thr, misses(thr, up), ">" if up else "<")
            if best is None or cand[1] < best[1]:
                best = cand
    return best


def collect(trials):
    """Per pin per cell: the numeric readings and the codes, kept apart.

    A code is not a small number and must never be averaged with one - that is
    the single mistake that would make this whole analysis quietly wrong, so
    the split happens once, here, and nothing downstream sees a mixed list.
    """
    numeric = collections.defaultdict(lambda: collections.defaultdict(list))
    codes = collections.defaultdict(lambda: collections.defaultdict(list))
    state = {}
    loaded = {}
    for rec in trials:
        pin = rec.get("gpio")
        if pin is None:
            continue
        state[pin] = rec.get("state", "?")
        loaded[pin] = bool(rec.get("loaded"))
        for cell, _ in CELLS:
            if cell not in rec:
                continue
            v = rec[cell]
            if not isinstance(v, int):
                continue
            if v < 0:
                codes[pin][cell].append(CODES.get(v, "code%d" % v))
            else:
                numeric[pin][cell].append(v)
    return numeric, codes, state, loaded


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


def bundle_pullups(pins, codes, state):
    """Pins an external pull-up holds against the internal pull-down.

    The cheapest win here and the one that needs no numbers at all: two
    such pins are the I2C signature, identified by their passives with no
    transaction attempted. The one board three sessions identified was
    identified by its GT911 (DETECTION-STRATEGY.md S5). Returns the sizes
    worth narrowing the corpus on."""
    found = []
    pulled_up = [p for p in pins
                 if "no_start" in codes[p].get("fall_pd_cyc", [])
                 or "no_cross" in codes[p].get("fall_float_us", [])]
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



def corpus_narrowing(sizes, corpus_path):
    """Does an observed bundle structure narrow the corpus, and by how much?

    The same discriminability question `probe/test/corpus_discriminability.py`
    answers for the binary inventory, asked of bundle CARDINALITY instead - so
    it is deliberately the same shape, reading the same file. Fold it into that
    script when the two land together rather than keeping two analyses.

    A figure of the form "bundle structure alone cuts 261 boards to N" is what
    decides whether any of this is worth building on.
    """
    try:
        import yaml
    except ImportError:
        print("\n== corpus narrowing ==\n   needs PyYAML (present on a tinylab)")
        return
    try:
        doc = yaml.safe_load(open(corpus_path))
    except (IOError, OSError):
        print("\n== corpus narrowing ==\n   %s not found" % corpus_path)
        return
    boards = doc.get("boards", [])
    print("\n== corpus narrowing, on bundle cardinality alone ==")
    print("   %d boards in %s" % (len(boards), corpus_path))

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
        print("   no bundle of 2 or more pins was observed, so this run offers")
        print("   nothing to narrow on. That is a result: if independent per-pin")
        print("   readings do not cluster, the pairwise sweep will not help.")
        print("   For reference, the corpus's own display-map sizes:")
        for n in sorted(hist):
            print("     %2d pins  %3d boards" % (n, hist[n]))
        return
    for n in sizes:
        # +-2 pins, because a real bundle loses a pin the grid could not
        # measure (a strap, a reserved pin) and gains one that shares a rail.
        survivors = [b for b in boards if abs(map_size(b) - n) <= 2]
        print("   a %d-pin bundle (+-2) leaves %d of %d boards  (%.0f%% cut)"
              % (n, len(survivors), len(boards),
                 100.0 * (1 - len(survivors) / float(len(boards)))))
        if len(survivors) <= 12:
            print("     %s" % sorted(b.get("id", "?") for b in survivors))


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
        if up and dn and min(up) > 0:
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


def report_unstable(trials):
    """Pins that would not settle - evidence in two opposite directions."""
    # Instability, which is evidence in two opposite directions at once.
    print("\n== pins that would not stabilise ==")
    print("   ambiguous on purpose: something DRIVING the pin (periodic, near")
    print("   full swing) is an active peripheral announcing itself; something")
    print("   driving NOTHING (irregular, small) is a high-Z node picking up")
    print("   EMI. The crossing timestamps are what tell them apart.")
    any_unstable = False
    for rec in sorted(trials, key=lambda r: (r.get("gpio", 0), r.get("trial", 0))):
        for side in ("rise", "fall"):
            if rec.get("%s_float_us" % side) != -4:
                continue
            any_unstable = True
            at = [t for t in rec.get("%s_at" % side, []) if t is not None and t >= 0]
            gaps = [at[i + 1] - at[i] for i in range(len(at) - 1)]
            shape = "regular (looks driven)" if len(gaps) >= 2 and max(gaps) <= 2 * max(1, min(gaps)) \
                else "clustered/irregular (looks like threshold bounce or pickup)"
            print("   gpio %-3d trial %d %s: %d edges at %s over %s us - %s"
                  % (rec["gpio"], rec.get("trial", -1), side, rec.get("%s_edges" % side, 0),
                     at, rec.get("%s_watch_us" % side, "?"), shape))
    if not any_unstable:
        print("   none")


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


def report_caveats():
    """What a reader must not take this output to have established."""
    print("\n== what this does not establish ==")
    print("   Nothing here has been seen on hardware by whoever wrote it. Every")
    print("   figure above is a restatement of one transcript; two boards are")
    print("   comparable only where the conditions line printed at the top")
    print("   matches, and panel supply state is NOT in it because the firmware")
    print("   cannot read it. Compare pins within a run, never across runs.")

def report(paths, corpus=None):
    if corpus is None:
        root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        corpus = os.path.join(root, "boards", "reference",
                              "esp32-display-pinmaps.yaml")
    trials, summaries, headers, skipped, lines = read_records(paths)
    print("== transcript ==")
    print("  decay lines            %d" % lines)
    print("  unparseable, skipped   %d" % skipped)
    print("  per-trial records      %d" % len(trials))
    print("  per-pin summaries      %d" % len(summaries))
    for h in headers:
        bits = []
        for k in ("chip", "rev", "cpu_mhz", "trials", "pull_cap_cyc",
                  "float_cap_us", "watch_us", "parked", "unparked",
                  "adc_pull_held", "pins", "unstable", "ms"):
            if k in h:
                bits.append("%s=%s" % (k, h[k]))
        if bits:
            print("  conditions             %s" % " ".join(bits))
    if not trials:
        print("\nNo per-trial decay records found. Nothing to compare.")
        print("Run `decay` on the board and capture the console output.")
        return 1

    numeric, codes, state, loaded = collect(trials)
    pins = sorted(state)
    pos_pins = [p for p in pins if loaded[p]]
    neg_pins = [p for p in pins if not loaded[p]]
    print("\n== the two classes, as the inventory called them ==")
    print("  loaded  %2d pins: %s" % (len(pos_pins), pos_pins))
    print("  free    %2d pins: %s" % (len(neg_pins), neg_pins))
    if not pos_pins or not neg_pins:
        print("\n  One class is empty, so nothing here can separate them. That is")
        print("  a fact about this board, not about the method.")

    report_spread(pins, numeric)
    report_separation(pins, numeric, codes, pos_pins, neg_pins, loaded)
    report_asymmetry(pins, numeric, state, loaded, pos_pins, neg_pins)
    sizes = bundles(pins, numeric, codes, state)
    corpus_narrowing(sizes, corpus)

    report_unstable(trials)
    report_adc(summaries)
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
SELFTEST.append(
    '{"t":"decay","phase":"done","pins":5,"unstable":1,"ms":2400}')


def selftest():
    import os
    import tempfile
    fd, path = tempfile.mkstemp(suffix=".jsonl")
    with os.fdopen(fd, "w") as fh:
        fh.write("\n".join(SELFTEST) + "\n")
    try:
        trials, summaries, headers, skipped, lines = read_records([path])
        assert skipped == 1, "the unparseable line must be counted, not guessed at"
        assert len(trials) == 9, len(trials)
        assert len(summaries) == 1, len(summaries)
        numeric, codes, state, loaded = collect(trials)
        # A code must never reach the numeric list - the one mistake that would
        # make every figure above quietly wrong.
        assert numeric[8] == {} or all(v >= 0 for vs in numeric[8].values() for v in vs)
        assert "unstable" in codes[8]["rise_float_us"]
        assert "no_cross" in codes[8]["fall_float_us"]
        # AUC arithmetic, including ties at half credit.
        assert auc([2, 3], [0, 1]) == 1.0
        assert auc([0, 1], [2, 3]) == 0.0
        assert auc([1, 1], [1, 1]) == 0.5
        assert auc([], [1]) is None
        thr, wrong, direction = best_threshold([10, 11], [1, 2])
        assert wrong == 0 and direction == ">", (thr, wrong, direction)
        # A column that genuinely does not separate must report that it does not.
        assert best_threshold([1, 3], [2, 4])[1] > 0
        rc = report([path])
        assert rc == 0
    finally:
        os.unlink(path)
    print("\nselftest: the arithmetic and the parser. Synthetic records, so this")
    print("is NOT evidence about any board - only that a real transcript would")
    print("be read correctly when one exists.")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("transcript", nargs="*", help="captured console output")
    ap.add_argument("--corpus", help="boards/reference/esp32-display-pinmaps.yaml")
    ap.add_argument("--selftest", action="store_true",
                    help="check the arithmetic against synthetic records")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if not args.transcript:
        ap.error("give a transcript, or --selftest")
    return report(args.transcript, args.corpus)


if __name__ == "__main__":
    sys.exit(main())
