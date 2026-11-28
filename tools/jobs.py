#!/usr/bin/env python3
"""jobs - how many build jobs to start now, from how busy the node is.

    python3 tools/jobs.py             the job count, one number
    python3 tools/jobs.py --explain   the count and the node state it came from
    python3 tools/jobs.py selftest    the steps against fixed node states

Every lab pod reads the node's own /proc/loadavg, so all labs judge the same
load. Busy is the larger of the one-minute load and the tasks running at this
instant (the load lags a minute; the running count does not), and the free
share of the node's cores picks a step from STEPS. The labs' login profile
(k8s/esp32-lab/toolchain-env.frag) sets MAKEFLAGS, IDF_PY_BUILD_JOBS,
CMAKE_BUILD_PARALLEL_LEVEL and HOST_JOBS from it unless the caller set them,
so it is read when each command, and so each build, starts. A running build
keeps the count it started with.
"""
import argparse
import os
import sys

# (least free share of the cores, share of the cores to run); below the last row, FLOOR jobs.
STEPS = ((0.75, 1.0), (0.375, 0.5), (0.1875, 0.25))
FLOOR = 2


def node_state(load_line):
    """(one-minute load, tasks running now, not counting this reader) of a /proc/loadavg line."""
    fields = load_line.split()
    running = int(fields[3].split("/")[0]) - 1
    return float(fields[0]), max(running, 0)


def job_count(load, running, cores):
    """The step for a node with `cores` cores, `load` and `running` busy."""
    free = max(0.0, cores - max(load, running)) / cores
    for least_free, share in STEPS:
        if free >= least_free:
            return max(FLOOR, int(cores * share))
    return FLOOR


def selftest():
    cases = (("0.40 0.50 0.60 1/900 1", 16, 16), ("7.0 7 7 2/900 1", 16, 8), ("4.0 4 4 13/900 1", 16, 4),
             ("12.5 12 12 3/900 1", 16, 4), ("29.0 20 18 40/900 1", 16, 2), ("0.1 0 0 1/50 1", 4, 4),
             ("1.0 1 1 1/50 1", 2, 2))
    failed = 0
    for text, cores, expected in cases:
        got = job_count(*node_state(text), cores)
        ok = got == expected
        failed += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} {cores} cores, loadavg '{text}': {got} jobs (want {expected})")
    print(f"jobs selftest: {'FAILED ' + str(failed) if failed else 'all passed'}")
    return 1 if failed else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=["selftest"])
    parser.add_argument("--explain", action="store_true", help="print the node state behind the count")
    options = parser.parse_args()
    if options.command == "selftest":
        return selftest()
    cores = os.cpu_count() or FLOOR
    with open("/proc/loadavg") as stream:
        load, running = node_state(stream.read())
    count = job_count(load, running, cores)
    print(f"{count} jobs: load {load}, {running} running, {cores} cores" if options.explain else count)
    return 0


if __name__ == "__main__":
    sys.exit(main())
