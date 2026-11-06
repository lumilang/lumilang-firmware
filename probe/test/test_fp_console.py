#!/usr/bin/env python3
"""The console parser against the firmware's own output, not hand-written lines (HW-34, CLD-81).

    BOARD_FINGERPRINT_DIR=<the package's directory> python3 probe/test/test_fp_console.py [--regen]

Builds probe/main/fingerprint.c and panel/main/panel_fp.c unchanged on the host (probe/test/lumip_host/
supplies the silicon, pads and bus around them), runs both for three chip families and feeds each
console to the package's JavaScript parser and its Python twin: they must give identical results,
every field must be known to the parser, no seeded credential may appear in any output, the panel
prints its fingerprint record and nothing else, and truncated, spliced and interleaved lines parse. The pin race
ranks the host model's loads (probe_host.c) in order on every repeat, leaving out the pin that never flips, and runs
alone with no decay; the package derives the pins whose decay never crossed from decayEligible alone.

The host has no pad capacitance: the decay values are a formula, so only the line format and the
field set are the firmware's own. lumip_host/captures/ is what this prints, written by --regen and
never by hand; a firmware change that moves it fails here until it is regenerated and reviewed.
The recorded probe runs (runs/, fp_runs/) are real boards' consoles and are held to the same rules.

@req HW-34 @req CLD-81 @req HW-96 @req WEB-40 @req SEC-24
"""
import fcntl
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
FPH = HERE / "lumip_host"
CAPTURES = FPH / "captures"
COMP = ROOT / "probe" / "components" / "board_fp"
PKG = Path(os.environ["BOARD_FINGERPRINT_DIR"]).resolve()   # the package's directory, from the caller
sys.path.insert(0, str(ROOT / "tools"))
import fingerprint_data  # noqa: E402
import firmware_headers  # noqa: E402

fingerprint_data.ensure()   # the package's corpus, library, drives table and vectors are generated (CI-42)
CHIPS = ("esp32", "esp32s3", "esp32c3")
# The line types the probe's fingerprint code prints; a new one is a decision, so it fails here.
KNOWN_TYPES = {"fp", "note", "err", "i2cscan"}
PROBE_ONLY = ("decay", "i2c", "fpscan", "sess")
TEST_MAC = "02:00:00:00:00:01"
MAC_SHAPE = re.compile(r"(?i)(?<![0-9a-f])[0-9a-f]{2}([:-])(?:[0-9a-f]{2}\1){4}[0-9a-f]{2}(?![0-9a-f])")   # SEC-24
CC = ["cc", "-Wall", "-Wextra", "-Werror", f"-I{FPH}/stubs", f"-I{ROOT}/plugin/host/shim", f"-I{FPH}",
      f"-I{COMP}/include"]


def build(tmp):
    common = [FPH / "host_common.c", COMP / "bfp_core.c"]
    exes = {"probe": Path(tmp) / "probe_host", "panel": Path(tmp) / "panel_host"}
    firmware_headers.write(["panel"])
    subprocess.run([*CC, f"-I{ROOT}/probe/main", f"-I{ROOT}/components/board_io/include", "-o", exes["probe"],
                    FPH / "probe_host.c", ROOT / "probe/main/fingerprint.c", ROOT / "probe/main/pinrace.c", HERE / "race_model.c",
                    ROOT / "components/board_io/board_io_select.c", *common], check=True)
    subprocess.run([*CC, f"-I{ROOT}/panel/main", f"-I{ROOT}/components/board_io/include", "-DESP_PLATFORM", "-o",
                    exes["panel"], FPH / "panel_host.c", ROOT / "panel/main/panel_fp.c",
                    ROOT / "components/board_io/board_io_power.c", ROOT / "components/board_io/board_io_out.c", ROOT / "components/board_io/board_io_part.c", *common], check=True)
    return exes


def run(exe, *args):
    return subprocess.run([str(exe), *args], capture_output=True, text=True, check=True).stdout


def node_json(payload, *args):
    """fp_console.mjs's JSON for `payload`, through a 4 KiB pipe: a node that exits with output still queued is cut there, as a runner's shrunk pipes cut it at 8 and 16 KiB."""
    with tempfile.TemporaryFile("w+") as payload_file:
        payload_file.write(json.dumps(payload))
        payload_file.seek(0)
        read_end, write_end = os.pipe()
        fcntl.fcntl(write_end, fcntl.F_SETPIPE_SZ, 4096)
        child = subprocess.Popen(["node", str(HERE / "fp_console.mjs"), str(PKG), *args], stdin=payload_file, stdout=write_end)
        os.close(write_end)
        with os.fdopen(read_end, "rb") as reader:
            out = reader.read()
    if child.wait():
        raise subprocess.CalledProcessError(child.returncode, child.args)
    return json.loads(out)


def parse_py(texts):
    sys.path.insert(0, str(PKG / "python"))
    import board_fingerprint as bf  # noqa: E402
    return [json.loads(json.dumps(bf.session_from_transcript(t))) for t in texts]


def parse_both(texts, fails, what):
    js, python = node_json(texts), parse_py(texts)
    for index, (from_js, from_python) in enumerate(zip(js, python)):
        if from_js != from_python:
            fails.append(f"{what}[{index}]: the JavaScript parser and the Python twin disagree")
            break
    return js


def fp_lines(text):
    return [ln for ln in text.splitlines() if '{"t":"fp"' in ln]


def check_capture(name, text, sess, fails):
    lines = text.splitlines()
    if sess["log"] != lines or sess["dropped"]:
        fails.append(f"{name}: the log is not the console line for line ({sess['dropped']} dropped)")
    if len(sess["records"]) != len(fp_lines(text)) or sess["malformed"]:
        fails.append(f"{name}: {len(fp_lines(text))} fp lines, {len(sess['records'])} accepted, "
                     f"{sess['malformed']} malformed")
    for r in sess["records"]:
        if r["warnings"]:
            fails.append(f"{name}: the parser does not know {r['warnings']}")
    unknown = {entry["t"] for entry in sess["index"]} - KNOWN_TYPES
    if unknown:
        fails.append(f"{name}: line types {sorted(unknown)} are not on the list")
    if len(text.encode()) > 0 and not fp_lines(text):
        fails.append(f"{name}: no fp line")


def check_panel(name, text, fails):
    lines = text.splitlines()
    if len(lines) != 1 or not lines[0].startswith('{"t":"fp"'):
        fails.append(f"{name}: the panel's console is not exactly one fp line")
        return
    rec = json.loads(lines[0])
    fails += [f"{name}: the panel record carries {k}" for k in PROBE_ONLY if k in rec]
    if rec.get("src") != "panel":
        fails.append(f"{name}: src is {rec.get('src')}")


def check_secrets(name, blobs, canaries, fails):
    for c in canaries:
        fails += [f"{name}: the canary {c} is in {what}" for what, b in blobs.items() if c in b]
    forms = {TEST_MAC.lower(), TEST_MAC.replace(":", "").lower()}
    rest = re.sub(r'"mac":"[0-9a-f]{12}"', "", "\n".join(blobs.values()).lower())
    fails += [f"{name}: the test MAC is outside mac" for f in forms if f in rest]


def credential_lines(canaries):
    ssid, pw, tok = canaries
    return [f"setup ssid={ssid} pass={pw}", f'{{"t":"wifi","ssid":"{ssid}","rssi":-40}}',
            f"> wifi {ssid} {pw}", f"mqtt password: {pw}", f"Authorization: Bearer {tok}",
            f"cfg {{token={tok}}}"]


def check_mixed(name, text, canaries, fails):
    """The console as a page sees it: the page's credential lines and log chatter between the firmware's."""
    lines = text.splitlines()
    creds = credential_lines(canaries)
    chatter = ["I (1203) wifi: connected", "\x1b[0;33mW (5) heap: low\x1b[0m", "", "ets Jun  8 2016 00:22:57"]
    mixed = []
    for i, ln in enumerate(lines):
        mixed += [creds[i % len(creds)], chatter[i % len(chatter)], ln]
    sess = parse_both(["\r\n".join(mixed) + "\r\n"], fails, f"{name} mixed")[0]
    keep = [ln for ln in mixed if ln not in creds]
    if sess["log"] != keep:
        fails.append(f"{name}: the mixed console is not kept line for line")
    if sess["dropped"] != len(lines):
        fails.append(f"{name}: {sess['dropped']} credential lines dropped, {len(lines)} sent")
    if len(sess["records"]) != len(fp_lines(text)):
        fails.append(f"{name}: a record was lost between the log lines")
    check_secrets(f"{name} mixed", {"upload": json.dumps(sess)}, canaries, fails)


def check_cuts(name, text, fails):
    """Every sixth byte offset of each distinct fp line past its type marker, cut off; the shortest whole line after it must still parse."""
    texts, wants = [], 0
    distinct = list(dict.fromkeys(fp_lines(text)))
    follower = min(distinct, key=len)
    for line in distinct:
        for cut in range(11, len(line) - 1, 6):
            texts.append(line[:cut] + "\n" + follower + "\n")
            wants += 1
    out = parse_both(texts, fails, f"{name} cuts")
    bad = [i for i, s in enumerate(out) if len(s["records"]) != 1 or s["malformed"] != 1]
    if bad:
        fails.append(f"{name}: {len(bad)} of {wants} cut lines were accepted or broke the next line")


def check_splices(name, text, fails):
    texts = []
    for ln in fp_lines(text):
        for at in (20, len(ln) // 2, len(ln) - 3):
            texts.append(ln[:at] + "I (77) wifi: up\n" + ln[at:] + "\n" + ln + "\n")
    out = parse_both(texts, fails, f"{name} splices")
    bad = [i for i, s in enumerate(out) if len(s["records"]) != 1 or s["malformed"] != 1]
    if bad:
        fails.append(f"{name}: {len(bad)} of {len(texts)} spliced lines were accepted or broke the next line")


def race_load(gpio, rising):
    """probe_host.c's race_model_samples(): samples until the pin flips, 0 never."""
    if gpio == (7 if rising else 8):
        return 0
    return 1 + gpio * 7 % 5 if rising else 1 + gpio * 3 % 4


def check_race(name, text, fails):
    """Every repeat ranks the raced pins by load, ties in one rank, the never-flipping pin unlisted."""
    races = [json.loads(line)["race"] for line in fp_lines(text) if '"race"' in line]
    if not races:
        fails.append(f"{name}: no record carries the race")
    for race in races:
        for side, rising in (("rise", True), ("fall", False)):
            loads = sorted({race_load(gpio, rising) for gpio in race["pins"]} - {0})
            want = [[8, *[[gpio for gpio in race["pins"] if race_load(gpio, rising) == load] for load in loads]]]
            if race[side] != want:
                fails.append(f"{name}: the {side} race is {race[side]}, the loads give {want}")


def check_race_alone(name, text, fails):
    """`fingerprint race` before any decay: its record carries the race and no decay (WEB-40)."""
    first = next((json.loads(line) for line in fp_lines(text) if '"race"' in line), {})
    if "decay" in first:
        fails.append(f"{name}: the first record with the race also carries a decay")


def check_absent(name, text, fails):
    """A pin that crossed nowhere is not in decay.pins, and decayClass gives it no crossing in every phase."""
    sys.path.insert(0, str(PKG / "python"))
    import board_fingerprint as package  # noqa: E402
    for line in fp_lines(text):
        record = json.loads(line)
        if "decay" not in record or record["v"] != 4 or "45=" not in record["pins"] or record["pins"].count("=B") > 0:
            continue
        written = package.parse_decay_pins(record["decay"]["pins"], 4)
        absent = set(package.decay_eligible(record)) - {int(gpio) for gpio in written}
        classes = package.decay_class(record)
        if 46 not in absent or 46 in {int(gpio) for gpio in written} or classes.get("46") != "hnn" or classes.get("41", "")[1:] != "nn":
            fails.append(f"{name}: GPIO 46 never crossed: absent {sorted(absent)}, classes {classes.get('46')} {classes.get('41')}")


def check_golden_race(fails):
    """The goldens (the backtest's pads, probe/test/host/world.c): each rise rank's pins rose under the pull no later than
    the next rank's, by the decay's own pulled cycles, so the race order is the load order."""
    sys.path.insert(0, str(PKG / "python"))
    import board_fingerprint as package  # noqa: E402
    checked = 0
    for path in sorted(golden for golden in (PKG / "fixtures" / "golden").glob("fp_*.console") if not golden.name.startswith("lumip_host")):
        for line in fp_lines(path.read_text()):
            record = json.loads(line)
            if record.get("v") != 4 or "race" not in record or "decay" not in record:
                continue
            rise = package.parse_decay_pins(record["decay"]["pins"], 4)
            for outcome in record["race"]["rise"]:
                cycles = [[rise[str(gpio)]["rpu"] for gpio in group] for group in outcome[1:]]
                if any(max(earlier) > min(later) for earlier, later in zip(cycles, cycles[1:])):
                    fails.append(f"{path.name}: the rise race {outcome} is not the pulled-rise order {cycles}")
            checked += 1
    if not checked:
        fails.append("no golden record carries a v4 decay and a race")


def check_inventory(fails):
    """The ranking sees every pin and I2C pair of a golden record, in the JavaScript package and the Python twin alike (ft#131, ft#133)."""
    sys.path.insert(0, str(PKG / "python"))
    import board_rank as rank  # noqa: E402
    records = {path.name: json.loads(fp_lines(path.read_text())[-1]) for path in sorted((PKG / "fixtures" / "golden").glob("*.console"))
               if fp_lines(path.read_text()) and not path.name.startswith("lumip_host")}
    names = [name for name, record in records.items() if record.get("pins")]
    for name, from_js in zip(names, node_json([records[name] for name in names], "inventory")):
        record = records[name]
        wanted = {entry.split("=")[0] for entry in record["pins"].split()}
        pairs = {(pair["sda"], pair["scl"]) for pair in record.get("i2c", [])}
        for side, inventory in (("JavaScript", from_js), ("Python", json.loads(json.dumps(rank.inventory_from_record(record))))):
            if set(inventory["pins"]) != wanted:
                fails.append(f"{name}: the {side} inventory lacks pins {sorted(wanted - set(inventory['pins']))} or adds {sorted(set(inventory['pins']) - wanted)}")
            seen = {(scan["sda"], scan["scl"]) for scan in inventory["i2c"]}
            if not pairs <= seen:
                fails.append(f"{name}: the {side} inventory lacks I2C pairs {sorted(pairs - seen)}")
    if not names:
        fails.append("no golden record carries pins")


def check_recorded(fails):
    paths = sorted((HERE / "runs").glob("*.jsonl")) + sorted((HERE / "fp_runs").glob("*.log"))
    texts = [path.read_text(errors="replace") for path in paths]
    fails += [f"{path.name}: holds a MAC" for path, text in zip(paths, texts) if MAC_SHAPE.search(text)]
    for path, text, parsed in zip(paths, texts, parse_both(texts, fails, "recorded")):
        if parsed["log"] != text.splitlines() or parsed["dropped"]:
            fails.append(f"{path.name}: a recorded probe line was dropped or changed")
        fails += [f"{path.name}: the parser does not know {record['warnings']}" for record in parsed["records"] if record["warnings"]]
    return len(paths)


def main():
    regen = "--regen" in sys.argv
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        exes = build(tmp)
        canaries = run(exes["probe"], "--canaries").split()
        outs = {(fw, c): run(exes[fw], c) for fw in exes for c in CHIPS}
    CAPTURES.mkdir(exist_ok=True)
    for (fw, chip), text in outs.items():
        path = CAPTURES / f"{fw}-{chip}.console"
        if regen:
            path.write_text(text)
        elif not path.exists() or path.read_text() != text:
            fails.append(f"{path.name}: differs from the firmware's output - run with --regen and review the diff")
    keys = sorted(outs)
    sessions = parse_both([outs[k] for k in keys], fails, "captures")
    for k, sess in zip(keys, sessions):
        name = f"{k[0]}-{k[1]}"
        fails += [f"{name}: its console holds a MAC"] if MAC_SHAPE.search(outs[k]) else []
        check_capture(name, outs[k], sess, fails)
        check_secrets(name, {"output": outs[k], "upload": json.dumps(sess)}, canaries, fails)
        if k[0] == "panel":
            check_panel(name, outs[k], fails)
            continue
        check_race(name, outs[k], fails)
        check_race_alone(name, outs[k], fails)
        check_absent(name, outs[k], fails)
        check_mixed(name, outs[k], canaries, fails)
        check_cuts(name, outs[k], fails)
        check_splices(name, outs[k], fails)
    n = check_recorded(fails)
    check_golden_race(fails)
    check_inventory(fails)
    for f in fails:
        print("  FAIL ", f)
    print(f"test_fp_console: {len(outs)} firmware consoles, {n} recorded runs, {'FAIL' if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
