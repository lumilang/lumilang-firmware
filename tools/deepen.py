"""Ask a depth-1 lab clone for the history a check needs (tools/lab-deepen).

A shallow repository answers "no merge base" and "no such commit" the way a
different repository would; a check that reads that as an answer fails open.
Call this first. It is a no-op on a full clone, and False means "could not get
it", never "there is none".
"""
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def is_shallow(root=ROOT):
    r = subprocess.run(["git", "-C", str(root), "rev-parse", "--is-shallow-repository"],
                       capture_output=True, text=True)
    return r.returncode == 0 and r.stdout.strip() == "true"


def deepen(*args, root=ROOT):
    """`lab-deepen <args>` in root; True when the need is met or the clone is whole."""
    if not is_shallow(root):
        return True
    return subprocess.run([str(ROOT / "tools" / "lab-deepen"), *args], cwd=str(root),
                          capture_output=True, text=True).returncode == 0
