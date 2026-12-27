#!/usr/bin/env python3
"""chain_mutants — the gates on the probe -> page -> fleet API chain are shown able to fail on the mistakes that happened.

Each mutant puts one real past mistake back into a temporary hard-linked copy of the tree (never the working tree) and
runs the gates, cheapest first, until one goes red. A mutant no gate catches is MISSED and fails this script.

    chain_mutants.py run [--set fast|slow|all] [--only NAME,...] [--matrix] [--jobs N] [--without-service]   --matrix runs every gate on every mutant
    chain_mutants.py list                                                           each mutant, the mistake it repeats, its set
    chain_mutants.py selftest                                                       proves a missed mutant and a stale edit each fail, a submodule not checked out is left out, and every mutant applies

The gates: linecheck, golden (make -C probe/test/host golden), backtest, page (tools/test_page_fp.js), replay (tools/e2e_identify.py --replay), decay and
race (--host, one golden profile each) and console (probe/test/test_fp_console.py). Each mutant names the gate that must catch it;
`fast` is the mutants a gate under 5 s catches, `slow` the rest. --matrix runs every gate on every mutant, for the report.
@req WEB-41 @req WEB-34 @req HW-34
"""
import argparse
import concurrent.futures
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = "lumilang-tools/packages/board-fingerprint"
GATES = {   # cheapest first
    "linecheck": ["python3", "tools/linecheck.py", "check"],
    "golden": ["make", "-C", "probe/test/host", "golden"],
    "backtest": ["make", "-C", "probe/test/host", "backtest"],
    "page": ["node", "tools/test_page_fp.js"],
    "replay": ["python3", "tools/e2e_identify.py", "--replay"],
    "decay": ["python3", "tools/e2e_identify.py", "--host", "fp_esp32_classic"],   # a client placed outside the US: the decay runs
    "race": ["python3", "tools/e2e_identify.py", "--host", "fp_gt911_s3"],   # a client placed in the US: the race runs, the decay does not
    "console": ["python3", "probe/test/test_fp_console.py"],
}
SERVICE = "lumilang-fleet-api"   # private: a checkout without it runs --without-service
SERVICE_GATES = ("replay", "decay", "race")
SERVICE_READS = ("line-renamed",)   # linecheck catches it by the service's own reader
FAST_GATES = ("linecheck", "golden", "backtest")
FINGERPRINT_CORE = "components/board_fp/bfp_core.c"
FINGERPRINT_FLOW = "tools/fpflow.js"
SCAN = "probe/main/i2cscan.c"
ROUTES = "lumilang-fleet-api/src/setups/routes.ts"
RANK = f"{PACKAGE}/rank.js"

# name: (the mistake and where it was found, the gates that must catch it, [(file, old text, new text)]). Each old text occurs once.
MUTANTS = {
    "record-v3": ("df#2154: record v3 where v4 is required", ("golden",), [(FINGERPRINT_CORE, "? 4 : 3);", "? 3 : 3);")]),
    "decay-codes": ("v2: -1/-2/-3 codes in decay.pins, which v4 never writes (HW-96)", ("golden",),
                    [(FINGERPRINT_CORE, "observation->rise_pu >= 0},", "true},")]),
    "decay-crossed-omitted": ("a phase that crossed is left out of decay.pins", ("golden",), [(FINGERPRINT_CORE, "observation->fall_pd >= 0},", "false},")]),
    "decay-uncrossed-kept": ("a pin none of whose phases crossed is written (GPIO 46, test_fp_console)", ("console",),
                             [(FINGERPRINT_CORE, "if (observation->declined || !(field[0].kept || field[1].kept || field[2].kept || field[3].kept)) {",
                               "if (observation->declined) {")]),
    "strap-skipped": ("ft#131: strap pins skipped, 12 of 34 pins lost (the rule df#2168, #2171 and #2173 moved)", ("golden",),
                      [(FINGERPRINT_CORE, "int level_up = hal->read_pull(hal->ctx, gpio, true, &moved);",
                        "int level_up = (gpio == 0 || gpio == 2) ? -1 : hal->read_pull(hal->ctx, gpio, true, &moved);")]),
    "line-renamed": ("a console line type renamed in the firmware only (touch_reset, which the API reads)", ("linecheck",),
                     [("probe/main/rail.c", 'probe_emitf("{\\"t\\":\\"touch_reset\\"', 'probe_emitf("{\\"t\\":\\"touch_rst\\"')]),
    "scan-line-renamed": ("the scan's line renamed where other lines still print the old type", ("golden",),
                          [(SCAN, '\\"t\\":\\"i2cscan\\",\\"sda\\"', '\\"t\\":\\"i2cscn\\",\\"sda\\"')]),
    "touch-field-dropped": ("GAPS G1: a field the API reads (the scan's outcome) is not the one printed", ("backtest",),
                            [(SCAN, '\\"outcome\\":\\"%s\\"', '\\"result\\":\\"%s\\"')]),
    "hello-dropped": ("df#1950: the firmware does not answer hello", ("backtest",), [(
        "probe/main/console.c", "(void) words;\n    char build[17], version[64], draws[32],", "(void) words;\n    return;\n    char build[17], version[64], draws[32],")]),
    "page-sends-mac": ("the page forwards the MAC the probe prints (the replay no longer carries the board line)", ("page",), [(FINGERPRINT_FLOW, "(key === 'mac' ? undefined : value)", "value")]),
    "page-key-unknown": ("the page sends an identify key the API refuses", ("replay",),
                         [(FINGERPRINT_FLOW, "client: compact(built.client)});", "client: compact(built.client), setup: 'x'});")]),
    "identify-400": ("ffa#66: every page identify refused with 400, the API not knowing client_id", ("replay",),
                     [(ROUTES, "client_id: z.uuid().optional(),", "")]),
    "identify-always-400": ("POST /v1/identify answers 400", ("replay",), [(ROUTES, "Identify.parse(unlabelled)", "Identify.parse(null)")]),
    "scan-step-dropped": ("the page does not run the probe step the API orders (the dropped scan)", ("replay",),
                          [(FINGERPRINT_FLOW, "const probeHere = probeStep && !loop.probeGone", "const probeHere = false && probeStep && !loop.probeGone")]),
    "decay-dropped-allowed": ("health said decay:true and the page asks the race instead", ("decay",),
                              [(FINGERPRINT_FLOW, "F.decayAllowed ? 'decay' : 'race'", "'race'")]),
    "decay-kept-race": ("health said decay:false (US) and the page still runs the decay", ("race",),
                        [(FINGERPRINT_FLOW, "F.decayAllowed ? 'decay' : 'race'", "'decay'")]),
    "pins-skipped-js": ("ft#131: the package's inventory skips pins it can read", ("console",),
                        [(RANK, 'String(record?.pins ?? "").split(" ").filter(Boolean)',
                          'String(record?.pins ?? "").split(" ").filter((part) => part && !part.includes("~"))')]),
}


def tracked(source):
    """Every tracked file; a submodule not checked out (the opt-in `specs`) stays a bare gitlink and is left out of the copies."""
    listing = subprocess.run(["git", "ls-files", "--stage", "-z", "--recurse-submodules"], cwd=source, capture_output=True, text=True, check=True)
    files = []
    for entry in filter(None, listing.stdout.split("\0")):
        metadata, name = entry.split("\t", 1)
        if metadata.startswith("160000 "):
            print(f"chain_mutants: submodule {name} is not checked out; left out of the copies", file=sys.stderr)
        else:
            files.append(name)
    return files


def link_tree(source, target, files):
    """Every tracked file hard-linked (copied across file systems); dependency directories linked. Hazard: editing the tree in place during a run changes the copies."""
    for name in files:
        (target / name).parent.mkdir(parents=True, exist_ok=True)
        if (source / name).is_symlink():
            os.symlink(os.readlink(source / name), target / name)
            continue
        try:
            os.link(source / name, target / name)
        except OSError:
            shutil.copy2(source / name, target / name)
    for name in ("node_modules", "lumilang-fleet-api/node_modules", f"{PACKAGE}/node_modules"):
        if (source / name).is_dir():
            (target / name).parent.mkdir(parents=True, exist_ok=True)
            os.symlink((source / name).resolve(), target / name)


def write_new(path, text):
    """A new inode, so a hard-linked original is never written."""
    path.unlink()
    path.write_text(text)


def apply(tree, edits):
    """The edits made; a text that is not there exactly once means the source moved and the mutant is stale."""
    for name, old, new in edits:
        text = (tree / name).read_text()
        if text.count(old) != 1:
            raise SystemExit(f"chain_mutants: stale mutant, {name} holds {text.count(old)} copies of {old[:60]!r}")
        write_new(tree / name, text.replace(old, new))


def run_gate(tree, gate, commands):
    environment = dict(os.environ, BOARD_FINGERPRINT_DIR=str(tree / PACKAGE))
    started = time.monotonic()
    done = subprocess.run(commands[gate], cwd=tree, env=environment, capture_output=True, text=True)
    lines = (done.stdout + done.stderr).strip().splitlines()
    return done.returncode != 0, time.monotonic() - started, lines[-1][:100] if lines else ""


def judge(tree, edits, commands, every, by=None):
    """[(gate, red, seconds, last output line)]: the gates named in `by` (all when `every`), cheapest first, stopping at the first red."""
    apply(tree, edits)
    results = []
    for gate in [gate for gate in commands if every or by is None or gate in by]:
        red, seconds, last_line = run_gate(tree, gate, commands)
        results.append((gate, red, seconds, last_line))
        if red and not every:
            break
    return results


def one_mutant(base, files, name, by, edits, commands, every, scratch):
    tree = scratch / name
    link_tree(base, tree, files)
    if (base / "probe/test/host/build").is_dir():
        shutil.copytree(base / "probe/test/host/build", tree / "probe/test/host/build", dirs_exist_ok=True)
    return name, judge(tree, edits, commands, every, by)


def summary(name, results):
    red = [gate for gate, failed, _, _ in results if failed]
    seconds = sum(spent for _, _, spent, _ in results)
    verdict = f"caught by {', '.join(red)}" if red else "MISSED"
    return f"{name:26} {verdict:34} {seconds:5.1f} s  (" + " ".join(f"{gate} {'red' if failed else 'ok'} {spent:.1f}" for gate, failed, spent, _ in results) + ")" + "".join(f"\n    {gate}: {last}" for gate, failed, _, last in results if failed)


def needs_service(name, mutant):
    """Whether only the private setup service, its source or its answers, can catch the mutant."""
    _, by, edits = mutant
    return name in SERVICE_READS or any(file.startswith(SERVICE) for file, _, _ in edits) or all(gate in SERVICE_GATES for gate in by)


def without_service(commands, mutants):
    """The gates and mutants a public checkout can run; what is left out is named, and tools/private_checks.sh runs it."""
    left = [name for name, mutant in mutants.items() if needs_service(name, mutant)]
    print(f"chain_mutants: without the setup service, left to tools/private_checks.sh: {', '.join(left)}", flush=True)
    gates = {gate: [*command, "--without-service"] if gate == "linecheck" else command
             for gate, command in commands.items() if gate not in SERVICE_GATES}
    return gates, {name: mutant for name, mutant in mutants.items() if name not in left}


def is_fast(mutant):
    return all(gate in FAST_GATES for gate in mutant[1])


def scratch_parent(base):
    """Beside the tree on its file system (hard links), in a directory .gitignore holds."""
    parent = base / "probe" / "build"
    parent.mkdir(parents=True, exist_ok=True)
    return parent


def run(arguments, commands=GATES, mutants=MUTANTS, base=ROOT):
    chosen = {name: mutants[name] for name in (arguments.only.split(",") if arguments.only else mutants)
              if arguments.only or arguments.set == "all" or is_fast(mutants[name]) == (arguments.set == "fast")}
    started = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="chain-mutants-", dir=scratch_parent(base)) as scratch:
        scratch = Path(scratch)
        pristine = scratch / "pristine"
        files = tracked(base)
        link_tree(base, pristine, files)
        for gate in ("golden", "backtest"):   # warm: the host build the copies start from
            if gate in commands and run_gate(pristine, gate, commands)[0]:
                raise SystemExit(f"chain_mutants: the gate {gate} is red on the unmutated tree")
        with concurrent.futures.ThreadPoolExecutor(arguments.jobs) as pool:
            outcomes = list(pool.map(lambda item: one_mutant(pristine, files, item[0], item[1][1], item[1][2], commands, arguments.matrix, scratch), chosen.items()))
    missed = [name for name, results in outcomes if not any(red for _, red, _, _ in results)]
    for name, results in outcomes:
        print(summary(name, results))
    print(f"chain_mutants: {len(outcomes) - len(missed)} of {len(outcomes)} caught in {time.monotonic() - started:.0f} s" + (f"; MISSED {', '.join(missed)}" if missed else ""))
    return 1 if missed else 0


def selftest(mutants=MUTANTS):
    with tempfile.TemporaryDirectory(prefix="chain-mutants-selftest-") as directory:
        base = Path(directory) / "tree"
        base.mkdir()
        subprocess.run(["git", "init", "-q"], cwd=base, check=True)
        (base / "value.txt").write_text("good\n")
        subprocess.run(["git", "add", "value.txt"], cwd=base, check=True)
        (base / "specs").mkdir()   # a submodule not checked out, as in every lab and CI
        subprocess.run(["git", "update-index", "--add", "--cacheinfo", f"160000,{'0' * 39}1,specs"], cwd=base, check=True)
        assert tracked(base) == ["value.txt"], "a submodule not checked out is copied"
        link = Path(directory) / "link"
        link_tree(base, link, tracked(base))
        commands = {"watch": ["grep", "-q", "good", "value.txt"]}
        assert not any(red for _, red, _, _ in judge(link, [], commands, False)), "an unmutated tree is red"
        assert any(red for _, red, _, _ in judge(link, [("value.txt", "good", "bad")], commands, False)), "a caught mutant reads as missed"
        assert (base / "value.txt").read_text() == "good\n", "the original was written through its hard link"
        again = Path(directory) / "again"
        link_tree(base, again, ["value.txt"])
        assert not any(red for _, red, _, _ in judge(again, [("value.txt", "good", "good ok")], commands, False)), "a mutant the gate cannot see reads as caught"
        try:
            apply(again, [("value.txt", "absent", "x")])
        except SystemExit as stale:
            assert "stale mutant" in str(stale)
        else:
            raise AssertionError("a stale edit was applied")
    gates, public = without_service(GATES, MUTANTS)
    assert public and set(gates) == set(GATES) - set(SERVICE_GATES), "a public run lost a gate it can run, or kept one it cannot"
    assert all(set(by) & set(gates) for _, by, _ in public.values()), "a public run keeps a mutant none of its gates can catch"
    for name, (_, _, edits) in mutants.items():   # a pin bump that moves a mutated line fails here, not after merge in the slow set
        for file, old, _ in edits:
            count = (ROOT / file).read_text().count(old)
            assert count == 1, f"stale mutant {name}: {file} holds {count} copies of {old[:60]!r}"
    print("chain_mutants selftest: a caught mutant is red, one the gate cannot see is missed, a stale edit and a write through a link each fail,"
          f" a submodule not checked out is left out, and all {len(mutants)} mutants apply to this tree")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("run", "list", "selftest"))
    parser.add_argument("--set", choices=("fast", "slow", "all"), default="all")
    parser.add_argument("--only")
    parser.add_argument("--matrix", action="store_true")
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--without-service", action="store_true", help="leave out, by name, what needs the private setup service's source")
    arguments = parser.parse_args()
    sys.path.insert(0, str(ROOT / "tools"))
    import fingerprint_data
    fingerprint_data.ensure()   # the mutated copies carry the package's generated files
    commands, mutants = without_service(GATES, MUTANTS) if arguments.without_service else (GATES, MUTANTS)
    if arguments.command == "selftest":
        return selftest(mutants)
    if arguments.command == "list":
        for name, (mistake, by, _) in MUTANTS.items():
            print(f"{name:26} {'fast' if is_fast(MUTANTS[name]) else 'slow'} {','.join(by):10} {mistake}")
        return 0
    return run(arguments, commands, mutants)


if __name__ == "__main__":
    sys.exit(main())
