#!/usr/bin/env python3
"""Every number in probe/DETECTION-STRATEGY.md, recomputed from the corpus.

Reads boards/reference/esp32-display-pinmaps.yaml only. No hardware, no build,
no network - runs on a tinylab's python3 in under a second. MEA-1: the strategy
document quotes this script's output, so the output is the premise.

  python3 probe/test/corpus_discriminability.py            # every table
  python3 probe/test/corpus_discriminability.py --replay L  # rank a board log

Three scoring models are compared, because PROBING.md S11 records two of them
as measured failures and the third is what this script exists to test:

  additive   +2 per matched signal pin, +1 per matched data pin (score_impl)
  precision  fraction of the candidate's own pins that measured loaded
  jaccard    |map & loaded| / |map | loaded| - penalises both directions
"""
import argparse, collections, json, os, random, statistics, sys

try:
    import yaml
except ImportError:
    sys.exit("needs PyYAML (present on a tinylab; see k8s/esp32-lab/tiny-template.yml)")

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CORPUS = os.path.join(ROOT, "boards", "reference", "esp32-display-pinmaps.yaml")

# The probe's own I2C table, components/board_io/board_io_select.c BOARD_IO_KNOWN_I2C.
PROBE_I2C_ADDRS = {0x38, 0x5D, 0x14, 0x15, 0x1A, 0x3B, 0x2E, 0x5A, 0x40, 0x48, 0x51, 0x68}

# 7-bit addresses for the touch parts the corpus names. Datasheet values; a
# part with two addresses (GT911 selects on INT at reset) carries both.
TOUCH_ADDR = {
    "GT911": (0x5D, 0x14), "GT9271": (0x5D, 0x14), "GT5688": (0x5D, 0x14),
    "GT1151": (0x14, 0x5D),
    "FT6236": (0x38,), "FT6336": (0x38,), "FT6336U": (0x38,), "FT5X06": (0x38,),
    "FT5206": (0x38,), "FT5316": (0x38,), "FT3267": (0x38,), "FT6206": (0x38,),
    "FT6X36": (0x38,), "FT3168": (0x38,),
    "CST816": (0x15,), "CST816S": (0x15,), "CST816D": (0x15,), "CST820": (0x15,),
    "CST226": (0x5A,), "CST226SE": (0x5A,), "CST328": (0x1A,),
    "TT21100": (0x24,), "CHSC6X": (0x2E,), "AXS15231B": (0x3B,),
    "SPD2010": (0x53,), "NS2009": (0x40,), "TSC2007": (0x48,),
    "GSL1680": (0x40,), "ILI2118A": (0x41,), "ST7123": (0x55,),
}
SPI_TOUCH = {"XPT2046", "STMPE610", "ADS7846", "TSC2046"}

SEED = 7  # every sampled table reseeds from this, so the output is reproducible


def observe(truth, drop, spurious):
    """What the inventory would report for this board: each wired pin has a
    `drop` chance of reading free (panel inputs are high-impedance), plus
    `spurious` pins loaded by circuitry that is not the display. Every sampled
    table here draws its observation from this one model."""
    loaded = {p for p in pinset(truth) if random.random() >= drop}
    for _ in range(spurious):
        loaded.add(random.choice(range(49)))
    return frozenset(loaded)


def top1(pool, loaded, scorer=None):
    """The single best candidate under a scoring model."""
    fn = scorer or jaccard
    return max(pool, key=lambda c: fn(c, loaded))


def observations(B, drop, spurious):
    """Each board in turn as the unknown, paired with what the inventory would
    report for it. Reseeds first, so every sampled table is reproducible."""
    random.seed(SEED)
    for truth in B:
        yield truth, observe(truth, drop, spurious)


def accuracy_by(B, classify, drop, spurious):
    """Top-1 accuracy over one observation per board, bucketed by classify().
    Returns (hits, totals) as Counters. Both sampled accuracy tables use it."""
    hits, tot = collections.Counter(), collections.Counter()
    extra = collections.defaultdict(list)
    for t, loaded in observations(B, drop, spurious):
        k = classify(t)
        tot[k] += 1
        hits[k] += top1(B, loaded)["id"] == t["id"]
        extra[k].append(len(pinset(t)))
    return hits, tot, extra


def signature(b, driven):
    """What the probe can know about a board. `driven` adds the two facts that
    cost a trial: the controller's identity and the panel's resolution."""
    base = (mcu(b), bus(b), pinset(b), touchsig(b))
    return base + (ctrl(b), res(b)) if driven else base


def load(path=None):
    with open(path or CORPUS) as fh:
        return yaml.safe_load(fh)["boards"]


def mcu(b):
    m = (b.get("mcu") or "?").strip()
    return {"ESP32-S31": "ESP32-S3"}.get(m, m or "?")


def bus(b):
    return (b.get("panel") or {}).get("bus", "?")


def ctrl(b):
    c = (b.get("panel") or {}).get("controller")
    return "/".join(sorted(c)) if isinstance(c, list) else (c or "?")


def res(b):
    p = b.get("panel") or {}
    if p.get("width") and p.get("height"):
        return tuple(sorted((int(p["width"]), int(p["height"]))))
    return None


def gpios(val):
    """The GPIO numbers in a board-file value, whatever shape it has: a bare
    pin, a data list, or a nested map. Anything else contributes none."""
    if isinstance(val, int):
        return {val} if 0 <= val <= 48 else set()
    if isinstance(val, (list, tuple)):
        vals = val
    elif isinstance(val, dict):
        vals = val.values()
    else:
        return set()
    return {p for p in vals if isinstance(p, int) and 0 <= p <= 48}


def pinset(b):
    """Every GPIO the entry says is wired to the display or touch subsystem."""
    s = set()
    for val in list((b.get("pins") or {}).values()) + list((b.get("touch") or {}).values()):
        s |= gpios(val)
    return frozenset(s)


def touchsig(b):
    """None = the corpus is silent (no claim either way). frozenset() = nothing
    on I2C. Otherwise the addresses an I2C scan would see."""
    t = b.get("touch") or {}
    name = (t.get("controller") or "").upper().replace(" ", "").split("(")[0].split("/")[0]
    if not name:
        return None
    if (t.get("bus") or "").lower() == "spi" or name in SPI_TOUCH:
        return frozenset()
    addrs = TOUCH_ADDR.get(name)
    return frozenset(addrs) if addrs else None


# ---------------------------------------------------------------- scoring
def additive(cand, loaded):
    score = 0
    for key, val in (cand.get("pins") or {}).items():
        if key == "data":
            score += sum(1 for p in (val or [])
                         if isinstance(p, int) and 0 <= p <= 48 and p in loaded)
        elif isinstance(val, int) and 0 <= val <= 48 and val in loaded:
            score += 2
    return score


def _agreement(cand, loaded, two_sided):
    """Matched pins over the candidate's own pins (one-sided - PROBING.md S11's
    second model) or over the union (two-sided). The models differ only in that
    denominator, so they share a body."""
    ps = pinset(cand)
    den = (ps | loaded) if two_sided else ps
    return len(ps & loaded) / len(den) if den else 0.0


def precision(cand, loaded):
    return _agreement(cand, loaded, two_sided=False)


def jaccard(cand, loaded):
    return _agreement(cand, loaded, two_sided=True)


MODELS = (("additive", additive), ("precision", precision), ("jaccard", jaccard))


def partition(boards, keyfn):
    g = collections.defaultdict(list)
    for b in boards:
        g[keyfn(b)].append(b["id"])
    return g


def report_partition(name, boards, keyfn):
    g = partition(boards, keyfn)
    n = len(boards)
    singles = sum(1 for v in g.values() if len(v) == 1)
    sizes = [len(v) for v in g.values()]
    expected = sum(s * s for s in sizes) / n
    print(f"| {name} | {len(g)} | {singles} ({100*singles/n:.0f}%) | "
          f"{max(sizes)} | {expected:.1f} |")



def _stage_silicon(B, truth):
    """7.1: chip family, and a bus this chip can drive."""
    cur = [c for c in B
           if mcu(c) in ("?", mcu(truth)) or mcu(truth) == "?"]
    return [c for c in cur
            if not (bus(c) == "rgb" and mcu(truth) not in ("ESP32-S3", "?"))]


def _filter_unless(cur, skip, predicate):
    """Every stage past 7.1 only narrows when its own evidence applies;
    otherwise every candidate survives unfiltered."""
    return cur if skip else [c for c in cur if predicate(c)]


def _stage_i2c(cur, truth):
    """7.2: exclude only where both sides make a claim and they differ."""
    ts = touchsig(truth)
    return _filter_unless(cur, ts is None, lambda c: touchsig(c) is None
                           or bool(touchsig(c) & ts) or (not touchsig(c) and not ts))


def _stage_pin_agreement(cur, loaded, band):
    """7.3: two-sided pin agreement, keeping everything inside a band."""
    best = max((jaccard(c, loaded) for c in cur), default=0)
    return [c for c in cur if jaccard(c, loaded) >= best - band]


def _stage_detect(cur, truth, byid):
    """7.4: detect: rules the firmware could evaluate without an operator."""
    return _filter_unless(cur, not byid[truth["id"]].get("detect"),
                           lambda c: not c.get("detect") or ctrl(c) == ctrl(truth))


def _stage_driven(cur, truth):
    """7.5: a driven trial names the controller and the resolution."""
    return [c for c in cur if ctrl(c) in ("?", ctrl(truth))
            and (res(c) is None or res(truth) is None or res(c) == res(truth))]


def _print_funnel_table(N, drop, spurious, band, stages, counts, unique):
    print(f"Observation model: {int(drop*100)}% of wired pins read free, "
          f"{spurious} unrelated pins loaded, shortlist band {band}.\n")
    print("| stage | cost | mean survivors | median | resolved to one |")
    print("|---|---|---|---|---|")
    cost = ["free, silent", "cheap, safe", "free, silent",
            "free, silent", "risk + 1 question"]
    for s, c in zip(stages, cost):
        v = counts[s]
        print(f"| {s} | {c} | {statistics.mean(v):.1f} | "
              f"{statistics.median(v):.0f} | {unique[s]}/{N} "
              f"({100*unique[s]/N:.0f}%) |")
    print()


def staged_funnel(B, drop=0.20, spurious=2, band=0.10):
    """Survivors after each stage of the proposed sequence (DETECTION-STRATEGY
    section 7). Each board in turn is the unknown; a stage may only EXCLUDE, so
    the counts are monotone and the truth is never dropped by construction
    unless the stage's evidence genuinely contradicts it."""
    N = len(B)
    byid = {b["id"]: b for b in B}
    stages = ["7.1 silicon", "7.2 +I2C scan", "7.3 +pin inventory",
              "7.4 +detect rules", "7.5 +driven trial"]
    counts = {s: [] for s in stages}
    unique = {s: 0 for s in stages}

    def record(i, survivors):
        counts[stages[i]].append(len(survivors))
        unique[stages[i]] += len(survivors) == 1

    for truth, loaded in observations(B, drop, spurious):
        cur = _stage_silicon(B, truth); record(0, cur)
        cur = _stage_i2c(cur, truth); record(1, cur)
        cur = _stage_pin_agreement(cur, loaded, band); record(2, cur)
        cur = _stage_detect(cur, truth, byid); record(3, cur)
        cur = _stage_driven(cur, truth); record(4, cur)

    _print_funnel_table(N, drop, spurious, band, stages, counts, unique)


def ceiling_set(B):
    """Boards no obtainable signal separates. This bounds the detection rate."""
    N = len(B)
    full = partition(B, lambda b: signature(b, driven=True))
    tied = sorted((v for v in full.values() if len(v) > 1), key=len, reverse=True)
    sing = N - sum(len(v) for v in tied)
    print(f"uniquely identifiable in principle: {sing}/{N} ({100*sing/N:.0f}%)")
    print(f"indistinguishable: {sum(len(v) for v in tied)} boards in "
          f"{len(tied)} groups\n")
    print("| n | boards |")
    print("|---|---|")
    for v in tied:
        print(f"| {len(v)} | {' '.join('`%s`' % i for i in sorted(v))} |")
    print()
    return tied



def by_bus(B, drop=0.20, spurious=4):
    """The pin inventory is not equally informative for every bus. A 16-pin RGB
    map is distinctive; a 4-pin SPI map inside the same loaded set is not, and
    most of its pins are panel inputs that read free anyway."""
    hits, tot, sizes = accuracy_by(B, bus, drop, spurious)
    uniq = collections.Counter(); seen = collections.Counter()
    exact = partition(B, pinset)
    for b in B:
        seen[bus(b)] += 1
        uniq[bus(b)] += len(exact[pinset(b)]) == 1
    print(f"Observation: {int(drop*100)}% of wired pins read free, "
          f"{spurious} unrelated pins loaded.\n")
    print("| bus | boards | median map pins | unique on pin set alone | "
          "top-1 board, degraded |")
    print("|---|---|---|---|---|")
    for k in sorted(tot, key=lambda k: -tot[k]):
        print(f"| {k} | {tot[k]} | {statistics.median(sizes[k]):.0f} | "
              f"{100*uniq[k]/seen[k]:.0f}% | {100*hits[k]/tot[k]:.0f}% |")
    print()


def spurious_sensitivity(B):
    """How fast the match degrades as loaded pins that are not the display
    accumulate, split by how many pins the true map has."""
    def cls(b):
        n = len(pinset(b))
        return "<=8" if n <= 8 else ("9-15" if n <= 15 else ">=16")
    print("| unrelated loaded pins | map <=8 pins | 9-15 | >=16 | all |")
    print("|---|---|---|---|---|")
    for sp in (0, 2, 4, 8, 14):
        hits, tot, _ = accuracy_by(B, cls, 0.20, sp)
        row = " | ".join(f"{100*hits[k]/tot[k]:.0f}%" for k in ("<=8", "9-15", ">=16"))
        print(f"| {sp} | {row} | {100*sum(hits.values())/len(B):.0f}% |")
    print()


def _res_or_unstated(b):
    return res(b) or "unstated"


def report_signals(B):
    print("## 1. One signal at a time\n")
    print("| signal | classes | boards it resolves alone | largest class | "
          "expected survivors |")
    print("|---|---|---|---|---|")
    report_partition("chip family (efuse)", B, mcu)
    report_partition("bus class", B, bus)
    report_partition("panel controller", B, ctrl)
    report_partition("I2C touch address", B, touchsig)
    report_partition("resolution", B, _res_or_unstated)
    report_partition("pin set (exact)", B, pinset)
    print()


def report_drivability(B, N):
    print("## 2. Drivability\n")
    g = collections.Counter(bus(b) for b in B)
    drivable = sum(v for k, v in g.items() if k in ("spi", "i80", "rgb"))
    print("| bus | boards | driver in this image |")
    print("|---|---|---|")
    for k, v in g.most_common():
        print(f"| {k} | {v} | {'yes' if k in ('spi','i80','rgb') else 'no'} |")
    print(f"\ndrivable: {drivable}/{N} ({100*drivable/N:.0f}%); "
          f"rgb ({g['rgb']}) additionally needs an S3.\n")


def report_ceiling(B, N):
    print("## 3. The ceiling - what nothing the probe can obtain separates\n")
    ceiling_set(B)
    pre = partition(B, lambda b: signature(b, driven=False))
    psing = sum(1 for v in pre.values() if len(v) == 1)
    print(f"before anything is driven: {psing}/{N} ({100*psing/N:.0f}%) unique\n")


def report_sequence(B):
    print("## 4. The proposed sequence, stage by stage\n")
    print("### 4a. Perfect inventory (the ceiling this sequence can reach)\n")
    staged_funnel(B, drop=0.0, spurious=0)
    print("### 4b. Degraded inventory (what to actually expect)\n")
    staged_funnel(B, drop=0.20, spurious=2)


def _score_models(B, drop, spurious):
    stats = {n: [0, 0, 0] for n, _ in MODELS}
    for truth, loaded in observations(B, drop, spurious):
        for name, fn in MODELS:
            ranked = sorted(B, key=lambda c: -fn(c, loaded))
            stats[name][0] += ranked[0]["id"] == truth["id"]
            stats[name][1] += truth["id"] in [c["id"] for c in ranked[:3]]
            stats[name][2] += bus(ranked[0]) == bus(truth)
    return stats


def report_scoring(B, N):
    print("## 5. Scoring model, against the corpus\n")
    print("Each board in turn is the unknown; its pin set is the observation, "
          "degraded as stated.\n")
    print("| observation | model | top-1 board | top-3 board | top-1 bus |")
    print("|---|---|---|---|---|")
    for label, drop, spurious in (("perfect", 0.0, 0), ("20% of wired pins read free", 0.20, 0),
                                  ("20% free + 2 unrelated loaded", 0.20, 2),
                                  ("20% free + 4 unrelated loaded", 0.20, 4)):
        stats = _score_models(B, drop, spurious)
        for name, _ in MODELS:
            t1, t3, bs = stats[name]
            print(f"| {label} | {name} | {100*t1/N:.0f}% | {100*t3/N:.0f}% | "
                  f"{100*bs/N:.0f}% |")
    print()


def report_pin_inventory(B):
    print("## 6. Where the pin inventory works, and where it does not\n")
    by_bus(B)
    print("Degradation as non-display circuitry loads more pins:\n")
    spurious_sensitivity(B)


def report_unknowns(B, N):
    print("## 7. What the corpus cannot tell the probe\n")
    for field, get in (("flash size", lambda b: b.get("flash_mb")),
                       ("flash vendor", lambda b: b.get("flash_vendor")),
                       ("PSRAM size/mode", lambda b: b.get("psram_kb")),
                       ("chip revision", lambda b: b.get("rev")),
                       ("strap-pin levels", lambda b: b.get("straps"))):
        print(f"  {field:18s} stated for {sum(1 for b in B if get(b) is not None)}/{N}")
    silent = sum(1 for b in B if touchsig(b) is None)
    print(f"  {'touch controller':18s} silent for {silent}/{N}")
    print()


def _detect_rule_counts(have):
    kinds = collections.Counter()
    addrs = collections.Counter()
    for b in have:
        d = b["detect"]
        for r in (d.get("rules") or []) + (d.get("before") or []):
            kinds[r.get("check", "?")] += 1
            if "addr" in r:
                addrs[r["addr"]] += 1
    return kinds, addrs


def _tied_with_detect(B):
    tied_ids = [i for v in partition(B, lambda b: (mcu(b), pinset(b))).values()
                if len(v) > 1 for i in v]
    byid = {b["id"]: b for b in B}
    withdet = sum(1 for i in tied_ids if byid[i].get("detect"))
    return tied_ids, withdet


def report_detect_rules(B, N):
    print("## 8. detect: rules the firmware never runs\n")
    have = [b for b in B if b.get("detect")]
    kinds, addrs = _detect_rule_counts(have)
    print(f"{len(have)}/{N} boards carry a detect: block.")
    print("| check | rules |")
    print("|---|---|")
    for k, v in kinds.most_common():
        print(f"| {k} | {v} |")
    print("\nI2C addresses those rules name:")
    for a, v in addrs.most_common():
        known = int(a, 16) in PROBE_I2C_ADDRS
        print(f"  {a} x{v}  {'in KNOWN_I2C' if known else 'MISSING from KNOWN_I2C'}")
    tied_ids, withdet = _tied_with_detect(B)
    print(f"\nof the {len(tied_ids)} boards still tied on chip+pin set, "
          f"{withdet} carry a detect rule")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--replay", metavar="LOG",
                    help="rank a captured board log's measured pins")
    ap.add_argument("--corpus", default=CORPUS,
                    help="path to esp32-display-pinmaps.yaml")
    ap.add_argument("--seed", type=int, default=7)
    args = ap.parse_args()
    global SEED
    SEED = args.seed
    random.seed(SEED)
    B = load(args.corpus)
    N = len(B)

    if args.replay:
        return replay(B, args.replay)

    print(f"corpus: {N} boards, {args.corpus}\n")
    report_signals(B)
    report_drivability(B, N)
    report_ceiling(B, N)
    report_sequence(B)
    report_scoring(B, N)
    report_pin_inventory(B)
    report_unknowns(B, N)
    report_detect_rules(B, N)
    return 0


def replay(B, path):
    """Rank a captured probe transcript's measured pin states."""
    states = {}
    chip = "?"
    with open(path) as fh:
        for line in fh:
            i = line.find("{")
            if i < 0:
                continue
            try:
                o = json.loads(line[i:].strip())
            except ValueError:
                continue
            if o.get("t") == "pin":
                states[o["gpio"]] = o["state"]
            elif o.get("t") == "board" and o.get("chip"):
                chip = o["chip"]
    if not states:
        sys.exit(f"{path}: no pin measurements in this log")
    loaded = frozenset(g for g, s in states.items() if s not in ("free", "reserved"))
    print(f"{os.path.basename(path)}: chip {chip}, {len(states)} pins measured, "
          f"loaded={sorted(loaded)}\n")
    pool = [c for c in B if mcu(c) in (chip, "?")]
    print(f"candidates on this chip: {len(pool)}\n")
    for name, fn in MODELS:
        print(f"{name}:")
        for c in sorted(pool, key=lambda c: -fn(c, loaded))[:6]:
            p = c.get("panel") or {}
            print(f"  {fn(c, loaded):7.3f}  {c['id']:32s} {bus(c):5s} "
                  f"{ctrl(c)[:12]:12s} {p.get('width')}x{p.get('height')}")
        print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
