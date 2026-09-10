"""Shared setup for plugin/host/render/test_*_anim.py: build (or reuse)
tier 2's real-LVGL `render` binary for `clock-faces` the ordinary way, so
these tests never drift from what `harness.py render` itself links.
Factored out once a second `test_*_anim.py` file needed the identical
eight lines (test_arc_anim.py's own precedent for pulling out shared code
once a second caller exists, applied to itself)."""
import subprocess
import sys


def clock_faces_render_binary(root, size):
    """`root` is the repo root, `size` a "WxH" string. Exits the process
    (matching every other setup failure in these test files) if the build
    fails or the expected binary is missing."""
    r = subprocess.run([sys.executable, str(root / "plugin" / "host" / "harness.py"),
                        "render", "clock-faces", "--size", size, "--no-tree"],
                       cwd=root, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"harness.py render clock-faces: {r.returncode}\n{r.stdout}\n{r.stderr}")

    exe = root / "plugin" / "host" / "build" / "t2" / "t2-clock-faces" / "render"
    if not exe.exists():
        sys.exit(f"expected binary not found: {exe}")
    return exe
