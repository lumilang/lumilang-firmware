#!/usr/bin/env python3
"""labhealth — did today's landed fixes stay landed, and does the class of
bug one of them was ever recur elsewhere it hasn't been checked.

    python3 tools/labhealth.py check       static config + structural check
                                            # @req AGT-5
    python3 tools/labhealth.py check --json
    python3 tools/labhealth.py selftest

WHY THIS EXISTS: 2026-09-16 landed two real fixes to the lab image/seed
pipeline - ccache's `compiler_check` was `mtime` (unstable on this
filesystem, measured 100.5s/0% hits before, 23.9s/100% hits after fixing it
to `content`), and the tinylab seed's `pip install --target` was silently
dropping pyyaml, with `.ready` stamped regardless of whether the install
actually succeeded (fixed with `--ignore-installed` plus gating `.ready` on
a real `import` check).

TWO DIFFERENT KINDS OF CHECK LIVE HERE, on purpose. `check_ccache_config()`
is a narrow regression check for one specific, singular config value - there
is one ccache setup in this repo, no sibling instances to generalize across,
so checking the literal fix stayed applied is the whole of what there is to
check. `check_seed_marker_gating()` is not that: the pyyaml bug's real shape
- a completion marker written regardless of whether the fallible command
before it actually succeeded - is a pattern this repo's seed pipeline uses
FIVE times then (`seed-shared`, `seed-wasi-sdk`, `seed-binaryen`, `seed-wamr`,
`seed-labtools` - the last since retired, 2026-09-17, when gdb/valgrind moved
into the lab image itself), in both `tiny-template.yml` and
`lab-template.yml`, and an
earlier version of this file checked only the one container already known
to have had it - explicitly declining, in its own comment, to look at the
other four. That was the actual bug in this file, caught by a second read
2026-09-16: it named the class and then only checked one instance of it.
`check_seed_marker_gating()` scans every seed-* container in both templates
structurally (does its script reach a completion-marker write via a path
where a fallible command's failure was never gated?), not by string-matching
the one fix already known. Run for real the same day this was fixed: all
four other containers were already correctly gated - a real sweep that found
nothing new, which is the healthy outcome
(`~/research/lumilang-dead-code.md`'s doctrine), not a formality.

WHAT NEITHER CHECK DOES: run a real build or boot a real lab to re-measure
live. Both are the cheap, static half - a `grep`/structural read, not a
rebuild (~100s even when everything's fine). If either check here ever
disagrees with what a real lab shows, that disagreement is the interesting
finding - re-measure by hand
(`~/research/lab-ccache-and-pyyaml-fix-2026-09-16.md`'s method) rather than
trusting either blindly.
"""
import argparse
import json
import re
import sys

CCACHE_FILES = ["k8s/esp32-lab/lab-template.yml", "k8s/esp32-lab/tiny-template.yml"]
SEED_TEMPLATES = ["k8s/esp32-lab/tiny-template.yml", "k8s/esp32-lab/lab-template.yml", "k8s/esp32-lab/seed-shared.frag"]


def _read(path):
    try:
        return open(path).read()
    except OSError:
        return None


def check_ccache_config(files=CCACHE_FILES):
    """compiler_check=content present, and max_size not left at the old
    hand-pinned 2G (a fresh eviction-thrashing regression would reintroduce
    a small fixed value here - this does not assert one exact number back,
    since the PVC size the fix computed it from can legitimately change)."""
    out = []
    for path in files:
        text = _read(path)
        if text is None:
            out.append({"file": path, "status": "unreadable"})
            continue
        has_content_check = "compiler_check=content" in text
        pinned_2g = bool(re.search(r"max_size[=: ]+2G\b", text))
        out.append({
            "file": path,
            "compiler_check_content": has_content_check,
            "max_size_still_pinned_2G": pinned_2g,
            "healthy": has_content_check and not pinned_2g,
        })
    return out


# The marker convention every seed-* init container in this repo actually
# uses, confirmed by reading all five containers in both templates
# 2026-09-16 (not assumed): a file named .ready under whatever directory
# that container calls $C, either written directly or (seed-labtools, since
# retired 2026-09-17) written by an external script the container delegates
# to - EXTERNAL_SCRIPT_RE below still follows that shape if a future
# container reintroduces it. If a future container invents a different
# marker name, this needs extending - a stated limit, not a silent one.
READY_WRITE_RE = re.compile(
    r'(?:>\s*"?\$C/\.ready|echo\s+"\$\w+"\s*>\s*"?\$C/\.ready|'
    r'mv\s+"?\$C/\.ready\.tmp"?\s+"?\$C/\.ready"?)')
EXIT_RE = re.compile(r"exit\s+[01]\b")
EXTERNAL_SCRIPT_RE = re.compile(r"([\w.-]+/[\w.-]+\.sh)\b")


def container_blocks(text):
    """Every '- name: seed-*' init container's own script text, keyed by
    container name. Generic to however many there are or what they are
    called beyond that prefix - this repo's own convention (root CLAUDE.md,
    k8s/esp32-lab/CLAUDE.md) for "built once per node, shared read-only"."""
    blocks = {}
    for m in re.finditer(r"-\s*name:\s*(seed-[\w-]+)\b(.*?)(?=\n\s*-\s*name:\s|\Z)",
                          text, re.DOTALL):
        blocks[m.group(1)] = m.group(2)
    return blocks


def _real_work_start(block):
    """Past the FIRST exit in the block - every one of the five real
    containers opens with a lock-wait loop and an "already have it, exit 0"
    fast-path before doing anything fallible, confirmed by reading all five
    2026-09-16 (not assumed), so the first exit in the text is always that
    success exit, never a real failure gate. Real failure gates - the ones
    that count as evidence of gating below - are what come after. This is a
    real, stated assumption about THIS repo's five containers today, not a
    universal parser: a container whose first exit is itself a real failure
    gate (none of the current five are shaped that way) would need this
    changed, not silently misread.
    """
    m = re.search(r"exit\s+[01]\b[^\n]*", block)
    return m.end() if m else 0


def marker_gating(block, repo_root=".", skip_leading_fastpath_exit=True):
    """Is this container's completion marker reachable without a real
    failure exit having fired first? The pyyaml bug's actual mechanism: a
    fallible command (pip install) whose failure path only logged to
    stderr, with the unconditional marker write reachable regardless.

    A write counts as gated if EITHER (a) a real exit appears between real
    work starting and the write - the shape seed-wasi-sdk/binaryen/wamr all
    use - or (b) the write line itself only executes conditionally (an `&&`
    guard) - the shape the fixed seed-shared now uses. A container with no
    direct marker write in its own text but a reference to an external .sh
    is followed there (the one real case that existed, seed-labtools ->
    labtools-build.sh, retired 2026-09-17 - no current container takes this
    path, but the follow-through stays for the next one that does); its
    gating is reported as a nested result, not assumed either way.
    """
    after = block[_real_work_start(block):] if skip_leading_fastpath_exit else block
    writes = list(READY_WRITE_RE.finditer(after))
    if not writes:
        has_bash_call = bool(re.search(r'bash\s+"?\$\w+"?', after))
        ext = EXTERNAL_SCRIPT_RE.search(after) if has_bash_call else None
        if ext:
            ref = ext.group(1)
            candidate = f"k8s/esp32-lab/{ref}"
            ext_text = _read(f"{repo_root}/{candidate}")
            if ext_text is not None:
                # An external script is not a seed-* container: it has no
                # lock-wait/cache-check preamble to skip past, so its own
                # first exit (if any) is real, not a trivial fast-path -
                # analyze its whole text.
                return {"shape": "delegates_to_external", "external_file": candidate,
                        "external_gating": marker_gating(
                            ext_text, repo_root, skip_leading_fastpath_exit=False)}
            return {"shape": "delegates_to_external_unresolved", "external_ref": ref}
        return {"shape": "no_marker_write_found"}

    last_write = writes[-1]
    line_start = after.rfind("\n", 0, last_write.start()) + 1
    line_end = after.find("\n", last_write.end())
    write_line = after[line_start:line_end if line_end != -1 else None]
    write_is_conditional = write_line.lstrip().startswith("[") or "&&" in write_line

    gated_by_exit = bool(EXIT_RE.search(after[:last_write.start()]))
    healthy = gated_by_exit or write_is_conditional
    return {
        "shape": "healthy" if healthy else "SUSPECT",
        "gated_by_exit": gated_by_exit,
        "gated_by_conditional_write": write_is_conditional,
        "write_line": write_line.strip(),
    }


def check_seed_marker_gating(templates=SEED_TEMPLATES, repo_root="."):
    """Every seed-* container in both templates, checked structurally for
    the pyyaml fix's actual bug shape - not two strings scoped to the one
    container already known to have had it."""
    results = []
    for tpath in templates:
        text = _read(f"{repo_root}/{tpath}")
        if text is None:
            results.append({"file": tpath, "status": "unreadable"})
            continue
        for name, block in container_blocks(text).items():
            results.append({"file": tpath, "container": name,
                            **marker_gating(block, repo_root)})
    return results


def _unhealthy(marker_results):
    def bad(r):
        if r.get("shape") == "SUSPECT":
            return True
        if r.get("shape") == "delegates_to_external":
            return bad(r["external_gating"])
        return False
    return [r for r in marker_results if bad(r)]


def _needs_a_look(marker_results):
    """Not confirmed unhealthy, but not confirmed healthy either - the
    checker's own blind spots (no marker found, an external reference it
    could not resolve), reported honestly rather than folded into either
    verdict."""
    return [r for r in marker_results
            if r.get("shape") in ("no_marker_write_found", "delegates_to_external_unresolved")]


def cmd_check(args):
    ccache = check_ccache_config()
    markers = check_seed_marker_gating()
    unhealthy_markers = _unhealthy(markers)
    all_healthy = all(c["healthy"] for c in ccache) and not unhealthy_markers

    if args.json:
        print(json.dumps({"ccache": ccache, "seed_marker_gating": markers,
                           "all_healthy": all_healthy}, indent=2))
        return 0 if all_healthy else 1

    print("ccache config (compiler_check=content, max_size not stuck at the old 2G pin):")
    for c in ccache:
        print(f"  {c['file']}: {'OK' if c.get('healthy') else 'REGRESSED'}")
    print()
    print("seed-* completion-marker gating (structural, every container in both templates):")
    for r in markers:
        shape = r["shape"]
        if shape == "delegates_to_external":
            inner = r["external_gating"]["shape"]
            print(f"  {r['file']} {r['container']}: delegates to {r['external_file']} "
                  f"({'OK' if inner == 'healthy' else inner})")
        elif shape == "no_marker_write_found":
            print(f"  {r['file']} {r['container']}: no completion-marker write found "
                  f"(not this pattern, or the pattern above didn't match it - worth a look)")
        elif shape == "delegates_to_external_unresolved":
            print(f"  {r['file']} {r['container']}: references an external script "
                  f"({r['external_ref']}) this checker could not locate to follow - "
                  f"worth a look, not a confirmed problem")
        else:
            mark = "OK" if shape == "healthy" else "SUSPECT — unconditional marker write"
            print(f"  {r['file']} {r['container']}: {mark}")
    if not all_healthy:
        print()
        print("REGRESSED/SUSPECT — re-measure for real before assuming which half broke "
              "(see module docstring).")
    return 0 if all_healthy else 1


def cmd_selftest(_args):
    import os
    import tempfile

    # ccache config, unchanged from before
    with tempfile.TemporaryDirectory() as d:
        good = os.path.join(d, "good.yml")
        open(good, "w").write("ccache --set-config=compiler_check=content\nmax_size: 24G\n")
        bad = os.path.join(d, "bad.yml")
        open(bad, "w").write("max_size=2G\n")
        r = check_ccache_config([good, bad])
        assert r[0]["healthy"] is True, r
        assert r[1]["healthy"] is False and r[1]["max_size_still_pinned_2G"], r

    # marker gating: the two real exit-gated shapes, the conditional-write
    # shape, an unguarded (SUSPECT) shape, and external-script delegation -
    # all built from the real containers' actual structure, trimmed.
    exit_gated = """
              if [ -f "$C/.ready" ]; then
                exit 0
              fi
              if ! curl -fsSL "$U" -o "$C/x"; then
                echo "download failed" >&2
                exit 0
              fi
              date -u +%FT%TZ > "$C/.ready"
    """
    r = marker_gating(exit_gated)
    assert r["shape"] == "healthy" and r["gated_by_exit"], r

    conditional_write = """
              if [ -f "$C/.ready" ]; then
                exit 0
              fi
              PIP_OK=""
              if pip install --target "$C/x" pkg 2>/dev/null; then
                PIP_OK=1
              fi
              [ -n "$PIP_OK" ] && date -u +%FT%TZ > "$C/.ready"
    """
    r = marker_gating(conditional_write)
    assert r["shape"] == "healthy" and r["gated_by_conditional_write"], r

    unguarded = """
              if [ -f "$C/.ready" ]; then
                exit 0
              fi
              pip install --target "$C/x" pkg 2>/dev/null || echo "failed" >&2
              date -u +%FT%TZ > "$C/.ready"
    """
    r = marker_gating(unguarded)
    assert r["shape"] == "SUSPECT", r

    delegates = """
              if grep -qs "built" "$C/.ready"; then
                exit 0
              fi
              S=/seed/k8s/esp32-lab/bin/build.sh
              bash "$S" "$C" || echo "did not build" >&2
              exit 0
    """
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(f"{d}/k8s/esp32-lab/bin", exist_ok=True)
        open(f"{d}/k8s/esp32-lab/bin/build.sh", "w").write(
            'set -e\ndo_the_build || exit 1\necho ok > "$C/.ready"\n')
        r = marker_gating(delegates, repo_root=d)
        assert r["shape"] == "delegates_to_external", r
        assert r["external_gating"]["shape"] == "healthy", r

    # container_blocks: two named blocks, each gets only its own text
    two_blocks = """
        - name: seed-a
          command: ["echo", "a"]
        - name: seed-b
          command: ["echo", "b"]
        - name: not-seed
          command: ["echo", "c"]
    """
    blocks = container_blocks(two_blocks)
    assert set(blocks) == {"seed-a", "seed-b"}, blocks
    assert "echo\", \"b" not in blocks["seed-a"], blocks["seed-a"]

    print("labhealth: selftest ok")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check")
    c.add_argument("--json", action="store_true")
    c.set_defaults(fn=cmd_check)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
