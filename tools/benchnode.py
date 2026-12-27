#!/usr/bin/env python3
"""benchnode — a benchmark measures only on the benchmark node.

Labs land on any lab node, and another node's CPU moves callgrind Ir and QEMU figures, so a figure measured on one
node does not compare with a base measured on another. benchset, lvbase and pixelbench call `refuse_off_bench_node`
first: a measuring command in a lab whose LAB_NODE is not LAB_BENCH_NODE exits 2; without LAB_BENCH_NODE no node is refused. Make the
lab with `labctl tiny --node <bench node> NAME`, or pass `--any-node` when every figure the run compares was
measured in this same lab. A store of figures keys on LAB_NODE.

    python3 tools/benchnode.py --help      this text
    python3 tools/benchnode.py             where this process would measure

"""

import os
import sys

ANY_NODE = "--any-node"
BENCH_NODE = ""   # LAB_BENCH_NODE names the node; none set means any node


def bench_node():
    return os.environ.get("LAB_BENCH_NODE") or BENCH_NODE


def refuse_off_bench_node(arguments, measuring, tool):
    """The arguments without `--any-node`; exits 2 when a measuring command would run off the benchmark node."""
    allowed = ANY_NODE in arguments
    kept = [argument for argument in arguments if argument != ANY_NODE]
    command = kept[0] if kept else ""
    node = os.environ.get("LAB_NODE", "")
    if node and bench_node() and node != bench_node() and command in measuring and not allowed:
        print(f"{tool} {command}: refused on lab node {node}; its figures do not compare with bases measured on "
              f"{bench_node()}. Make the lab with --node {bench_node()}, or pass {ANY_NODE} if this lab measured every figure.",
              file=sys.stderr)
        sys.exit(2)
    return kept


def main(arguments):
    if arguments and arguments[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    node = os.environ.get("LAB_NODE") or "unknown (not a lab)"
    print(f"node {node}; benchmark node {bench_node() or 'any'}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
