#!/usr/bin/env python3
"""ci_par - run commands, side by side or one after another, and print each one's result whole, in the order given. @req CI-12

    python3 tools/ci_par.py [-j N] [--timeout SECONDS] "[NAME :: ]COMMAND"...
    python3 tools/ci_par.py selftest

Each COMMAND runs under `bash -e`, its output and errors captured together; N at a time (default 4); with
no NAME it is its own. Every command runs whatever an earlier one did, so `-j 1` is the loop over a list of
tests (CI-49). A command still running after --timeout seconds is stopped with everything it started. In
argument order, each as soon as it and those before it end: `PASS NAME (12s)` alone, or `FAIL NAME (12s)`
and everything it printed; then one `::error::` line naming each that failed, and exit 1. Side by side
(N above 1) only for commands that read shared inputs and write nowhere another one reads.
"""
import argparse
import os
import signal
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor


def one(entry, timeout=None):
    name, command = entry.split(" :: ", 1) if " :: " in entry else (entry, entry)
    start = time.monotonic()
    # Its own process group only under a timeout, so that a stop reaches what it started; else the step's signals do.
    process = subprocess.Popen(["bash", "-e", "-c", command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               text=True, start_new_session=timeout is not None)
    try:
        out = process.communicate(timeout=timeout)[0]
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        out = process.communicate()[0] + f"stopped: still running after {timeout:g} s\n"
    return name, process.returncode, time.monotonic() - start, out


def run(entries, jobs, timeout=None):
    red = []
    with ThreadPoolExecutor(jobs) as pool:
        # Printed as they end: a step stopped by its own timeout still shows what ran before.
        for name, code, seconds, out in pool.map(lambda entry: one(entry, timeout), entries):
            print(f"{'PASS' if code == 0 else 'FAIL'} {name} ({seconds:.0f}s)", flush=True)
            if code:
                red.append(name)
                print("\n".join("    " + line for line in out.rstrip().splitlines()), flush=True)
    if red:
        print(f"::error::{len(red)} of {len(entries)} failed: {', '.join(red)}")
    return 1 if red else 0


def quiet(*arguments):
    """run(*arguments)'s exit status and what it printed."""
    import contextlib
    import io
    buffer = io.StringIO()
    with contextlib.redirect_stdout(buffer):
        code = run(*arguments)
    return code, buffer.getvalue()


def side_by_side_case():
    code, text = quiet(["slow :: sleep 1; echo slow-out", "bad :: echo bad-out; exit 3", "good :: echo hidden"], 3)
    lines = text.splitlines()
    return (code == 1 and lines[0].startswith("PASS slow") and lines[1].startswith("FAIL bad") and "    bad-out" in lines
            and "hidden" not in text and "slow-out" not in text)


def one_after_another_case():
    import tempfile
    with tempfile.TemporaryDirectory(prefix="ci-par-") as scratch:
        mark = os.path.join(scratch, "later")
        code, text = quiet(["first :: exit 1", f"later :: touch {mark}", "last :: echo err >&2; false"], 1)
        return (code == 1 and os.path.exists(mark) and text.splitlines()[-1] == "::error::2 of 3 failed: first, last"
                and "    err" in text)


def streamed_case():
    import io

    class Stamped(io.StringIO):
        def write(self, text):
            self.stamps = getattr(self, "stamps", []) + [(time.monotonic(), text)]
            return super().write(text)
    import contextlib
    buffer = Stamped()
    with contextlib.redirect_stdout(buffer):
        code = run(["exit 2", "sleep 3"], 1)
    first = next((stamp for stamp, text in buffer.stamps if text.startswith("FAIL exit 2")), None)
    ended = next((stamp for stamp, text in buffer.stamps if "sleep 3" in text and not text.startswith("FAIL")), None)
    return (code == 1 and first is not None and ended is not None and first < ended   # an order, not a deadline: load-proof
            and buffer.getvalue().splitlines()[-1] == "::error::1 of 2 failed: exit 2")


def timeout_case():
    start = time.monotonic()
    code, text = quiet(["hangs :: sleep 600 & wait", "after :: true"], 1, 0.5)
    return (code == 1 and time.monotonic() - start < 300 and "stopped: still running after 0.5 s" in text
            and "PASS after" in text and text.splitlines()[-1] == "::error::1 of 2 failed: hangs")


def selftest():
    cases = {"side by side, in argument order: a pass alone, a fail with its output": side_by_side_case,
             "one after another, a red first command runs the later ones and the end names each red one": one_after_another_case,
             "an unnamed command is named by itself, and printed before the next one ends": streamed_case,
             "a command past --timeout is stopped with what it started, named, and the next one runs": timeout_case}
    failures = [name for name, case in cases.items() if not case()]
    print("ci_par selftest:", "FAILED: " + "; ".join(failures) if failures else "ok")
    return 1 if failures else 0


def main():
    if sys.argv[1:] == ["selftest"]:
        return selftest()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-j", dest="jobs", type=int, default=4, help="commands at a time (default 4)")
    parser.add_argument("--timeout", type=float, help="seconds before a command is stopped")
    parser.add_argument("entries", nargs="+", metavar="[NAME :: ]COMMAND")
    arguments = parser.parse_args()
    return run(arguments.entries, arguments.jobs, arguments.timeout)


if __name__ == "__main__":
    sys.exit(main())
