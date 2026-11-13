"""Shared setup for plugin/host/render/test_*_anim.py: build (or reuse)
tier 2's real-LVGL `render` binary for `clock-faces` the ordinary way, so
these tests never drift from what `harness.py render` itself links.
Factored out once a second `test_*_anim.py` file needed the identical
eight lines (test_arc_anim.py's own precedent for pulling out shared code
once a second caller exists, applied to itself). The `--raw` framebuffer
helpers moved here the same way, when a third test needed them."""
import json
import os
import re
import struct
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent.parent


def render_binary(root, plugin, size, twice=False):
    """`root` is the repo root, `plugin` the id `harness.py render` builds
    tier 2 for, `size` a "WxH" string, `twice` the -2x build (`--density 2`,
    LUMILANG_DENSITY). Exits the process (matching every other setup failure in
    these test files) if the build fails or the expected binary is missing."""
    r = subprocess.run([sys.executable, str(root / "plugin" / "host" / "harness.py"),
                        "render", plugin, "--size", size, "--no-tree"] + (["--density", "2"] if twice else []),
                       cwd=root, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"harness.py render {plugin}: {r.returncode}\n{r.stdout}\n{r.stderr}")

    sys.path.insert(0, str(root / "plugin" / "host"))
    import harness   # its records_parts(): LUMILANG_RECORDS=1 builds under a name of its own
    name, _ = harness.records_parts(f"t2-{plugin}{'-2x' if twice else ''}")
    exe = root / "plugin" / "host" / "build" / "t2" / name / "render"
    if not exe.exists():
        sys.exit(f"expected binary not found: {exe}")
    return exe


def clock_faces_render_binary(root, size):
    """Every existing caller's own shorthand for `render_binary(root,
    "clock-faces", size)`, kept so none of them had to change when a second
    plugin (test_flow_lifecycle.py's "calculator") needed this too."""
    return render_binary(root, "clock-faces", size)


def read_rgb(path, w, h):
    """The w*h*3 RGB888 bytes `--raw` wrote - plain file I/O, no PNG decoder
    (a tinylab's python3 has no PIL)."""
    data = path.read_bytes()
    expect = w * h * 3
    if len(data) != expect:
        sys.exit(f"{path}: {len(data)} bytes, expected {expect}")
    return data


def render_raw(exe, tmp, name, doc, w, h, args, log=None):
    """One `render --raw` of `doc` at w x h with `args` appended; the frame (stdout appended to `log`)."""
    prefix = Path(tmp) / name
    cmd = [str(exe), "--size", f"{w}x{h}", "--doc", str(doc)] + list(args) \
        + ["--raw", str(prefix), "--no-tree"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"render --raw ({name}): exit {r.returncode}\n{r.stdout}\n{r.stderr}")
    if log is not None:
        log.append(r.stdout)
    return read_rgb(Path(f"{prefix}-{w}x{h}.rgb"), w, h)


def differing_pixels(a, b, w, h):
    """(x,y) set where two same-size RGB888 buffers disagree."""
    out = set()
    for y in range(h):
        row = y * w * 3
        for x in range(w):
            o = row + x * 3
            if a[o:o + 3] != b[o:o + 3]:
                out.add((x, y))
    return out


def png_rgb(path, w, h):
    """The RGB888 rows of png_write.c's own PNG: 8-bit RGB, filter 0 on every row."""
    data, idat, pos = path.read_bytes(), b"", 8
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        if kind == b"IDAT":
            idat += data[pos + 8:pos + 8 + n]
        pos += 12 + n
    raw, row = zlib.decompress(idat), w * 3 + 1
    assert all(raw[y * row] == 0 for y in range(h)), "png_write.c changed its filter"
    return b"".join(raw[y * row + 1:(y + 1) * row] for y in range(h))


def render_at(exe, doc, w, h, args, theme="hearth-dark"):
    """One `render` of `doc` at w x h and 150 dpi in `theme`; its output, or the process exits on a failed render."""
    r = subprocess.run([str(exe), "--size", f"{w}x{h}", "--dpi", "150", "--doc", str(doc), "--no-tree"] + list(args),
                       capture_output=True, text=True, env={**os.environ, "LUMILANG_THEME": theme})
    if r.returncode:
        sys.exit(f"render: exit {r.returncode}\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
    return r


def patch_step(exe, doc, w, h, was, now, tmp, tag, theme="hearth-dark"):
    """A patch from state `was` to `now`: its phases (with `--inval`'s stale count), the area its refreshes
    invalidated, and whether the patched glass equals `now` built fresh. @req UI-92"""
    sa, sb = json.dumps(was), json.dumps(now)
    r = render_at(exe, doc, w, h, ["--partial", "--state", sa, "--again-state", sb, "--phases", "2", "--inval"], theme)
    ph = json.loads(re.search(r"^@@PHASES (\{.*\})$", r.stdout, re.M).group(1))
    area = sum(json.loads(m)["area_px"] for m in re.findall(r"^@@INV (\{.*\})$", r.stderr, re.M) if '"phase":2' in m)
    render_at(exe, doc, w, h, ["--partial", "--state", sa, "--again-state", sb, "--ticks", "60", "--raw", f"{tmp}/p{tag}"], theme)
    render_at(exe, doc, w, h, ["--partial", "--state", sb, "--ticks", "60", "--raw", f"{tmp}/f{tag}"], theme)
    same = read_rgb(Path(f"{tmp}/p{tag}-{w}x{h}.rgb"), w, h) == read_rgb(Path(f"{tmp}/f{tag}-{w}x{h}.rgb"), w, h)
    return ph, area, same


def step_verdict(label, ph, area, same, narrow=True):
    """One patch's line: 0 when the full redraw found nothing stale, patched equals fresh, and it stayed `narrow`."""
    ok = ph.get("stale_px") == 0 and same and narrow
    print(f"{'ok  ' if ok else 'FAIL'} {label}: {area} px invalidated, stale {ph.get('stale_px')}, "
          f"patched {'=' if same else '!='} fresh")
    return 0 if ok else 1


def verdicts(steps, fails):
    """The summary line, and the exit status it means."""
    print(f"{steps} step(s), {fails} failure(s)")
    return 1 if fails else 0
