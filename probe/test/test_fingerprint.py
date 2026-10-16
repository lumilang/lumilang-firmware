#!/usr/bin/env python3
"""The fingerprint record v3 and the screen proof, on the host (HW-12, HW-34, HW-39).

    python3 probe/test/test_fingerprint.py

1. test_fp.c: board_fp's class table, R/O/B gating, decay raw values and classes, I2C entry and the
   record budget, for esp32, esp32s3, esp32c3 and esp32p4; every record it prints is validated here, and the
   external-pull formula against probe/test/vectors/external_pull.json (the package's twins hold the same file).
2. test_fp_qr.c: the proof drawn per display class and decoded back with quirc.
3. probe/test/fp_runs/*.log: fp lines captured from booted images (QEMU), each validated, none
   carrying the board's MAC, and the rescans of one boot within distance 0.15 of each other
   (the package's §2.1 distance; without the package, identical pins).
4. No pad hold anywhere the probe compiles: a held pull is the one way one could reach a strap latch (HW-12).

Records are validated against probe/FINGERPRINT.md §1 by `validate()` below and, with
$BOARD_FINGERPRINT_PY set to the package's python/ directory, by its own parse_record.

@req HW-12 @req HW-34 @req HW-39
"""
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import fetchdep  # noqa: E402

FP = ROOT / "probe" / "components" / "board_fp"
RUNS = Path(__file__).resolve().parent / "fp_runs"
# The package's Python twin (packages/board-fingerprint/python in the lumilang tools), where a lab has it.
PACKAGE = Path(os.environ.get("BOARD_FINGERPRINT_PY", "/nonexistent"))
BUDGET = 3584

CHIPS = {"ESP32", "ESP32-S2", "ESP32-S3", "ESP32-C3", "ESP32-C5", "ESP32-C6", "ESP32-H2", "ESP32-P4"}
TOP = {"t", "v", "src", "fw", "chip", "rev", "cores", "cpu_mhz", "pkg", "blk", "strap", "rst", "flash", "psram",
       "con", "usb", "pins", "adc", "temp_dc", "decay", "race", "i2c"}
DECAY_KEYS = {"sweep", "cap_us", "pull_cap_us", "watch_us", "trials", "order", "scan", "method", "input", "polls",
              "poll_cyc", "floor_cyc", "pins"}
ADC_KEYS = {"path", "scheme", "atten", "settle_us", "n", "pull_held", "ref"}
PIN = re.compile(r"(\d+)=([FHLAXUORBN])([01-])([01-])(?::(\d+|-),(\d+|-),(\d+|-)(?:~(\d+))?)?$")
DECLINED = re.compile(r"(\d+)=dnn$")
# v4: each field after its letter, in this order, only when measured; nothing negative (FINGERPRINT.md §1.3).
DECAY_LETTERED = re.compile(r"(\d+)=((?:u\d+)?(?:d\d+)?(?:r\d+)?(?:f\d+)?(?:a\d+)?(?:b\d+)?(?:s\d+)?(?:i[01])?)!?$")
DECAY = re.compile(r"(\d+)=([bsvh-])([umn])([umn])([01-]):(-?\d+|-),(-?\d+|-),(-?\d+),(-?\d+),(\d+|-),(\d+|-),(\d+|-)!?$")
HEX2 = re.compile(r"[0-9a-f]{2}$")


class Bad(Exception):
    pass


def need(ok, why):
    if not ok:
        raise Bad(why)


def is_int(v, nullable=False):
    return (v is None and nullable) or (isinstance(v, int) and not isinstance(v, bool))


def keys(obj, allowed, required, where):
    need(isinstance(obj, dict), f"{where} is not an object")
    need(not set(obj) - allowed, f"{where}: unknown keys {sorted(set(obj) - allowed)}")
    need(not required - set(obj), f"{where}: missing {sorted(required - set(obj))}")


def validate_silicon(rec):
    keys(rec, TOP, {"v", "src", "chip", "rev", "cores", "pkg", "blk", "strap", "rst", "flash",
                    "psram", "con"}, "record")
    need(rec.get("t", "fp") == "fp" and rec["v"] in (3, 4), "t/v")
    need(rec["src"] in ("probe", "panel"), "src")
    need(isinstance(rec.get("fw", ""), str) and len(rec.get("fw", "")) <= 40, "fw")
    need(rec["chip"] in CHIPS, "chip")
    need(all(is_int(rec[k]) for k in ("rev", "cores", "pkg")), "rev/cores/pkg")
    need(all(is_int(rec[k], True) for k in ("blk", "strap", "rst")), "blk/strap/rst")
    need("usb" not in rec, "firmware never writes usb")


def validate_memory(rec):
    f = rec["flash"]
    keys(f, {"mb", "mfr", "dev"}, {"mb"}, "flash")
    need(isinstance(f["mb"], (int, float)) and not isinstance(f["mb"], bool), "flash.mb")
    need(f.get("mfr") is None or HEX2.match(f["mfr"]), "flash.mfr")
    need(f.get("dev") is None or re.fullmatch(r"[0-9a-f]{4}", f["dev"]), "flash.dev")
    p = rec["psram"]
    keys(p, {"mb", "mode", "vid", "src"}, {"src"}, "psram")
    need(p.get("mb") is None or isinstance(p["mb"], (int, float)), "psram.mb")
    need(p.get("mode") in (None, "oct", "quad", "hex", "none"), "psram.mode")
    need(p.get("vid") is None or HEX2.match(p["vid"]), "psram.vid")
    need(p["src"] in ("efuse", "mr", "none"), "psram.src")
    keys(rec["con"], {"u0", "usj"}, {"u0", "usj"}, "con")
    need(all(isinstance(v, bool) for v in rec["con"].values()), "con")


def validate_pins(text):
    """§1.2's string, ascending, millivolts in full; returns {gpio: class}."""
    pins, last = {}, -1
    for e in text.split(" "):
        m = PIN.match(e)
        need(m, f"pins entry {e!r}")
        gpio, cls, up, dn, millivolts_up, millivolts_down, millivolts_both, spread = m.groups()
        need(int(gpio) > last, f"pins not ascending at {e}")
        need(cls not in "ORB" or (up == dn == "-" and millivolts_up is None), f"{e}: an unmeasured pin carries no reading")
        need(all(millivolts in (None, "-") or 0 <= int(millivolts) <= 3600 for millivolts in (millivolts_up, millivolts_down, millivolts_both)), f"{e}: millivolts out of 0..3600")
        need(millivolts_up is None or millivolts_up != "-" or millivolts_down != "-", f"{e}: millivolts written with no reading")
        last = int(gpio)
        pins[last] = cls
    return pins


def validate_adc(record):
    """§1.2's adc block, beside pins and only there."""
    need(("adc" in record) == ("pins" in record), "adc goes with pins")
    if "adc" not in record:
        return
    adc = record["adc"]
    keys(adc, ADC_KEYS, ADC_KEYS, "adc")
    need(adc["path"] in (0, 1) and adc["atten"] == 12 and is_int(adc["settle_us"]) and is_int(adc["n"]), "adc path/atten/settle/n")
    need(isinstance(adc["scheme"], list) and len(adc["scheme"]) == 2 and all(scheme is None or isinstance(scheme, str) for scheme in adc["scheme"]),
         "adc scheme per unit")
    need(adc["pull_held"] in (True, False, None) and (adc["ref"] is None) == (adc["pull_held"] is None), "adc pull_held and ref")
    if adc["ref"] is not None:
        keys(adc["ref"], {"pin", "up", "dn", "both"}, {"pin", "up", "dn", "both"}, "adc ref")
        need(all(is_int(adc["ref"][key]) for key in ("pin", "up", "dn")) and is_int(adc["ref"]["both"], True), "adc ref values")


def validate_method(decay, version):
    """§1.3's pulled-phase method; only a v2 record re-encoded offline (method cfg, v3) has unread pulled cycles."""
    need(decay["method"] in (("reg",) if version == 4 else ("reg", "cfg")) and decay["input"] in ("dedic", "gpio_in", None) and decay["polls"] == 64
         and is_int(decay["poll_cyc"], True) and is_int(decay["floor_cyc"], True), "decay method, input, poll and floor")
    need(decay["method"] == "cfg" or not re.search(r"=[bsvhd-][umn][umn][01-]:-,|=-", decay["pins"]), "unread cycles in a reg sweep")


def validate_lettered_pins(text):
    """§1.3's v4 entries: ascending, at least one crossed phase, nothing else."""
    last = -1
    for entry in filter(None, text.split(" ")):
        match = DECAY_LETTERED.match(entry)
        need(match and match.group(2) and int(match.group(1)) > last and re.match(r"[udrf]", match.group(2)), f"decay entry {entry!r}")
        last = int(match.group(1))


def validate_decay(rec):
    """§1.3: the sweep's settings, the clock and temperature beside them, the pins ascending."""
    if "decay" not in rec:
        need("temp_dc" not in rec, "temp_dc without decay")
        return
    d = rec["decay"]
    keys(d, DECAY_KEYS, DECAY_KEYS - {"scan"}, "decay")
    need(is_int(rec.get("cpu_mhz")) and "temp_dc" in rec and is_int(rec["temp_dc"], True), "decay needs cpu_mhz and temp_dc")
    need(d["sweep"] in ("quick", "full") and d["order"] in ("up", "down"), "decay sweep/order")
    need(all(is_int(d[k]) for k in ("cap_us", "pull_cap_us", "watch_us", "trials")) and "pins" in rec, "decay settings")
    validate_method(d, rec["v"])
    if rec["v"] == 4:
        validate_lettered_pins(d["pins"])
        return
    last = -1
    for e in d["pins"].split(" "):
        m = DECAY.match(e) or DECLINED.match(e)
        need(m and int(m.group(1)) > last, f"decay entry {e!r}")
        need(d["sweep"] == "full" or "m" not in (m.group(3, 4) if m.lastindex > 1 else ""), f"decay entry {e!r}: the quick form has no m")
        last = int(m.group(1))


def validate_race(record):
    """§1.6, HW-96: every number in `race` is the repeat count, a raced pin or a tally; no time, no code."""
    if "race" not in record:
        return
    race = record["race"]
    keys(race, {"n", "pins", "rise", "fall"}, {"n", "pins", "rise", "fall"}, "race")
    pins = race["pins"]
    need(race["n"] == 8 and pins == sorted(set(pins)) and all(is_int(gpio) and gpio >= 0 for gpio in pins), "race n and pins")
    for side in ("rise", "fall"):
        tallies = 0
        for outcome in race[side]:
            need(is_int(outcome[0]) and outcome[0] >= 1, f"race {side}: a tally first")
            tallies += outcome[0]
            flat = [gpio for group in outcome[1:] for gpio in group]
            need(all(isinstance(group, list) and group == sorted(group) and group for group in outcome[1:]), f"race {side}: rank groups")
            need(len(flat) == len(set(flat)) and set(flat) <= set(pins), f"race {side}: a number that is neither a raced pin nor a tally")
        need(tallies == race["n"], f"race {side}: the tallies add up to n")


def validate_sections(rec):
    validate_decay(rec)
    validate_race(rec)
    need(rec["v"] < 4 or not re.search(r"-\d", json.dumps({key: rec[key] for key in ("decay", "race") if key in rec})),
         "a v4 decay or race carries a negative number")
    need(isinstance(rec.get("i2c", []), list), "i2c")
    for e in rec.get("i2c", []):
        keys(e, {"sda", "scl", "a", "id", "src"}, {"sda", "scl", "a"}, "i2c entry")
        need(is_int(e["sda"]) and is_int(e["scl"]), "i2c pins")
        need(all(HEX2.match(a) for a in e["a"]) and e["a"] == sorted(e["a"]), "i2c addresses")
        need(set(e.get("id", {})) <= set(e["a"]) and e.get("src", "driver") == "driver", "i2c id or src")


def validate(rec):
    """§1.1, strictly: unknown keys refused, every type checked."""
    validate_silicon(rec)
    validate_memory(rec)
    if "pins" in rec:
        validate_pins(rec["pins"])
    validate_adc(rec)
    validate_sections(rec)


def package():
    """The package's board_fingerprint (parse_record, distance), or None where it is not given."""
    if not (PACKAGE / "board_fingerprint.py").exists():
        return None
    sys.path.insert(0, str(PACKAGE))
    import board_fingerprint  # noqa: E402
    return board_fingerprint


def rescan_distance(pkg, first, again):
    """§2.1's d from the package; without it, 0 when the pins strings are identical, else 1."""
    if pkg:
        return pkg.distance(pkg.parse_record(first)["record"], pkg.parse_record(again)["record"])["d"]
    a, b = json.loads(first), json.loads(again)
    return 0.0 if a.get("pins") == b.get("pins") else 1.0


def build(tmp, name, srcs, incs, extra=()):
    exe = Path(tmp) / name
    cmd = ["cc", "-Wall", "-Wextra", "-Werror", "-o", str(exe), *map(str, srcs),
           *[f"-I{i}" for i in incs], *extra]
    subprocess.run(cmd, check=True)
    return exe


def replay_agreement(exe, fails):
    """HW-12: the C classifier on the 5 recorded full sweeps (decay_scans.json). Full reproduces the recorded classes;
    the quick form (first trial, held pins left out, cap BFP_DECAY_CAP_US) agrees with the full one, m read as n, on 97%."""
    scans = json.loads(Path(__file__).with_name("decay_scans.json").read_text())

    def least(tr, i):
        return min((t[i] for t in tr if t[i] >= 0), default=-1)

    def feed(name, sc, chip, quick):
        lines = [f"run {name} {int(chip == 'ESP32-S3')} {int(quick)}"]
        for g, p in sc["pins"].items():
            tr = p["tr"][:1 if quick else None]
            if quick and p["state"] in ("held_high", "held_low"):
                continue
            lines.append(f"{g} {int(tr[0][0] == -3)} {least(tr, 0)} {least(tr, 3)} {least(tr, 2)}")
        return lines + ["end"]

    text = "\n".join(l for n, v in scans.items() for q in (False, True) for l in feed(f"{n}|{int(q)}", v["scan"], v["chip"], q))
    run = subprocess.run([str(exe), "replay"], input=text, capture_output=True, text=True, check=True)
    out = run.stdout
    got = {}
    for line in out.splitlines():
        _, run, g, cls = line.split(" ")
        got.setdefault(run, {})[g] = cls
    agree = total = 0
    for n, v in scans.items():
        full, quick = got[f"{n}|0"], got[f"{n}|1"]
        want = dict(e.split("=") for e in v["decay"].split(" "))
        fails += [f"{n}: the C full classes differ from the recorded ones"] if full != want else []
        fails += [f"{n}: the quick form wrote an m"] if any("m" in c for c in quick.values()) else []
        total += len(quick)
        agree += sum(full[g].replace("m", "n") == c for g, c in quick.items())
    print(f"  quick vs full on the recorded sweeps, m read as n: {agree}/{total} pins ({agree / total:.1%})")
    fails += [f"quick agrees with full on {agree}/{total}, under 97%"] if agree / total < 0.97 else []


TICK_S = 0.010        # one scheduler tick at CONFIG_FREERTOS_HZ=100: the yield between pins (pinchar.c)
PIN_WATCH_S = 0.024   # bfp_esp_read_level() watches 24 ms per pull, two pulls per pin
ADC_READ_SECONDS = 0.0013   # board_fingerprint_read_millivolts(): a 0.5 ms settle and 16 conversions, modelled at 50 us each
ADC_READS = 6         # three operating points, each read twice
ADC_PINS = range(1, 21)   # the recorded sweeps are all ESP32-S3, whose ADC1 and ADC2 reach GPIO 1-20
BUDGET_S = 2.0        # the whole electrical fingerprint on a first boot: pins plus quick decay


def modelled_seconds(sc, cap_us=1000, yields_per_pin=1):
    """pins step + quick decay of a recorded sweep's pins, from its measured cells. A MODEL, not a measurement: QEMU has
    no pad capacitance, so the float phases are the recorded crossing times (first trial) or the ceiling; the pulled phases
    are the recorded cycles at 160 MHz, capped at 1 ms; every yield is a whole tick."""
    pins = len(sc["pins"]) * 2 * PIN_WATCH_S + sum(int(gpio) in ADC_PINS for gpio in sc["pins"]) * ADC_READS * ADC_READ_SECONDS
    decay = 0.0
    for p in sc["pins"].values():
        rp, fp, rf, ff = p["tr"][0]
        if rp == -3 or p["state"] in ("held_high", "held_low"):
            continue
        decay += yields_per_pin * TICK_S
        for t in (rf, ff):
            decay += (t if 0 <= t < cap_us else cap_us) / 1e6
        for cyc in (rp, fp):
            decay += min(1e-3, cyc / 160e6) if cyc > 0 else 1e-3
    return pins, decay


def time_budget(fails):
    """The pins step and the quick decay together stay inside BUDGET_S on every recorded board; the HW-12 form with a
    yield after each of the four phases would not."""
    scans = json.loads(Path(__file__).with_name("decay_scans.json").read_text())
    worst = worst_phase = 0.0
    for v in scans.values():
        pins, decay = modelled_seconds(v["scan"])
        worst = max(worst, pins + decay)
        worst_phase = max(worst_phase, sum(modelled_seconds(v["scan"], yields_per_pin=5)))
    print(f"  modelled pins + quick decay, worst of {len(scans)} recorded boards: {worst:.2f} s "
          f"(a yield per phase: {worst_phase:.2f} s); budget {BUDGET_S} s (a model: QEMU has no pad capacitance)")
    fails += [f"pins + quick decay modelled at {worst:.2f} s, over {BUDGET_S} s"] if worst >= BUDGET_S else []
    fails += ["the yield-per-phase form fits the budget: use it and drop this test's reason"] if worst_phase < BUDGET_S else []


def c_tests(tmp, fails):
    """test_fp.c and test_fp_qr.c; the records test_fp.c prints."""
    qrgen = fetchdep.source_dir(FP / "deps" / "qrcodegen.json") / "c"
    quirc = fetchdep.source_dir(Path(__file__).resolve().parent / "deps" / "quirc.json") / "lib"
    exe = build(tmp, "test_fp", [Path(__file__).with_name("test_fp.c"), FP / "bfp_core.c"], [FP / "include"])
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print("\n".join(line for line in r.stdout.splitlines() if not line.startswith("RECORD ")))
    fails += ["test_fp"] if r.returncode else []
    replay_agreement(exe, fails)
    pull_vectors(exe, fails)
    time_budget(fails)
    records = [("test_fp", line[7:]) for line in r.stdout.splitlines() if line.startswith("RECORD ")]
    objs = []   # quirc is third-party: built without our warning flags
    for c in sorted(quirc.glob("*.c")):
        objs.append(Path(tmp) / (c.stem + ".o"))
        subprocess.run(["cc", "-O2", "-w", "-c", "-o", str(objs[-1]), str(c), f"-I{quirc}"], check=True)
    exe = build(tmp, "test_fp_qr", [Path(__file__).with_name("test_fp_qr.c"), FP / "bfp_qr.c", FP / "bfp_proof.c",
                                    qrgen / "qrcodegen.c", *objs], [FP / "include", qrgen, quirc], ["-lm"])
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout, end="")
    fails += ["test_fp_qr"] if r.returncode else []
    return records


def captured_run(log, pkg, fails):
    """One captured console: its fp lines, none carrying a MAC printed beside them, rescans close."""
    text = log.read_text(errors="replace")
    fps = [line for line in text.splitlines() if line.startswith('{"t":"fp"')]
    fails += [f"{log.name}: no fp line"] if not fps else []
    macs = {m.lower() for m in re.findall(r"([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})", text)}
    forms = {f for m in macs for f in (m, m.replace(":", ""), m.replace(":", "-"))}
    fails += [f"{log.name}: a MAC printed beside it is in an fp line" for fp in fps if any(f in fp.lower() for f in forms)]
    rescans = [f for f in fps if '"pins"' in f]
    for i, again in enumerate(rescans[1:], 1):
        d = rescan_distance(pkg, rescans[0], again)
        print(f"  {log.name}: rescan {i} at distance {d}")
        fails += [f"{log.name}: rescan {i} is {d} from the first (T_UNIT 0.15)"] if d > 0.15 else []
    print(f"  {log.name}: {len(fps)} fp line(s), {len(macs)} MAC(s) looked for")
    return [(log.name, fp) for fp in fps]


def pull_vectors(program, fails):
    """HW-12: board_fingerprint_external_pull_ohms() answers every shared vector."""
    cases = json.loads(Path(__file__).with_name("vectors").joinpath("external_pull.json").read_text())["cases"]
    text = "".join(f"{case['millivolts']} {case['top']} {int(case['up'])}\n" for case in cases)
    got = subprocess.run([str(program), "pull"], input=text, capture_output=True, text=True, check=True).stdout.split("\n")
    for case, line in zip(cases, got):
        fails += [f"external pull, {case['name']}: {line} (want {case['ohms']})"] if [int(value) for value in line.split()] != case["ohms"] else []
    twin = ROOT / "lumilang-tools" / "packages" / "board-fingerprint" / "vectors" / "external_pull.json"
    if twin.exists():   # the package's copy, which its JavaScript and Python twins are held to
        fails += ["external_pull.json differs from the board-fingerprint package's"] if json.loads(twin.read_text()) != json.loads(
            Path(__file__).with_name("vectors").joinpath("external_pull.json").read_text()) else []
    print(f"  external pull: {len(cases)} shared vectors{', the same as the package' if twin.exists() else ''}")


def check_record(pkg, line):
    need(len(line.encode()) <= BUDGET, f"{len(line.encode())} bytes")
    validate(json.loads(line))
    got = pkg.parse_record(line) if pkg else {"ok": True}
    need(got["ok"], f"the package refuses it: {got.get('errors')}")


def reencoded(fails):
    """fingerprint_reencode.py's selftest, and its re-encoded v2 sample held to §1 like any record."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import fingerprint_reencode  # noqa: E402
    fails += ["fingerprint_reencode selftest"] if fingerprint_reencode.selftest() else []
    sample = dict(fingerprint_reencode.SAMPLE, pkg=0, blk=None, strap=None, rst=None, flash={"mb": 4}, psram={"src": "none"},
                  con={"u0": True, "usj": False}, pins="0=A10:22,0 2=A10:25,0 4=F10:22,0 6=R-- 13=H11:31,31 27=L00:7,0")
    return [("fingerprint_reencode", json.dumps(fingerprint_reencode.reencode_record(sample)))]


# What would carry a pad's pull across a reset; the straps are safe to pull only while nothing does.
PAD_HOLD = re.compile(r"\b(?:rtc_)?gpio_(?:deep_sleep_)?hold_en\s*\(|\bgpio_force_hold_all\s*\(|\brtc_gpio_force_hold_en_all\s*\("
                      r"|\b\w*PAD_HOLD\w*|\b\w*_FORCE_HOLD\b|\bhal_gpio_hold_en|\bgpio_ll_hold_en")
HOLD_TREES = ("probe/main", "probe/components", "components/board_io")


def pad_holds(root):
    """Every line under the probe's sources that holds a pad, as `path:line`."""
    found = []
    for tree in HOLD_TREES:
        for source in sorted((root / tree).rglob("*")):
            if source.suffix in (".c", ".h", ".inc", ".cpp") and "build" not in source.parts:
                lines = source.read_text(errors="replace").splitlines()
                found += [f"{source.relative_to(root)}:{number}" for number, line in enumerate(lines, 1) if PAD_HOLD.search(line)]
    return found


def no_pad_hold(fails):
    with tempfile.TemporaryDirectory() as scratch:
        planted = Path(scratch) / HOLD_TREES[0] / "planted.c"
        planted.parent.mkdir(parents=True)
        planted.write_text("void f(void) { rtc_gpio_hold_en(GPIO_NUM_0); gpio_hold_en(2); }\n")
        fails += ["the pad-hold check missed a planted rtc_gpio_hold_en"] if len(pad_holds(Path(scratch))) != 1 else []
    fails += [f"{where}: holds a pad" for where in pad_holds(ROOT)]


def main():
    fails, pkg = [], package()
    no_pad_hold(fails)
    with tempfile.TemporaryDirectory() as tmp:
        records = c_tests(tmp, fails)
    records += reencoded(fails)
    for log in sorted(RUNS.glob("*.log")):
        records += captured_run(log, pkg, fails)
    for where, line in records:
        try:
            check_record(pkg, line)
        except (Bad, ValueError) as e:
            fails.append(f"{where}: {e}: {line[:120]}")
    print(f"  {len(records)} records validated against §1"
          + (f" and the package's parse_record ({PACKAGE})" if pkg else " (the package was not given: $BOARD_FINGERPRINT_PY)"))
    for f in fails:
        print("  FAIL ", f)
    print(f"test_fingerprint: {'FAIL' if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
