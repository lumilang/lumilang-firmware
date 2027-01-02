#!/usr/bin/env python3
"""idfcheck — is this the toolchain the tree says it is?

tools/idf-image.yml names the ESP-IDF image the firmware builds with, by digest, and the ESP-IDF and mbedTLS commits in it.
A tag can be republished under the same name, and then a build comes out of another compiler with nothing said; this reads
the commits from the image it runs in and fails when they differ, or when tools/http_client_log.h names other functions than its HTTP client has. An image built on the recorded one passes too.

    idfcheck check      compare this environment's toolchain against the record
    idfcheck show       print the record
    idfcheck record     re-derive and rewrite it, after a deliberate upgrade

Exit status: 0 they agree, 1 they do not, 2 the question could not be asked (no ESP-IDF here, no record).
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RECORD = ROOT / "tools" / "idf-image.yml"
CLIENT_LOG = ROOT / "tools" / "http_client_log.h"

# The fields `record` rewrites; the image reference is written by hand.
DERIVED = ("idf_describe", "idf_commit",
           "mbedtls_describe", "mbedtls_commit", "mbedtls_version")

# What `check` actually compares. The describes are for humans; a commit is the
# identity. mbedtls_version alone would pass a 3.6.7 that is fourteen commits
# from a different 3.6.7, which is precisely the drift being looked for.
COMPARED = ("idf_commit", "mbedtls_commit")

# A reference by digest; a tag is refused.
DIGEST_RE = re.compile(r"^[A-Za-z0-9._/-]+@sha256:[0-9a-f]{64}$")


def read_record():
    """The record as {key: value}."""
    if not RECORD.exists():
        die(2, f"no record at {RECORD.relative_to(ROOT)}")
    out = {}
    key = None
    for line in RECORD.read_text().splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        m = re.match(r"^([a-z0-9_]+):\s*(.*)$", line)
        if m:
            key, val = m.group(1), m.group(2).strip()
            out[key] = val
        elif key and line.startswith(" "):
            out[key] += " " + line.strip()      # a folded continuation line
    return out


def die(code, msg):
    print(f"idfcheck: {msg}", file=sys.stderr)
    sys.exit(code)


def run(args, cwd=None):
    """A command's stdout, or None if it could not be run at all. Missing tools
    are an outcome here, not a crash: this runs in a tinylab, a full lab, the
    runner and the orchestrator pod, and they do not carry the same binaries."""
    try:
        p = subprocess.run(args, cwd=cwd, capture_output=True, text=True)
    except (OSError, ValueError):
        return None
    return p.stdout.strip() if p.returncode == 0 else None


def idf_path():
    p = os.environ.get("IDF_PATH") or "/opt/esp/idf"
    return Path(p) if Path(p).is_dir() else None


def head_of(tree):
    """The checked-out commit of a source tree, asked of the VCS if it is here
    and read off the ref file if it is not — an image can ship the metadata
    without shipping the program that reads it."""
    if shutil.which("git"):
        sha = run(["git", "-C", str(tree), "rev-parse", "HEAD"])
        if sha:
            return sha
    marker = tree / ".git"
    try:
        if marker.is_file():                     # a submodule's pointer file
            rel = marker.read_text().split("gitdir:", 1)[1].strip()
            marker = (tree / rel).resolve()
        head = (marker / "HEAD").read_text().strip()
    except (OSError, IndexError):
        return None
    if head.startswith("ref:"):
        ref = head.split(None, 1)[1]
        try:
            return (marker / ref).read_text().strip()
        except OSError:
            for line in (marker / "packed-refs").read_text().splitlines():
                if line.endswith(" " + ref):
                    return line.split()[0]
            return None
    return head


def describe(tree):
    if not shutil.which("git"):
        return None
    return run(["git", "-C", str(tree), "describe", "--tags", "--always"])


def mbedtls_version(tree):
    """3.6.7, straight out of the header the library compiles against. This is
    the one fact that survives an image with no VCS metadata at all, which is
    why it is recorded next to the commit rather than instead of it."""
    hdr = tree / "include" / "mbedtls" / "build_info.h"
    try:
        text = hdr.read_text()
    except OSError:
        return None
    m = re.search(r'#define\s+MBEDTLS_VERSION_STRING\s+"([0-9.]+)"', text)
    return m.group(1) if m else None


def derive():
    """What the image this process is running in actually contains."""
    idf = idf_path()
    if idf is None:
        die(2, "no ESP-IDF here — $IDF_PATH is unset and /opt/esp/idf is not a "
               "directory. Run this in a lab, a tinylab or the CI runner.")
    mbed = idf / "components" / "mbedtls" / "mbedtls"
    found = {
        "idf_describe": describe(idf),
        "idf_commit": head_of(idf),
        "mbedtls_describe": describe(mbed),
        "mbedtls_commit": head_of(mbed),
        "mbedtls_version": mbedtls_version(mbed),
    }
    if not found["idf_commit"] or not found["mbedtls_commit"]:
        die(2, f"found ESP-IDF at {idf} but could not read the commit of it or "
               "of its mbedtls submodule — this image carries no VCS metadata, "
               "so it cannot be identified. Say so rather than passing.")
    return found


def link_functions(client, header):
    """Why tools/http_client_log.h no longer names the functions in which ESP-IDF's HTTP client takes up a link; None when it does. @req SEC-60"""
    bodies = re.split(r"^(?=[a-z][^;{]*\)\n\{)", client, flags=re.M)
    takes = {re.search(r"(\w+)\(", body)[1] for body in bodies
             for call in re.findall(r"ESP_LOG[EWI]\((.*?)\);", body, re.S) if re.search(r",\s*(url|client->location)\b", call)}
    known = set(re.findall(r'HTTP_CLIENT_IN\("(\w+)"\)', header))
    return None if takes == known else f"ESP-IDF's HTTP client takes up links in {sorted(takes)}, tools/http_client_log.h knows {sorted(known)}"


def cmd_check(_args):
    want = read_record()
    if not DIGEST_RE.match(want.get("image_ref", "")):
        die(1, f"image_ref is '{want.get('image_ref')}', a name and not a digest; record the digest")
    found = derive()
    bad = [k for k in COMPARED if want.get(k) != found.get(k)]
    if not bad:
        # An image without the VCS program still identifies itself, by commit
        # rather than by tag: the describes are the readable name, not the
        # evidence, and a check that printed "None" would look broken when it
        # had in fact just answered.
        print(f"idfcheck: {want.get('image_ref')} is the recorded one — "
              f"ESP-IDF {found['idf_describe'] or found['idf_commit'][:12]}, "
              f"mbedTLS {found['mbedtls_describe'] or found['mbedtls_commit'][:12]}")
        wrong = link_functions((idf_path() / "components/esp_http_client/esp_http_client.c").read_text(), CLIENT_LOG.read_text())
        if wrong:
            print(f"idfcheck: {wrong}", file=sys.stderr)
        return 1 if wrong else 0
    print("idfcheck: the toolchain is NOT the one this tree records.\n",
          file=sys.stderr)
    for k in DERIVED:
        mark = "  <-- differs" if k in bad else ""
        print(f"  {k:<18} recorded {want.get(k, '(absent)')}", file=sys.stderr)
        print(f"  {'':<18} found    {found.get(k, '(unreadable)')}{mark}",
              file=sys.stderr)
    print(f"\n  {want.get('image_ref')} names a different image from the one "
          f"this pod runs:\n  the tag was republished, this pod predates a "
          f"deliberate bump, or the node\n  pulled its own copy. None is an "
          f"error by itself.\n  What is an error is building the fleet out of "
          f"both and saying nothing.\n\n"
          f"  If the move was deliberate: 'python3 tools/idfcheck.py record' "
          f"and commit\n  the result with whatever the new toolchain changed. "
          f"If it was not, that is\n  the bug — the tag was republished under "
          f"a running cluster.", file=sys.stderr)
    return 1


def cmd_show(_args):
    want = read_record()
    for k, v in want.items():
        print(f"{k:<28} {v}")
    return 0


def cmd_record(_args):
    found = derive()
    text = RECORD.read_text()
    for k in DERIVED:
        if found[k] is None:
            # Only the commits are guaranteed readable. Overwriting a good
            # recorded describe with "None" because this particular image ships
            # no VCS program would lose a fact to record a non-fact.
            print(f"idfcheck: {k} is not readable in this image — left as it "
                  f"was", file=sys.stderr)
            continue
        text = re.sub(rf"^{k}:.*$", f"{k}: {found[k]}", text,
                      count=1, flags=re.M)
    text = re.sub(r"^observed_on:.*$", f"observed_on: {date.today()}", text,
                  count=1, flags=re.M)
    RECORD.write_text(text)
    print(f"idfcheck: {RECORD.relative_to(ROOT)} now records "
          f"ESP-IDF {found['idf_describe'] or found['idf_commit'][:12]}, "
          f"mbedTLS {found['mbedtls_describe'] or found['mbedtls_commit'][:12]}")
    print("idfcheck: image_ref and image_tag were left alone: write the new image's digest by hand.")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = {"check": cmd_check, "show": cmd_show, "record": cmd_record}
    parser.add_argument("command", nargs="?", default="check", choices=commands)
    sys.exit(commands[parser.parse_args().command](None))


if __name__ == "__main__":
    main()
