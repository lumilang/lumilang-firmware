#!/usr/bin/env python3
"""There is one WASI host in this tree, and every browser page uses it.

`tools/websim/wasi.js` re-exports the engine's host (lumilang-engine/web/js,
held by movedcheck.py), which implements the fifteen WASI preview1 calls
`render.wasm` imports. `tools/wasmsim/wasmsim.py check` holds that module
against the native build over every fixture render, and
`tools/websim/test_websim.js` holds this shim against those same native
PNGs - so a screen in a browser is the screen the panel draws. A second
copy of the shim is how that stops being true: the copy drifts, nothing
re-checks it, and both pages still look right.

"The docs site never contains a second renderer" is not mechanically
checkable. This is its enforceable core, and it is the whole check:

  1. exactly one tracked file is named wasi.js, and it is that one;
  2. no other tracked file has its contents, under any name;
  3. docs/vite.config.js still names that path, so the alias the docs site
     imports through has not been quietly repointed or deleted.

(3) is narrower than it sounds and is written down rather than implied: it
proves the config NAMES the path, not that a build resolved it. The other
half of that is real but lives in the build, not here - the alias has no
fallback, so deleting the file fails the build outright, and an installed
package of the same name cannot shadow it (both checked by hand, see
WEB-7).

`git ls-files` comes from vendorcheck, which asks the same shape of
question about third-party source and already refuses rather than guessing
when git cannot answer. A sixth hand-rolled copy of that call was what the
first draft of this file added.

    python3 tools/wasicheck.py check
    python3 tools/wasicheck.py selftest

@req WEB-7
"""
import argparse
import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path

from vendorcheck import ROOT, Unaskable, _git

HOST = "tools/websim/wasi.js"
CONFIG = "docs/vite.config.js"


def findings(root=ROOT):
    """Every reason this tree has more than one WASI host. Empty is a pass."""
    paths = _git(root, "ls-files", "-z")
    if HOST not in paths:
        return [f"{HOST} is not tracked - this check cannot mean anything"]
    host = root / HOST
    want = hashlib.sha256(host.read_bytes()).hexdigest()
    out = [f"a second file named wasi.js: {p}" for p in paths
           if p != HOST and Path(p).name == "wasi.js"]
    for p in paths:
        f = root / p
        if p == HOST or not f.is_file():
            continue
        if f.stat().st_size == host.stat().st_size and \
                hashlib.sha256(f.read_bytes()).hexdigest() == want:
            out.append(f"a copy of {HOST} under another name: {p}")
    if CONFIG in paths and HOST not in (root / CONFIG).read_text():
        out.append(f"{CONFIG} no longer names {HOST}, so the docs site is "
                   "resolving its WASI host somewhere this cannot see")
    return out


def scratch(root, extra):
    """A throwaway tree holding the real shim plus whatever `extra` says."""
    (root / HOST).parent.mkdir(parents=True)
    body = (ROOT / HOST).read_bytes()
    (root / HOST).write_bytes(body)
    (root / CONFIG).parent.mkdir(parents=True, exist_ok=True)
    (root / CONFIG).write_text(f'alias: "{HOST}"\n')
    for name, same in extra.items():
        f = root / name
        f.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(same, str):
            f.write_text(same + "\n")
        else:
            f.write_bytes(body if same else b"a different file entirely\n")
    for args in (["init", "-q"], ["add", "-A"]):
        subprocess.run(["git", "-C", str(root), *args], check=True)


def cmd_selftest(_args):
    """The gate shown able to close before a pass from it is trusted -
    MEASURING.md's rule, and the shape treecheck and researchcheck take."""
    cases = [({}, False), ({"docs/wasi.js": True}, True),
             ({"docs/host.js": True}, True), ({"docs/other.js": False}, False),
             ({CONFIG: "alias deleted"}, True)]
    for extra, want in cases:
        with tempfile.TemporaryDirectory() as d:
            scratch(Path(d), extra)
            if bool(findings(Path(d))) != want:
                sys.exit(f"wasicheck: selftest failed on {extra or 'a clean tree'}")
    print("wasicheck: selftest ok - a copy, a rename, a dropped "
          "alias and a clean tree")


def cmd_check(_args):
    try:
        bad = findings()
    except Unaskable as e:
        sys.exit(f"wasicheck: {e}")
    if bad:
        sys.exit("\n".join([f"wasicheck: {b}" for b in bad]
                           + ["wasicheck: import it, never copy it - this "
                              "file's docstring says what the copy costs"]))
    print(f"wasicheck: ok - {HOST} is the only file here that gives a page the WASI host")


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check").set_defaults(fn=cmd_check)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    args = p.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
