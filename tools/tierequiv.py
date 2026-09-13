#!/usr/bin/env python3
"""tierequiv — the emulator/host tier's named gaps, checked against source.

    python3 tools/tierequiv.py check

LAB-18/LAB-19/LAB-20 state, as properties this project holds itself to, what
the host/QEMU tier does and does not prove about real hardware. Every check
below is INVERTED from the usual sense: a PASS means the named gap is still
present, exactly as `~/research/tool-suite-hang-audit.md` (2026-09-12) found
it. That is deliberate — the danger these entries name is a gap silently
closing (or silently widening) with nobody noticing either way, not the gap
itself being a defect. A FAIL here means the underlying source changed
shape; re-read the requirement it traces before deciding whether that is
good news (the gap closed - update the entry) or a regression.

Every check reads source/config only - no lab, no build, no boot. The two
checks that need a real run (issue #490's skip-invisibility, the live
espsim exit-code gap) are `plugin/test/test_tier_equiv.py` instead.

Exit status: 0 every gap confirmed present, 1 at least one check's
expectation no longer holds, 2 a file this check reads is missing.
"""
import argparse
import ast
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def _read(relpath, name, results):
    """The text of relpath, or None after recording a CANNOT-CHECK row for
    every check whose source file itself has gone missing."""
    p = ROOT / relpath
    if p.exists():
        return p.read_text()
    results.append((name, None, f"{relpath} not found"))
    return None


def _func_node(text, name):
    """The ast node for one top-level `def name(...):`."""
    tree = ast.parse(text)
    for node in ast.walk(tree):
        if isinstance(node, ast.FunctionDef) and node.name == name:
            return node
    return None


def _func_body(text, name):
    """The source text of one top-level `def name(...):`, via ast rather than
    a line-anchored regex - a signature wrapped across lines should not read
    as the function disappearing."""
    node = _func_node(text, name)
    return ast.get_source_segment(text, node) if node else None


# @req LAB-19
# The whole QEMU/host tier boots esp32c3 (or, for a plain host build,
# nothing) - neither target this project's automated tiers ever run on
# carries PSRAM. A nonzero value here is a capability gain for the tier,
# not a routine edit; see requirements/LAB-19.md.
def check_no_psram(results):
    name = "psram_bytes stays 0 (esp32c3, esp32)"
    text = _read("plugin/targets.json", name, results)
    if text is None:
        return
    targets = json.loads(text).get("targets", {})
    missing = [t for t in ("esp32c3", "esp32") if t not in targets]
    if missing:
        return results.append((name, None, f"target(s) gone from targets.json: {missing}"))
    bad = {t: targets[t]["psram_bytes"] for t in ("esp32c3", "esp32")
           if targets[t].get("psram_bytes") != 0}
    results.append((name, not bad, f"nonzero now: {bad}" if bad else None))


# @req LAB-19
# PR #527 restored PLUG_LINK=openeth after it silently broke for an unknown
# number of weeks (issue #530): nothing in CI ever compiles it, so a green
# CI run proves nothing about the emulator's only network link.
def check_ci_never_builds_openeth(results):
    workflows = sorted((ROOT / ".github" / "workflows").glob("*.yml"))
    hits = [w.name for w in workflows if "PLUG_LINK" in w.read_text()]
    results.append(("no CI workflow builds PLUG_LINK=openeth (#530)", not hits,
                     f"found in: {hits}" if hits else None))


# @req LAB-19
# android/mkapk.py's own docstring lists what it substitutes for a real
# phone: ssdp, tcp, wol, and (outside --selftest) https. It never mentions
# fake_cap_ws.c, so no Android build can exercise a real WebSocket
# handshake, TLS, or pairing (~/research/android-tv-remote-verify.md).
def check_android_never_swaps_cap_ws(results):
    name = "mkapk.py never swaps fake_cap_ws.c"
    text = _read("android/mkapk.py", name, results)
    if text is None:
        return
    hit = "cap_ws" in text
    results.append((name, not hit, "a cap_ws reference now exists in mkapk.py" if hit else None))


# @req LAB-18
# test_qemu.py's sh() captures every build's output and only bounds it with
# a 2400s timeout - a normal build and a wedged one look identical until
# either the summary line or the timeout (tool-suite-hang-audit.md §4.2).
def check_test_qemu_build_ceiling(results):
    name = "test_qemu.py sh() stays capture_output=True, timeout=2400"
    text = _read("plugin/test/test_qemu.py", name, results)
    if text is None:
        return
    node = _func_node(text, "sh")
    body = _func_body(text, "sh")
    default_2400 = (bool(node) and node.args.defaults
                     and ast.literal_eval(node.args.defaults[-1]) == 2400)
    ok = bool(body) and "capture_output=True" in body and default_2400
    results.append((name, ok, None if ok else "sh()'s signature or capture shape changed - re-read LAB-18"))


# @req LAB-18
# tiny-template.yml's shared pylib/lvgl cache (C=/shared) gates purely on
# ".ready" existing, with no version or content check against what the
# template installs - a fix landed in git can be invisible on an
# already-warmed node (issue #536).
def check_tinycache_gate_has_no_version(results):
    name = "tiny-template.yml's C=/shared cache gate stays version-less"
    text = _read("k8s/esp32-lab/tiny-template.yml", name, results)
    if text is None:
        return
    m = re.search(r'C=/shared.*?(?=\n\s*C=/\w|\Z)', text, re.S)
    block = m.group(0) if m else ""
    bare_gate = '[ -f "$C/.ready" ]' in block
    bare_write = re.search(r'date -u [^\n]*> "\$C/\.ready"', block) is not None
    versioned = 'grep -qx' in block and '.ready' in block
    ok = bare_gate and bare_write and not versioned
    results.append((name, ok, None if ok else "the shared cache's .ready gate changed shape - re-read LAB-18/#536"))


# @req LAB-20
# cmd_send prints text but never calls sys.exit(); the process exits 0
# whether the firmware replied, replied @@ERR, or never replied at all
# (tool-suite-hang-audit.md §3.2).
def check_espsim_send_has_no_exit_branch(results):
    name = "espsim.py cmd_send() defines no exit-code branch"
    text = _read("panel/tools/espsim.py", name, results)
    if text is None:
        return
    body = _func_body(text, "cmd_send")
    if body is None:
        return results.append((name, None, "cmd_send() not found"))
    ok = "sys.exit" not in body
    results.append((name, ok, None if ok else "cmd_send() now calls sys.exit() - re-read LAB-20"))


CHECKS = [
    check_no_psram,
    check_ci_never_builds_openeth,
    check_android_never_swaps_cap_ws,
    check_test_qemu_build_ceiling,
    check_tinycache_gate_has_no_version,
    check_espsim_send_has_no_exit_branch,
]


def cmd_check(_a):
    results = []
    for fn in CHECKS:
        fn(results)
    missing = failed = 0
    for name, ok, detail in results:
        if ok is None:
            missing += 1
            print(f"tierequiv: CANNOT CHECK  {name}" + (f" ({detail})" if detail else ""))
        elif ok:
            print(f"tierequiv: gap confirmed  {name}")
        else:
            failed += 1
            print(f"tierequiv: CHANGED        {name}" + (f" ({detail})" if detail else ""))
    if missing:
        return 2
    return 1 if failed else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("check").set_defaults(fn=cmd_check)
    a = ap.parse_args(argv)
    if not getattr(a, "fn", None):
        a.fn = cmd_check
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
