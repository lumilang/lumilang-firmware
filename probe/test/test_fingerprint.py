#!/usr/bin/env python3
"""The fingerprint record v1 and the screen proof, on the host (HW-34, HW-39).

    python3 probe/test/test_fingerprint.py

1. test_fp.c: board_fp's class table, R/O/B gating, decay classes, I2C entry and the 1536-byte
   budget, for esp32, esp32s3, esp32c3 and esp32p4; every record it prints is validated here.
2. test_fp_qr.c: the proof drawn per display class and decoded back with quirc.
3. probe/test/fp_runs/*.log: fp lines captured from booted images (QEMU), each validated, none
   carrying the board's MAC, and the rescans of one boot within distance 0.15 of each other
   (the package's §2.1 distance; without the package, identical pins).

Records are validated against probe/FINGERPRINT.md §1 by `validate()` below and, with
$BOARD_FINGERPRINT_PY set to the package's python/ directory, by its own parse_record.

@req HW-34 @req HW-39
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
BUDGET = 1536

CHIPS = {"ESP32", "ESP32-S2", "ESP32-S3", "ESP32-C3", "ESP32-C5", "ESP32-C6", "ESP32-H2", "ESP32-P4"}
TOP = {"t", "v", "src", "fw", "chip", "rev", "cores", "pkg", "blk", "strap", "rst", "flash", "psram",
       "con", "usb", "pins", "decay", "i2c"}
PIN = re.compile(r"(\d+)=([FHLAXUORBN])([01-])([01-])(?::(\d+|-),(\d+|-))?$")
DECAY = re.compile(r"(\d+)=([bsvhd])([umn])([umn])$")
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
    need(rec.get("t", "fp") == "fp" and rec["v"] == 1, "t/v")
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
    """§1.2's string, ascending; returns {gpio: class}."""
    pins, last = {}, -1
    for e in text.split(" "):
        m = PIN.match(e)
        need(m, f"pins entry {e!r}")
        g, cls, up, dn, mvu, mvd = m.groups()
        need(int(g) > last, f"pins not ascending at {e}")
        need(cls not in "ORB" or (up == dn == "-" and mvu is None), f"{e}: an unmeasured pin carries no reading")
        need(all(mv in (None, "-") or 0 <= int(mv) <= 31 for mv in (mvu, mvd)), f"{e}: mv out of 0..31")
        last = int(g)
        pins[last] = cls
    return pins


def validate_sections(rec):
    last = -1
    for e in rec["decay"].split(" ") if rec.get("decay") else []:
        m = DECAY.match(e)
        need(m and int(m.group(1)) > last and "pins" in rec, f"decay entry {e!r}")
        last = int(m.group(1))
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


def c_tests(tmp, fails):
    """test_fp.c and test_fp_qr.c; the records test_fp.c prints."""
    qrgen = fetchdep.source_dir(FP / "deps" / "qrcodegen.json") / "c"
    quirc = fetchdep.source_dir(Path(__file__).resolve().parent / "deps" / "quirc.json") / "lib"
    exe = build(tmp, "test_fp", [Path(__file__).with_name("test_fp.c"), FP / "bfp_core.c"], [FP / "include"])
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print("\n".join(line for line in r.stdout.splitlines() if not line.startswith("RECORD ")))
    fails += ["test_fp"] if r.returncode else []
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


def check_record(pkg, line):
    need(len(line.encode()) <= BUDGET, f"{len(line.encode())} bytes")
    validate(json.loads(line))
    got = pkg.parse_record(line) if pkg else {"ok": True}
    need(got["ok"], f"the package refuses it: {got.get('errors')}")


def main():
    fails, pkg = [], package()
    with tempfile.TemporaryDirectory() as tmp:
        records = c_tests(tmp, fails)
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
