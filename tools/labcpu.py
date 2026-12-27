#!/usr/bin/env python3
"""labcpu - the CPU this lab has used today, and a warning past the daily budget.

    python3 tools/labcpu.py record     append the pod's cgroup CPU counter to the log (the lab's start script, every 5 min)
    python3 tools/labcpu.py today      core-hours used today (UTC), one number
    python3 tools/labcpu.py warn       one warning line when today is past the budget, else nothing; always exit 0
    python3 tools/labcpu.py selftest   the sums against fixed logs

The counter (`usage_usec` in /sys/fs/cgroup/cpu.stat) dies with the pod, so the
log lives on the lab's panel claim, which outlives a reap. A sample lower than
the one before is a new pod, counted from zero. The budget is BUDGET_CORE_HOURS,
or LAB_CPU_BUDGET_CORE_HOURS when set; nothing is refused yet. `labctl ls`
shows today's figure per lab; `plugc.py build` warns. cpu_quota() is the CPUs the
cgroup grants, for a tool that sizes its pool (vectorframes, lumilang/fuzz/triage.py).
"""
import argparse
import math
import os
import sys
import time
from pathlib import Path

BUDGET_CORE_HOURS = 8.0
LOG = Path(os.environ.get("LAB_CPU_LOG", "/pvc-panel/cpu-usage.log"))
COUNTER = Path("/sys/fs/cgroup/cpu.stat")


def cpu_quota(cgroup=Path("/sys/fs/cgroup/cpu.max")):
    """The CPUs this container may use: its cgroup quota, else the CPUs it may run on. os.cpu_count() names the node's."""
    try:
        quota, period = cgroup.read_text().split()[:2]
        if quota != "max":
            return max(1, math.ceil(int(quota) / int(period)))
    except (OSError, ValueError):
        pass
    return len(os.sched_getaffinity(0))


def budget():
    try:
        return float(os.environ.get("LAB_CPU_BUDGET_CORE_HOURS", BUDGET_CORE_HOURS))
    except ValueError:
        return BUDGET_CORE_HOURS


def core_hours_since(samples, since):
    """Core-hours between samples `(epoch, usage_usec)` taken at or after `since`; a drop is a new pod from zero."""
    used, previous = 0, None
    for taken, usage in samples:
        if previous is not None and taken >= since:
            used += usage - previous if usage >= previous else usage
        previous = usage
    return used / 3.6e9


def read_samples(log=LOG):
    samples = []
    try:
        lines = log.read_text().splitlines()
    except OSError:
        return samples
    for line in lines:
        fields = line.split()
        if len(fields) == 2 and fields[0].isdigit() and fields[1].isdigit():
            samples.append((int(fields[0]), int(fields[1])))
    return samples


def today(log=LOG, now=None):
    now = time.time() if now is None else now
    return core_hours_since(read_samples(log), now - now % 86400)


def warning(log=LOG, now=None):
    """The warning line when today is past the budget, else None."""
    used, limit = today(log, now), budget()
    if used <= limit:
        return None
    return (f"labcpu: this lab used {used:.1f} core-hours today, past its {limit:g} core-hour budget: "
            f"measure only what the change moves, reuse base figures (python3 tools/labcpu.py today)")


def record(log=LOG):
    usage = next(int(line.split()[1]) for line in COUNTER.read_text().splitlines() if line.startswith("usage_usec "))
    with log.open("a") as stream:
        stream.write(f"{int(time.time())} {usage}\n")


def selftest():
    import tempfile
    day = 86400 * 20000
    cases = (("one pod, two hours of one core", [(day - 60, 0), (day + 300, 3_600_000_000), (day + 600, 7_200_000_000)], 2.0),
             ("yesterday's use is not today's", [(day - 600, 0), (day - 300, 3_600_000_000), (day + 300, 3_600_000_000)], 0.0),
             ("a new pod counts from zero", [(day + 60, 9_000_000_000), (day + 360, 1_800_000_000)], 0.5),
             ("no log is no use", [], 0.0))
    failed = 0
    for name, samples, want in cases:
        got = core_hours_since(samples, day)
        failed += abs(got - want) > 1e-9
        print(f"  {'ok  ' if abs(got - want) <= 1e-9 else 'FAIL'} {name}: {got:.2f} core-h (want {want})")
    with tempfile.TemporaryDirectory() as scratch:
        log = Path(scratch) / "cpu.log"
        log.write_text(f"{day} 0\nbroken line\n{day + 60} {int(9e9 * 3.6)}\n")
        line = warning(log, now=day + 120)
        ok = line is not None and "9.0 core-hours" in line
        failed += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} past the {budget():g} core-hour budget warns, a broken line skipped")
        log.write_text(f"{day} 0\n{day + 60} {int(1e9 * 3.6)}\n")
        ok = warning(log, now=day + 120) is None
        failed += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} under the budget says nothing")
    print(f"labcpu selftest: {'FAILED ' + str(failed) if failed else 'all passed'}")
    return 1 if failed else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=["record", "today", "warn", "selftest"])
    command = parser.parse_args().command
    if command == "selftest":
        return selftest()
    if command == "record":
        record()
    elif command == "today":
        print(f"{today():.2f}")
    else:
        line = warning()
        if line:
            print(line, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
