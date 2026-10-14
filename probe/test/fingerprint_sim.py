#!/usr/bin/env python3
"""The board-fingerprint matcher measured on a simulated 100-board library and on the bench library (HW-35, MEA-1).

    PYTHONPATH=<PyYAML> python3 probe/test/fingerprint_sim.py <board-fingerprint package dir> [--seeds 5]

Runs the package's own Python matcher (python/board_fingerprint.py), not a model of it. The world is the one
reports/board-fingerprint (2026-10-08) simulated: corpus models (probe/test/corpus_discriminability.py) with
display-pin states drawn from the bench boards' mix, off-display loaded pins from their counts, a decay regime per
model, module variants per chip family, and rescan noise measured on the bench (0/304 pin flips, worst cross-build
5/91, mV sigma 9, decay class 1/30). Unit-to-unit variation has never been measured: it is the scenario knob.
The USB bridge and strap word per model are estimates (40% CH340, 20% CP210x, 10% FTDI, 30% native on chips that
have it; strap from four values). Every figure this prints is simulated unless it says bench.

The setup follows the stop rule: pins first; decay only when the result asks for it; I2C (answered on half the
runs) only when it asks again. A query counts as recognised when the decision is `match` on its wiring family.
"""
import argparse, collections, hashlib, importlib.util, json, math, os, random, statistics as st

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

GPIOS = {
    "ESP32-S3": list(range(0, 22)) + [38, 39, 40, 41, 42, 45, 46, 47, 48],
    "ESP32": [0, 2, 4, 5, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33, 34, 35, 36, 39],
    "ESP32-S2": list(range(0, 22)) + list(range(33, 43)) + [45, 46],
    "ESP32-C3": [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 18, 19],
    "ESP32-C6": list(range(0, 10)) + list(range(14, 24)),
    "ESP32-C5": list(range(0, 11)) + list(range(23, 29)),
    "ESP32-P4": list(range(0, 55)),
}
VARIANTS = {
    "ESP32-S3": [((16, 8, "oct"), 50), ((8, 8, "oct"), 12), ((4, 8, "oct"), 8), ((8, 2, "quad"), 12),
                 ((4, 2, "quad"), 8), ((16, 0, None), 5), ((8, 0, None), 5)],
    "ESP32": [((4, 0, None), 55), ((4, 4, "quad"), 15), ((16, 8, "quad"), 10), ((8, 0, None), 10), ((16, 0, None), 10)],
    "ESP32-S2": [((4, 2, "quad"), 60), ((4, 0, None), 40)],
    "ESP32-C3": [((4, 0, None), 80), ((2, 0, None), 20)],
    "ESP32-C6": [((4, 0, None), 60), ((8, 0, None), 40)],
    "ESP32-C5": [((8, 0, None), 60), ((16, 8, "quad"), 40)],
    "ESP32-P4": [((16, 32, "hex"), 70), ((32, 32, "hex"), 30)],
}
MFRS = ["c8", "68", "20", None, "ef", "9d"]
REVS = {"ESP32-S3": [(1, 15), (2, 85)], "ESP32": [(100, 15), (101, 40), (300, 35), (301, 10)], "ESP32-S2": [(0, 50), (100, 50)],
        "ESP32-C3": [(3, 30), (4, 70)], "ESP32-C6": [(0, 50), (1, 50)], "ESP32-C5": [(100, 100)], "ESP32-P4": [(100, 60), (103, 40)]}
NATIVE = {"ESP32-S3", "ESP32-S2", "ESP32-C3", "ESP32-C6", "ESP32-C5", "ESP32-P4"}
POPULAR = {
    "esp32_2432s028r": 12, "esp32_8048s043c": 6, "esp32_4827s043c": 5, "esp32_4848s040ciy1": 5,
    "esp32_3248s035c": 5, "esp32_2432s024c": 4, "lilygo_t_display_s3": 5, "ttgo_t_display": 4,
    "esp32_8048s070c": 3, "jc3248w535": 3, "esp32_2432s032c": 3, "m5stack_core2": 3, "esp32_s3_box_3": 3,
    "esp32_1732s019": 2, "waveshare_esp32_s3_touch_lcd_4_3": 3, "ttgo_t4_display": 2, "dlc35010r": 3,
    "lilygo_t_deck": 2, "esp32_8048s050c": 3, "jc4827w543c": 3,
}
STATES = ["F", "H", "L", "A", "X"]
NEIGHBOUR = {"F": ["A"], "A": ["X", "F"], "X": ["A"], "H": ["A"], "L": ["A"]}
SCENARIOS = {
    "optimistic (units identical)": dict(flip=3.0 / 213, mv_sigma=9, decay_flip=1 / 30, p_unit=0.0, p_unit_decay=0.0),
    "realistic (2% unit pins, 15% unit decay)": dict(flip=5.0 / 91, mv_sigma=9, decay_flip=1 / 30, p_unit=0.02, p_unit_decay=0.15),
    "pessimistic (5% unit pins, 40% unit decay)": dict(flip=5.0 / 91, mv_sigma=20, decay_flip=0.1, p_unit=0.05, p_unit_decay=0.4),
}


def wpick(rng, pairs):
    x = rng.random() * sum(w for _, w in pairs)
    for v, w in pairs:
        x -= w
        if x <= 0:
            return v
    return pairs[-1][0]


def h(*parts):
    return int(hashlib.sha256("|".join(map(str, parts)).encode()).hexdigest()[:12], 16)


def load_module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def bench_pins(library, bid):
    """GPIO -> measured class of a board's first inventory sample (U read as X)."""
    s = next(x for x in library["boards"][bid]["samples"] if "pins" in x["fp"] and "decay" not in x["fp"])
    pins = {int(e.split("=")[0]): e.split("=")[1][0] for e in s["fp"]["pins"].split()}
    return {g: ("X" if c == "U" else c) for g, c in pins.items() if c in "FHLAXU"}


class Calib:
    """The bench boards' display/off-display pin mix, read from the package's bench samples."""

    def __init__(self, cd, corpus, library):
        byid = {b["id"]: b for b in corpus}
        maps = {"corpus:esp32_4827s043c": cd.pinset(byid["esp32_4827s043c"]),
                "esp32-4848s040c": cd.pinset(byid["esp32_4848s040ciy1"]),
                "corpus:ttgo_t4_display": cd.pinset(byid["ttgo_t4_display"]),
                "nm-epd-420": frozenset({2, 1, 46, 4, 5, 6})}
        self.display_states, self.extra_states, self.extra_counts = [], [], []
        for bid, m in maps.items():
            pins = bench_pins(library, bid)
            self.display_states += [pins[g] for g in m if g in pins]
            extra = [c for g, c in pins.items() if g not in m and c != "F" and g != 0]
            self.extra_states += extra
            self.extra_counts.append(len(extra))


class Model:
    def __init__(self, cd, b, cal, fam, extras_key=None):
        rng = random.Random(h("model", fam))
        xrng = random.Random(h("extras", extras_key or fam))
        self.id, self.family = b["id"], fam
        chip = cd.mcu(b)
        self.chip = chip if chip in GPIOS else "ESP32-S3" if cd.bus(b) == "rgb" else "ESP32"
        disp = sorted(cd.pinset(b))
        self._pins(cal, rng, xrng, disp)
        self._decay(rng, xrng, disp)
        self._silicon(rng, cd.touchsig(b))

    def _silicon(self, rng, ts):
        if ts is None:
            ts = frozenset(rng.sample([0x38, 0x5D, 0x15, 0x51, 0x68, 0x34, 0x18, 0x20], rng.choice([0, 1, 1, 2])))
        self.i2c = sorted(f"{a:02x}" for a in ts)
        vs = VARIANTS[self.chip]
        main, alt = wpick(rng, vs), wpick(rng, vs)
        self.variants = [(main, 80), (alt, 20)] if alt != main else [(main, 100)]
        self.mfr = rng.choice(MFRS)
        bridges = [(0x1A86, 40), (0x10C4, 20), (0x0403, 10)] + ([(0x303A, 30)] if self.chip in NATIVE else [])
        self.vid = wpick(rng, bridges)
        self.strap = rng.choice([0x8, 0x18, 0xA, 0x1A])

    def _pins(self, cal, rng, xrng, disp):
        universe = GPIOS[self.chip]
        self.state = {g: "F" for g in universe}
        for g in disp:
            if g in self.state:
                self.state[g] = rng.choice(cal.display_states)
        pool = sorted(set(universe) - {0})
        k = min(len(pool), xrng.choice(cal.extra_counts) + xrng.randint(-2, 2))
        for g in xrng.sample(pool, min(len(pool), max(0, k))):
            if g not in disp:
                self.state[g] = xrng.choice(cal.extra_states)
        self.state[0] = "H" if xrng.random() < 0.7 else "F"
        self.mv = {g: (rng if g in disp else xrng).randint(300, 2900) for g, s in sorted(self.state.items()) if s in ("A", "X")}

    def _decay(self, rng, xrng, disp):
        regime = xrng.choice(["u", "m", "mixed"])
        self.decay = {}
        for g, s in sorted(self.state.items()):
            r = rng if g in disp else xrng
            if s in ("H", "L"):
                self.decay[g] = "hnn"
            elif s == "X":
                self.decay[g] = r.choice(["s", "h"]) + "nn"
            else:
                fall = {"u": "u", "m": r.choice(["m", "n"]), "mixed": r.choice(["u", "m", "n"])}[regime]
                pull = "s" if (s == "A" and r.random() < 0.3) else "b"
                self.decay[g] = pull + fall + ("u" if r.random() < 0.03 else "n")


class Unit:
    def __init__(self, m, rng, p_unit, p_unit_decay):
        self.m = m
        self.variant = wpick(rng, m.variants)
        self.mfr = m.mfr if rng.random() < 0.7 else rng.choice(MFRS)
        self.rev = wpick(rng, REVS[m.chip])
        self.state = dict(m.state)
        for g in list(self.state):
            if rng.random() < p_unit:
                self.state[g] = rng.choice(STATES) if self.state[g] == "F" else rng.choice(["F"] + STATES[1:])
        self.mv = {g: v + rng.gauss(0, 40) for g, v in m.mv.items()}
        self.decay = {g: (rng.choice("bsh") + rng.choice("umn") + rng.choice("umn")) if rng.random() < p_unit_decay else v
                      for g, v in m.decay.items()}


PULL_RAW = {"b": (4000, 4000), "s": (8000, 4000), "v": (20000, 4000), "h": (-2, -1)}
CROSS_RAW = {"u": 25, "m": 4084, "n": -1}


def raw_pins(rows):
    """`decay.pins` for classes the model drew: raw values that show them. Medians can move a class, so the string
    carries the classes the package derives from the raw values, which is what a probe would have written."""
    def entry(g, c):
        rpu, fpd = PULL_RAW[c[0]]
        if c[0] == "h":
            return f"{g}={c}1:-2,-1,-2,-1,0,0,-"
        return f"{g}={c}0:{rpu},{fpd},{CROSS_RAW[c[2]]},{CROSS_RAW[c[1]]},0,0,0"
    return " ".join(entry(g, c) for g, c in rows)


def derived_rows(bf, chip, rows):
    section = {"cap_us": 20000, "pins": raw_pins(rows)}
    classes = bf.decay_classes(section, chip)
    return [(g, classes.get(str(g), c)) for g, c in rows]


def scan(u, rng, sc, decay=False, i2c=False, bf=None):
    """One probe run of a unit as a record v2 (the sections asked for)."""
    m = u.m
    parts = []
    for g in sorted(u.state):
        s = u.state[g]
        if rng.random() < sc["flip"] * (3 if s == "X" else 1):
            s = rng.choice(NEIGHBOUR[s])
        e = f"{g}={s}--"
        if s in ("A", "X") and g in u.mv:
            e += f":{min(31, max(0, math.floor((u.mv[g] + rng.gauss(0, sc['mv_sigma'])) / 100 + 0.5)))},-"
        parts.append(e)
    flash, psram, mode = u.variant
    r = {"v": 2, "src": "probe", "fw": "sim", "chip": m.chip, "rev": u.rev, "cores": 2, "cpu_mhz": 160, "strap": m.strap,
         "flash": {"mb": flash, "mfr": u.mfr, "dev": None},
         "psram": {"mb": psram, "mode": mode or "none", "vid": None, "src": "efuse"},
         "usb": {"vid": m.vid, "pid": 1}, "pins": " ".join(parts)}
    if decay:
        rows = [(g, v[0] + (rng.choice("umn") if rng.random() < sc["decay_flip"] else v[1]) + v[2]) for g, v in sorted(u.decay.items())]
        rows = derived_rows(bf, m.chip, rows)
        r["temp_dc"] = 300
        r["decay"] = {"sweep": "full", "cap_us": 20000, "pull_cap_us": 1000, "watch_us": 3000, "trials": 3, "order": "up",
                      "pins": raw_pins(rows)}
    if i2c and rng.random() < 0.5:
        r["i2c"] = [{"sda": 1, "scl": 2, "a": m.i2c}]
    return r


def staged(bf, lib, unit, rng, sc):
    """Pins first; decay and I2C only when the result asks. -> (result, steps)."""
    r = scan(unit, rng, sc)
    res = bf.match(bf.parse_record(r)["record"], lib)
    steps = ["pins"]
    if res["next"] == "decay":
        r = scan(unit, rng, sc, decay=True, bf=bf)
        res = bf.match(bf.parse_record(r)["record"], lib)
        steps.append("decay")
        if res["next"] == "i2c":
            r = scan(unit, rng, sc, decay=True, i2c=True, bf=bf)
            res = bf.match(bf.parse_record(r)["record"], lib, can=[])
            steps.append("i2c")
    return res, steps


def build_world(cd, corpus, cal, shared=False):
    fam = {}
    for b in corpus:
        fam.setdefault((cd.mcu(b), cd.pinset(b), cd.touchsig(b)), []).append(b["id"])
    fid = {bid: "+".join(sorted(v)) for v in fam.values() for bid in v}
    vend = lambda b: ((b.get("vendor") or "?").split()[0].lower(), cd.mcu(b))
    return {b["id"]: Model(cd, b, cal, fid[b["id"]], vend(b) if shared else None) for b in corpus}, fid


def run(bf, models, fid, sc, seed, n_lib=100, n_new=300):
    rng = random.Random(seed)
    ids = sorted(models)
    lib_ids = [wpick(rng, [(i, POPULAR.get(i, 1)) for i in ids]) for _ in range(n_lib)]
    boards, units = {}, []
    for n, i in enumerate(lib_ids):
        u = Unit(models[i], rng, sc["p_unit"], sc["p_unit_decay"])
        r = scan(u, rng, sc, decay=True, i2c=True, bf=bf)
        boards.setdefault(fid[i], {"samples": []})["samples"].append({"sample": f"s{n}", "unit": "u1", "prov": {}, "fp": r})
        units.append((i, u))
    lib = bf.load_library({"format": "board-fingerprint-library", "v": 1, "version": "sim", "boards": boards})["library"]
    fams = set(boards)
    out = {"new_unit": [], "rescan": [], "unseen": []}
    for i, u in units:
        out["new_unit"].append((fid[i], *staged(bf, lib, Unit(models[i], rng, sc["p_unit"], sc["p_unit_decay"]), rng, sc)))
        out["rescan"].append((fid[i], *staged(bf, lib, u, rng, sc)))
    pool = [i for i in ids if fid[i] not in fams]
    for _ in range(n_new):
        i = rng.choice(pool)
        out["unseen"].append((fid[i], *staged(bf, lib, Unit(models[i], rng, sc["p_unit"], sc["p_unit_decay"]), rng, sc)))
    return out


def rates(runs):
    def share(xs, f):
        return sum(1 for x in xs if f(x)) / len(xs)
    agg = collections.defaultdict(list)
    for o in runs:
        nu, rs, un = o["new_unit"], o["rescan"], o["unseen"]
        ok = lambda x: x[1]["decision"] == "match" and x[1]["best"] == x[0]
        wrong = lambda x: x[1]["decision"] == "match" and x[1]["best"] != x[0]
        grp = lambda x: x[1]["decision"] == "ambiguous" and x[0] in x[1]["group"]
        agg["recall, new unit"].append(share(nu, ok))
        agg["recall, rescan"].append(share(rs, ok))
        agg["right board in the ambiguous group, new unit"].append(share(nu, grp))
        agg["false match, known model"].append(share(nu + rs, wrong))
        agg["unseen called new"].append(share(un, lambda x: x[1]["decision"] == "new"))
        agg["unseen ambiguous/insufficient"].append(share(un, lambda x: x[1]["decision"] in ("ambiguous", "insufficient")))
        agg["false match, unseen model"].append(share(un, lambda x: x[1]["decision"] == "match"))
        agg["decay collected"].append(share(nu + rs + un, lambda x: "decay" in x[2]))
        agg["I2C collected"].append(share(nu + rs + un, lambda x: "i2c" in x[2]))
    return {k: st.mean(v) for k, v in agg.items()}


def bench(bf, library):
    """Leave one sample out, then leave one board out, on the bench library."""
    rows = []
    for bid, b in library["boards"].items():
        for s in b["samples"]:
            if "pins" not in s["fp"]:
                continue
            l1 = json.loads(json.dumps(library))
            l1["boards"][bid]["samples"] = [x for x in l1["boards"][bid]["samples"] if x["sample"] != s["sample"]]
            l2 = json.loads(json.dumps(library))
            del l2["boards"][bid]
            rec = bf.parse_record(s["fp"])["record"]
            a = bf.match(rec, bf.load_library(l1)["library"], can=[])
            c = bf.match(rec, bf.load_library(l2)["library"], can=[])
            rows.append((bid, s["sample"], a["decision"], a["best"], a["candidates"][0]["d"] if a["candidates"] else None,
                         c["decision"], c["candidates"][0]["d"] if c["candidates"] else None))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("package")
    ap.add_argument("--seeds", type=int, default=5)
    a = ap.parse_args()
    bf = load_module(os.path.join(a.package, "python", "board_fingerprint.py"), "board_fingerprint")
    library = json.load(open(os.path.join(a.package, "library.json")))
    cd = load_module(os.path.join(ROOT, "probe", "test", "corpus_discriminability.py"), "cd")
    corpus = cd.load(os.path.join(ROOT, "boards", "reference", "esp32-display-pinmaps.yaml"))
    print(f"matcher {bf.VERSION}, constants {json.dumps({k: bf.K[k] for k in ('T_PINS', 'T_DECAY', 'T_UNIT', 'MARGIN_X', 'MARGIN_ADD', 'MIN_LOADED')})}")
    print(f"\n## Bench library {library['version']} (measured scans)\n")
    print("| board | sample | its own board left in: decision, best, d | its board left out: decision, nearest d |")
    print("|---|---|---|---|")
    for bid, s, d1, b1, x1, d2, x2 in bench(bf, library):
        print(f"| {bid} | {s} | {d1}, {b1}, {x1} | {d2}, {x2} |")
    cal = Calib(cd, corpus, library)
    for shared in (False, True):
        models, fid = build_world(cd, corpus, cal, shared)
        scs = SCENARIOS if not shared else {"stress: one off-display layout per vendor, realistic": SCENARIOS["realistic (2% unit pins, 15% unit decay)"]}
        for name, sc in scs.items():
            r = rates([run(bf, models, fid, sc, seed) for seed in range(1, 1 + a.seeds)])
            print(f"\n## Simulated: {name} ({a.seeds} libraries of 100 boards; 100 new units, 100 rescans, 300 unseen each)\n")
            for k, v in r.items():
                print(f"- {k}: {v:.1%}")


if __name__ == "__main__":
    main()
