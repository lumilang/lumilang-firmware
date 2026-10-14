#!/usr/bin/env python3
"""Re-encode stored fingerprint records v2 as v3 (probe/FINGERPRINT.md §1.1), offline.

    python3 probe/test/fingerprint_reencode.py [IN [OUT]]      JSON lines, `-` or absent for stdin/stdout
    python3 probe/test/fingerprint_reencode.py --selftest

Each input line is a record, `{"t":"fp",...}`, or an object holding one under `record` or `fp` (a database
export's row); everything else on the line is kept. A v3 record passes through, any other version is an error.

v3 redefined two v2 fields, so they cannot be converted, only marked unread: the pulled cycles (`rpu`, `fpd`) timed
gpio_config() and become `-` with the pull class `-` (their codes -1/-2/-3 stay: they say which way a pin is held),
and every millivolt came from a floating pad, so the inventory's `mvu`/`mvd` are dropped and an `A` class is derived
again from the two digital reads. `adc.path` 0 and `decay.method` `cfg` say how the record was read. Floating
crossings, edges, spread, idle level and `i2c` were valid and are kept.

Reads and writes files only; running it against a database is a separate, deliberate step. @req HW-34
"""
import json
import re
import sys

DIGITAL = {("1", "0"): "F", ("1", "1"): "H", ("0", "0"): "L", ("0", "1"): "U"}
PIN = re.compile(r"(\d+)=([A-Z])([01-])([01-])(?::.*)?$")
DECAY = re.compile(r"(\d+)=([bsvhd])([umn])([umn])([01-]):(-?\d+),(-?\d+),(.*)$")
OLD_ADC = {"path": 0, "scheme": [None, None], "atten": 12, "settle_us": 0, "n": 1, "pull_held": None, "ref": None}


def reencode_pins(text):
    """The inventory without millivolts; an analog class re-derived from the digital reads."""
    out = []
    for entry in text.split(" "):
        match = PIN.match(entry)
        if not match:
            raise ValueError(f"pins entry {entry!r}")
        gpio, cls, up, down = match.groups()
        cls = DIGITAL.get((up, down), "N") if cls == "A" else cls
        out.append(f"{gpio}={cls}{up}{down}")
    return " ".join(out)


def reencode_cycles(value):
    """A pulled time is unread now; a code stays."""
    return value if int(value) < 0 else "-"


def reencode_decay(decay):
    out = dict(decay)
    entries = []
    for entry in decay["pins"].split(" "):
        match = DECAY.match(entry)
        if not match:
            entries.append(entry)   # a declined pin, `<gpio>=dnn`, has no cycles
            continue
        gpio, pull, fall, rise, idle, rise_pulled, fall_pulled, rest = match.groups()
        pull = pull if int(rise_pulled) < 0 else "-"
        entries.append(f"{gpio}={pull}{fall}{rise}{idle}:{reencode_cycles(rise_pulled)},{reencode_cycles(fall_pulled)},{rest}")
    out.pop("pins")
    out.update({"method": "cfg", "input": None, "polls": 64, "poll_cyc": None, "floor_cyc": None,
                "pins": " ".join(entries)})
    return out


def reencode_record(record):
    if record.get("v") == 3:
        return record
    if record.get("v") != 2:
        raise ValueError(f"record version {record.get('v')!r}")
    out = {}
    for key, value in record.items():
        if key == "pins":
            out["pins"] = reencode_pins(value)
            out["adc"] = dict(OLD_ADC)
        elif key == "decay":
            out["decay"] = reencode_decay(value)
        else:
            out[key] = value
    out["v"] = 3
    return out


def reencode_line(line):
    row = json.loads(line)
    for key in ("record", "fp"):
        if isinstance(row.get(key), dict):
            return {**row, key: reencode_record(row[key])}
    return reencode_record(row)


SAMPLE = {"t": "fp", "v": 2, "src": "probe", "fw": "07c7ea8", "chip": "ESP32", "rev": 101, "cores": 2, "cpu_mhz": 160,
          "pins": "0=A10:22,0 2=A10:25,0 4=F10:22,0 27=L00:7,0 13=H11:31,31 6=R--",
          "temp_dc": None,
          "decay": {"sweep": "full", "cap_us": 20000, "pull_cap_us": 1000, "watch_us": 3000, "trials": 3, "order": "up",
                    "pins": "0=dnn 2=bmn1:5112,5106,-1,16740,0,5,3 27=hnn0:-1,-2,-1,-2,0,0,- 33=sun1:5227,5211,-1,27,0,2,-!"},
          "i2c": [{"sda": 21, "scl": 22, "a": [], "id": {}}]}


def selftest():
    got = reencode_record(SAMPLE)
    want_pins = "0=F10 2=F10 4=F10 27=L00 13=H11 6=R--"
    want_decay = "0=dnn 2=-mn1:-,-,-1,16740,0,5,3 27=hnn0:-1,-2,-1,-2,0,0,- 33=-un1:-,-,-1,27,0,2,-!"
    checks = [(got["v"] == 3, "v"), (got["pins"] == want_pins, f"pins {got['pins']}"),
              (got["adc"] == OLD_ADC, "adc path 0"), (got["decay"]["pins"] == want_decay, f"decay {got['decay']['pins']}"),
              (got["decay"]["method"] == "cfg" and got["decay"]["poll_cyc"] is None, "method"),
              (got["i2c"] == SAMPLE["i2c"] and got["fw"] == SAMPLE["fw"], "kept"),
              (reencode_record(got) is got, "v3 passes through"),
              (reencode_line(json.dumps({"id": "x", "record": SAMPLE}))["record"]["v"] == 3, "a row's record")]
    try:
        reencode_record({**SAMPLE, "v": 1})
        checks.append((False, "v1 refused"))
    except ValueError:
        pass
    fails = [why for ok, why in checks if not ok]
    for why in fails:
        print("  FAIL ", why)
    print(f"fingerprint_reencode selftest: {'FAIL' if fails else 'ok'}")
    return 1 if fails else 0


def main(argv):
    if "-h" in argv or "--help" in argv:
        print(__doc__.strip())
        return 0
    if "--selftest" in argv:
        return selftest()
    source = open(argv[0]) if argv and argv[0] != "-" else sys.stdin
    target = open(argv[1], "w") if len(argv) > 1 and argv[1] != "-" else sys.stdout
    for number, line in enumerate(source, 1):
        if line.strip():
            try:
                target.write(json.dumps(reencode_line(line), separators=(",", ":")) + "\n")
            except (ValueError, KeyError) as error:
                sys.exit(f"fingerprint_reencode: line {number}: {error}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
