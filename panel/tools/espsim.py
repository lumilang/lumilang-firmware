#!/usr/bin/env python3
"""
espsim — drive panel/'s own plugin-composed firmware under QEMU, headlessly.

Ported from waveshare-ui/tools/espsim.py (issue #114): that script was proved
and correct for waveshare-ui/, but `SIM_PROJECT`/`lab sim run` pointed at it
by default, so the full lab's documented boot command built and booted the
legacy reference client and never touched panel/'s own plugin-composed
firmware. This is the same QEMU-invocation mechanism - machine type, flash
image, serial pump, the `@@READY` handshake, `tree`/`click`/`shot` - aimed at
what plugc.py actually produces instead of a single fixed project layout.

waveshare-ui/ was deleted on 2026-09-04, so this is the only espsim there is.
What did not come across with the port is therefore not "not yet ported", it
is gone: `net`, `dns`, `fetch`, `origin`, `ssdp`, `payload`, `color` and
`expect-color`, and with them LAB-10 and LAB-11, which are now `next`. Do not
add a verb name here without adding the verb; a driver that accepts a command
it cannot perform is what PLAB-20 is about.

Three channels make this work, same as before:

  * QMP (unix socket)      -> `screendump` grabs the emulated panel as a PNG.
  * console UART (socket)  -> logs out, sim-control commands in.
  * the firmware itself    -> answers TREE with the live LVGL widget tree,
                              through panel/main/ctrl_channel.c.

QEMU has no emulated touch controller, so taps are synthesised by the
firmware's sim_control channel rather than injected at the hardware level.

What is different from the waveshare-ui version: there is no one firmware
project to build. `plugin/plugc.py` composes a *set* of plugins into
panel/main and links one image per set, under panel/sets/esp32c3/<name>/. So
`build` here resolves and builds a set through plugc (which already knows how
to produce a QEMU-ready image: PANEL_SIM=1, sdkconfig.qemu, and a merged
flash_image.bin - see plugc.build()/merge()), and plugc.activate() points
panel/build at whichever set was last built, the same way plugc's own `build`
subcommand does for a person driving it directly (activate()'s own docstring
names this file). Every other command below - start, stop, tree, click, shot
- is unchanged in spirit from the waveshare-ui version: it knows only that a
flash image and a board.h live under panel/.

Set which plugins to compose with `SIM_SET` (space-separated ids) or by
passing ids to `build`/`run`; the default is `launcher` alone, the panel's
home screen and nothing else. `espsim run launcher mqtt-link` composes and
boots the pair.

A detached "pump" process owns the serial socket (QEMU accepts one client),
appending everything to serial.log and forwarding commands written to a FIFO.
Every other subcommand is stateless: it writes a command and waits for the
matching reply to appear in the log.
"""

import argparse
import json
import os
import re
import select
import shutil
import signal
import socket
import shlex
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PANEL = ROOT / "panel"
# SIM_TARGET=<target or board name> builds that class's RAM settings and geometry for QEMU (HW-32, HW-54).
TARGET = os.environ.get("SIM_TARGET", "esp32c3")
if TARGET != "esp32c3":
    os.environ["PANEL_SIM"] = "1"

sys.path.insert(0, str(ROOT / "plugin"))
import plugc  # noqa: E402  (needs sys.path set up first)
TARGET = plugc.target_name(TARGET)   # a per-board name builds its class (HW-54)

RUN = PANEL / ".sim"
QMP_SOCK = RUN / "qmp.sock"
SER_SOCK = RUN / "serial.sock"
SER_LOG = RUN / "serial.log"
QEMU_LOG = RUN / "qemu.log"
FIFO = RUN / "ctrl.fifo"
QEMU_PID = RUN / "qemu.pid"
PUMP_PID = RUN / "pump.pid"
XVFB_PID = RUN / "xvfb.pid"
BRIDGE_PID = RUN / "bridge.pid"
# panel/build is plugc.activate()'s symlink onto whichever set was built
# last (panel/sets/esp32c3/<name>/build) - the same indirection plugc already
# built for exactly this purpose (see plugc.py's activate(), whose docstring
# names tools/espsim.py directly). One flash image is "the currently active
# build" here, same as the waveshare-ui version; building a different set
# re-points the symlink rather than adding a second copy.
FLASH_IMG = PANEL / "build" / "flash_image.bin"
# A whole 4 MB image composed elsewhere (tools/chainload.py image): QEMU writes back into it, so it outlives a restart. @req OTA-11
if os.environ.get("SIM_FLASH"):
    FLASH_IMG = Path(os.environ["SIM_FLASH"]).resolve()

NVS_OFF, NVS_LEN = 0x9000, 0x6000   # panel/partitions.csv


def nvs_wifi():
    """NVS `wifi` from the stopped emulator's flash, as {key: value}."""
    nvs = FLASH_IMG.with_suffix(".nvs")
    nvs.write_bytes(FLASH_IMG.read_bytes()[NVS_OFF:NVS_OFF + NVS_LEN])
    tool = Path(os.environ["IDF_PATH"]) / "components/nvs_flash/nvs_partition_tool/nvs_tool.py"
    out = subprocess.run([sys.executable, str(tool), "-d", "minimal", str(nvs)], check=True, capture_output=True).stdout.decode()
    nvs.unlink()
    return {m[1]: m[2].rstrip("\0") for m in re.finditer(r"^\s*wifi:(\w+) = (.*)$", out, re.M)}


def blank_nvs():
    """Erase NVS in the stopped emulator's flash image: a board fresh off the shelf."""
    img = bytearray(FLASH_IMG.read_bytes())
    img[NVS_OFF:NVS_OFF + NVS_LEN] = b"\xff" * NVS_LEN
    FLASH_IMG.write_bytes(img)


# @req LAB-15
#
# qemu-system-riscv32 is RISC-V; esp32/esp32s3 are Xtensa, a different
# instruction set it cannot execute at all. That is the real, verified
# constraint (not a config knob) that rules out ever booting
# panel/partitions.csv or panel/partitions.esp32-4mb.csv verbatim here —
# panel/partitions.qemu.csv is a third, esp32c3-shaped table instead, so
# something needing a real data partition under `espsim run` (PluginFS,
# issue #412) still has one to target. See panel/PARTITIONS.md.
MACHINE = "esp32c3"
QEMU_BIN = os.environ.get("QEMU_BIN", "qemu-system-riscv32")
DISPLAY_NUM = os.environ.get("SIM_DISPLAY", ":99")

# SIM_DISPLAY=none boots with no X server at all. @req MEA-2
# @req LAB-17
#
# It is still `-display sdl`, on SDL2's `dummy` video driver rather than x11 -
# a backend that refreshes into a buffer nobody reads. Not `-display none`,
# which is the obvious thing and wedges the guest: the panel's flush spins on a
# framebuffer bit only a QEMU display refresh clears, and a QEMU with no
# display backend never refreshes, so the image reaches @@READY and runs
# nothing on its UI loop again. Mechanism, evidence and the commit that caused
# it: requirements/LAB-17.md, issue #505.
#
# Espressif's QEMU offers only `none` and `sdl` (`-display help`) and its SDL2
# carries the dummy driver, so this needs nothing a tinylab does not already
# have - which is the point: espressif/idf carries qemu-system-riscv32 (it is
# on $PATH after export.sh in a full lab, and present but unexported in a tiny
# one) and carries no Xvfb, xdpyinfo or python3-xlib. What headless is for is
# the work that reads the console and never looks at a pixel.
#
# Anything that needs pixels - shot, desktop, frame, the VNC bridge - refuses
# here rather than failing somewhere inside Xlib, and a caller who wants them
# wants a full lab and the default.
HEADLESS = DISPLAY_NUM == "none"

# Appended to a start-up failure when headless: the log will say SDL, and the
# one thing a reader must not reach for about that is `-display none`.
SDL_HINT = ("\nhint: headless needs SDL's dummy video driver (see HEADLESS above).\n"
            "      A full lab is the fallback - not `-display none`, which boots\n"
            "      and then hangs the UI loop (#505).") if HEADLESS else ""

# SIM_QEMU_ARGS appends raw arguments to the QEMU command line, shell-quoted.
# It exists so the profiling skill's QEMU tier does not need a second launcher:
# a gdbstub (`-s -S`), deterministic execution (`-icount shift=3,sleep=off`,
# and NOT shift=0, which wedges the machine - the skill's QEMU tier has the
# transcript) and QEMU's own logging (`-d in_asm -D file`) are all one flag on
# the same boot this file already knows how to build, wait for and pump.
# Everything downstream - the serial socket, the QMP socket, the pidfiles,
# `wait-boot`, `tree`, `send` - keeps working, which is the whole reason to put
# the hook here rather than hand-rolling a qemu-system-riscv32 invocation
# somewhere else and losing all of it. Empty by default; nothing shipped reads
# it.
try:
    QEMU_EXTRA = shlex.split(os.environ.get("SIM_QEMU_ARGS", ""))
except ValueError as e:
    # shlex.split raises on unmatched quoting, and this runs at import, so
    # without this every espsim subcommand - `stop`, `logs`, a rescue - dies
    # with a traceback about a variable the caller may not know is set. Name
    # it and say what to do; the failure is the environment, not espsim.
    sys.exit(f"espsim: SIM_QEMU_ARGS is not a valid shell word list ({e}): "
             f"{os.environ.get('SIM_QEMU_ARGS', '')!r}\n"
             f"        unset it, or fix the quoting.")


def qemu_bin():
    """The emulator binary, found rather than assumed to be exported.

    A full lab's profile sources $IDF_PATH/export.sh, which puts
    qemu-system-riscv32 on PATH; a tinylab carries the same espressif/idf
    image and the same binary and exports neither. Looking under
    IDF_TOOLS_PATH is what export.sh itself does, and it turns "no such file
    or directory: qemu-system-riscv32" - which reads as a missing emulator -
    back into a boot. @req MEA-2"""
    found = shutil.which(QEMU_BIN)
    if found:
        return found
    if os.path.sep in QEMU_BIN:      # an explicit path that does not exist
        return QEMU_BIN
    tools = Path(os.environ.get("IDF_TOOLS_PATH", "/opt/esp")) / "tools"
    hits = sorted(tools.glob(f"*/*/*/bin/{QEMU_BIN}"))
    return str(hits[-1]) if hits else QEMU_BIN


# QEMU's user-mode (SLIRP) network, peered with the OpenCores Ethernet MAC the
# esp32c3 machine already carries. `model=open_eth` is not optional: QEMU
# silently warns and boots without a network if the model does not match a
# device the machine instantiated. SIM_NET=none leaves QEMU's default NIC, and an openeth
# image aborts without one; SIM_NET=user,restrict=on keeps the link and cuts the host off.
NET_MODE = os.environ.get("SIM_NET", "user")

# Margin of desktop left around the emulated panel; a device bezel in the VNC
# view, and the only thing separating a dark UI from the dark desktop.
BEZEL = int(os.environ.get("SIM_BEZEL", "24"))
BEZEL_COLOR = os.environ.get("SIM_BEZEL_COLOR", "#4a515c")


def panel_size():
    """Panel geometry, read from the firmware's own header - one source for
    the Xvfb screen, the bezel and the VNC pointer mapping, same as before.
    Unlike the waveshare-ui version this path never varies with the set: the
    board is panel/main/board.h regardless of which plugins were composed,
    unless SIM_TARGET names a board whose `sim` block overrides it (HW-32)."""
    geo = plugc.target(TARGET).get("sim") or {}
    if "lcd_h_res" in geo:
        return geo["lcd_h_res"], geo["lcd_v_res"]
    try:
        hdr = (PANEL / "main" / "board.h").read_text()
    except OSError:
        return 320, 240

    def value(name, default):
        m = re.search(rf"#define\s+{name}\s+(\d+)", hdr)
        return int(m.group(1)) if m else default

    return value("BOARD_LCD_H_RES", 320), value("BOARD_LCD_V_RES", 240)


# --------------------------------------------------------------------------
# small helpers
# --------------------------------------------------------------------------

def die(msg, code=1):
    print(f"espsim: {msg}", file=sys.stderr)
    sys.exit(code)


def read_pid(path):
    try:
        pid = int(path.read_text().strip())
    except (OSError, ValueError):
        return None
    try:
        os.kill(pid, 0)
    except OSError:
        return None
    return pid


# --------------------------------------------------------------------------
# build — through plugc, not idf.py directly
# --------------------------------------------------------------------------

def sim_ids(a):
    """Which plugins to compose: the ids on the command line, else SIM_SET,
    else the panel's own home screen alone."""
    if getattr(a, "ids", None):
        return list(a.ids)
    env = os.environ.get("SIM_SET", "").split()
    return env or ["launcher"]


def cmd_build(a):
    ids = sim_ids(a)
    try:
        res = plugc.resolve(ids)
        name = a.name or "-".join(sorted(ids)) or "empty"
        setdir, version = plugc.build(res, name, TARGET)
        plugc.activate(TARGET, name)
    except plugc.Refused as e:
        die(f"refused: {e}")
    print(f"espsim: built {name} ({' '.join(ids) or '(no plugins)'}) "
          f"{version} -> {FLASH_IMG}")


# --------------------------------------------------------------------------
# lifecycle
# --------------------------------------------------------------------------

def ensure_xvfb(a=None):
    """QEMU must have a display backend that ticks - the panel driver
    busy-waits on the framebuffer's UPDATE_STATUS bit, which QEMU only clears
    during a display refresh. Espressif's QEMU build offers only `none` and
    `sdl`, so a headless X server stands in for a monitor.

    SIM_DISPLAY=none keeps the backend and drops the X server instead, by
    running SDL's dummy video driver; it is the refresh that the guest needs,
    not the window. See HEADLESS at the top."""
    if HEADLESS:
        return
    w, h = panel_size()
    want = f"{w + 2 * BEZEL}x{h + 2 * BEZEL}"

    live = _screen_geometry()
    if live == want:
        return
    if live is not None:
        _kill(XVFB_PID)
        subprocess.run(["pkill", "-f", f"Xvfb {DISPLAY_NUM}"], capture_output=True)
        time.sleep(0.5)

    proc = subprocess.Popen(
        ["Xvfb", DISPLAY_NUM, "-screen", "0", f"{want}x24", "-nolisten", "tcp"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        stdin=subprocess.DEVNULL, start_new_session=True)
    XVFB_PID.write_text(str(proc.pid))
    for _ in range(100):
        if subprocess.run(["xdpyinfo", "-display", DISPLAY_NUM],
                          capture_output=True).returncode == 0:
            subprocess.run(["xsetroot", "-display", DISPLAY_NUM,
                            "-solid", BEZEL_COLOR], capture_output=True)
            return
        if proc.poll() is not None:
            die("Xvfb failed to start")
        time.sleep(0.05)
    die(f"Xvfb {DISPLAY_NUM} never became ready")


def _qemu_env():
    """Which SDL video driver QEMU gets. Headless is a backend with no display
    rather than no backend at all; see HEADLESS. @req LAB-17"""
    if HEADLESS:
        return dict(os.environ, SDL_VIDEODRIVER="dummy")
    return dict(os.environ, DISPLAY=DISPLAY_NUM, SDL_VIDEODRIVER="x11")


def _screen_geometry():
    r = subprocess.run(["xdpyinfo", "-display", DISPLAY_NUM],
                       capture_output=True, text=True)
    m = re.search(r"dimensions:\s+(\d+x\d+)", r.stdout)
    return m.group(1) if m else None


def _kill(pidfile):
    pid = read_pid(pidfile)
    if pid:
        try:
            os.killpg(os.getpgid(pid), signal.SIGTERM)
        except OSError:
            try:
                os.kill(pid, signal.SIGTERM)
            except OSError:
                pass
    pidfile.unlink(missing_ok=True)


def qemu_window(dsp):
    w, h = panel_size()
    root = dsp.screen().root
    for win in root.query_tree().children:
        try:
            g = win.get_geometry()
        except Exception:
            continue
        if (g.width, g.height) == (w, h):
            return win
    return None


def place_window():
    """Park the panel inside the bezel. There is no window manager on this
    display, and SDL only takes its final size once the firmware has
    configured the panel, so this has to run after boot."""
    try:
        from Xlib import display as xdisplay
    except ImportError:
        return False
    try:
        dsp = xdisplay.Display(DISPLAY_NUM)
    except Exception:
        return False
    win = qemu_window(dsp)
    if win is None:
        return False
    win.configure(x=BEZEL, y=BEZEL)
    dsp.sync()
    return True


def cmd_frame(a):
    if HEADLESS:
        die("frame needs a display: drop SIM_DISPLAY=none and use a full "
            "lab - a tinylab has QEMU but no X stack")
    ensure_xvfb(a)
    subprocess.run(["xsetroot", "-display", DISPLAY_NUM, "-solid", BEZEL_COLOR],
                   capture_output=True)
    print("espsim: framed" if place_window() else
          "espsim: could not find the QEMU window (is it running?)")


def cmd_start(a):
    if read_pid(QEMU_PID):
        die("already running (use `espsim restart`)")
    if not FLASH_IMG.exists():
        die("no flash image — run `espsim build` first "
            "(builds the default set, `launcher`; pass ids to build another)")

    RUN.mkdir(parents=True, exist_ok=True)
    ensure_xvfb(a)
    for p in (QMP_SOCK, SER_SOCK, FIFO):
        p.unlink(missing_ok=True)
    SER_LOG.write_bytes(b"")
    os.mkfifo(FIFO)

    cmd = [
        qemu_bin(),
        "-machine", MACHINE,
        "-drive", f"file={FLASH_IMG},if=mtd,format=raw",
        "-display", "sdl",
        # wait=on: the UART model drops what the guest prints while no client is connected, @@READY included. @req LAB-31
        "-chardev", f"socket,id=ser0,path={SER_SOCK},server=on,wait=on,"
                    f"logfile={SER_LOG},logappend=off",
        "-serial", "chardev:ser0",
        "-qmp", f"unix:{QMP_SOCK},server,nowait",
        # QEMU cannot pet the watchdogs the way real silicon does.
        "-global", "driver=timer.esp32c3.timg,property=wdt_disable,value=true",
    ]
    if NET_MODE != "none":
        cmd += ["-nic", f"{NET_MODE},model=open_eth"]
    cmd += QEMU_EXTRA
    env = _qemu_env()
    with open(QEMU_LOG, "wb") as log:
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL, start_new_session=True,
                                env=env)
    QEMU_PID.write_text(str(proc.pid))

    def await_socket(path, absent):
        for _ in range(100):
            if path.exists():
                return
            if proc.poll() is not None:
                die(f"qemu exited immediately:\n{QEMU_LOG.read_text()[-2000:]}{SDL_HINT}")
            time.sleep(0.05)
        cmd_stop(a)
        die(f"{absent}:\n{QEMU_LOG.read_text()[-2000:]}")

    await_socket(SER_SOCK, "qemu did not create its console socket")
    pump = subprocess.Popen([sys.executable, __file__, "_pump"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            stdin=subprocess.DEVNULL, start_new_session=True)
    PUMP_PID.write_text(str(pump.pid))
    await_socket(QMP_SOCK, "the console reader (_pump) did not connect, so the guest was not started")

    time.sleep(0.2)
    if proc.poll() is not None:
        die(f"qemu exited during startup:\n{QEMU_LOG.read_text()[-2000:]}{SDL_HINT}")

    if not HEADLESS:
        start_bridge()
    active = os.readlink(PANEL / "build") if (PANEL / "build").is_symlink() else "?"
    print(f"espsim: started (qemu pid {proc.pid}, machine {MACHINE}, "
          f"net {NET_MODE}, set {active}"
          f"{', headless - no display, no screenshots' if HEADLESS else ''}"
          f"{', qemu args ' + shlex.join(QEMU_EXTRA) if QEMU_EXTRA else ''})")


def cmd_stop(a):
    for path in (BRIDGE_PID, PUMP_PID, QEMU_PID):
        _kill(path)
    for p in (QMP_SOCK, SER_SOCK, FIFO):
        p.unlink(missing_ok=True)
    print("espsim: stopped")


def cmd_restart(a):
    cmd_stop(a)
    time.sleep(0.3)
    cmd_start(a)


def cmd_status(a):
    q, p = read_pid(QEMU_PID), read_pid(PUMP_PID)
    booted = b"@@READY" in SER_LOG.read_bytes() if SER_LOG.exists() else False
    active = os.readlink(PANEL / "build") if (PANEL / "build").is_symlink() else None
    print(json.dumps({
        "qemu_pid": q, "pump_pid": p, "xvfb_pid": read_pid(XVFB_PID),
        "bridge_pid": read_pid(BRIDGE_PID),
        "display": DISPLAY_NUM, "running": bool(q), "net": NET_MODE,
        "booted": booted, "machine": MACHINE,
        "flash_image": str(FLASH_IMG), "active_set": active, "log": str(SER_LOG),
    }, indent=2))
    sys.exit(0 if q else 1)


def cmd_pump(a):
    """Detached: own the serial socket, log RX, forward FIFO -> TX."""
    sock = socket.socket(socket.AF_UNIX)
    for _ in range(100):
        try:
            sock.connect(str(SER_SOCK))
            break
        except OSError:
            time.sleep(0.05)
    else:
        return 1

    rfd = os.open(FIFO, os.O_RDONLY | os.O_NONBLOCK)
    keepalive = os.open(FIFO, os.O_WRONLY)  # noqa: F841

    sock.setblocking(False)
    while True:
        try:
            r, _, _ = select.select([sock, rfd], [], [], 1.0)
        except (OSError, select.error):
            break
        if sock in r:
            try:
                data = sock.recv(4096)
            except BlockingIOError:
                data = b""
            if data == b"" and not _would_block(sock):
                break
        if rfd in r:
            try:
                data = os.read(rfd, 4096)
            except BlockingIOError:
                data = b""
            if data:
                sock.sendall(data)
    return 0


def cmd_bridge(a):
    """Detached: relay X pointer activity into the firmware's touch input,
    the way a human clicking the noVNC view drives the same channel `espsim
    tap` uses. Commands carry a `!` prefix so the firmware answers silently."""
    try:
        from Xlib import X, display as xdisplay
    except ImportError:
        return 1
    try:
        dsp = xdisplay.Display(DISPLAY_NUM)
    except Exception:
        return 1

    width, height = panel_size()
    root = dsp.screen().root

    fifo = None
    for _ in range(100):
        try:
            fifo = open(FIFO, "w", buffering=1)
            break
        except OSError:
            time.sleep(0.1)
    if fifo is None:
        return 1

    pressed = False
    last = None
    while read_pid(QEMU_PID):
        try:
            ptr = root.query_pointer()
        except Exception:
            break
        x = ptr.root_x - BEZEL
        y = ptr.root_y - BEZEL
        button = bool(ptr.mask & X.Button1Mask)
        inside = 0 <= x < width and 0 <= y < height
        cx = min(max(x, 0), width - 1)
        cy = min(max(y, 0), height - 1)

        if button and not pressed and inside:
            fifo.write(f"!DOWN {cx} {cy}\n")
            pressed, last = True, (cx, cy)
        elif button and pressed:
            if (cx, cy) != last:
                fifo.write(f"!MOVE {cx} {cy}\n")
                last = (cx, cy)
        elif not button and pressed:
            fifo.write("!UP\n")
            pressed, last = False, None
        time.sleep(0.02)

    if pressed:
        try:
            fifo.write("!UP\n")
        except OSError:
            pass
    return 0


def _would_block(sock):
    try:
        sock.recv(1, socket.MSG_PEEK)
        # A successful peek means the socket is not blocking - either real
        # data is waiting, or recv() returning b"" here is EOF, not a stall.
        return False
    except BlockingIOError:
        return True
    except OSError:
        return False


# --------------------------------------------------------------------------
# talking to the firmware
# --------------------------------------------------------------------------

def log_size():
    try:
        return SER_LOG.stat().st_size
    except OSError:
        return 0


def log_since(offset):
    try:
        with open(SER_LOG, "rb") as f:
            f.seek(offset)
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


def send(line):
    if not read_pid(QEMU_PID):
        die("emulator is not running — `espsim start`")
    with open(FIFO, "w") as f:
        f.write(line.rstrip("\n") + "\n")


def wait_for(pattern, offset, timeout=5.0):
    rx = re.compile(pattern)
    deadline = time.time() + timeout
    while time.time() < deadline:
        text = log_since(offset)
        m = rx.search(text)
        if m:
            return text
        time.sleep(0.03)
    return None


def panel_ident(timeout=150.0):
    """The ident id this boot's log names (DEV-40), the only name a panel publishes under; exits when it never does."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        found = re.findall(r"(?:identity |log to disp/)([0-9a-f]{32})[ /]", log_since(0))
        if found:
            return found[-1]
        time.sleep(0.5)
    die("the panel never named its ident id: no network time or link, so no key")


def check_ui_loop():
    """@@READY says the image linked and started, not that it runs.

    main.c's loop is `lv_timer_handler(); plug_tick(); panel_gesture_service();
    ctrl_service();` and @@READY is printed before it has completed a pass, so
    every boot in this repo used to report success on evidence that survives
    the loop being dead - which is exactly what happened for the length of
    issue #505. ALIVE cannot be the probe: ctrl_channel.c answers it inline on
    the console-reader task, so a live guest answers it with no loop at all.

    MEM can. It is deferred to ctrl_service(), in the same loop body as
    plug_tick(), and run_mem() reads lv_mem_monitor() and two lumilang counters -
    no plugin, no network, no storage, nothing a set can leave out - so no
    legitimate panel image fails this. @req LAB-17

    SIM_NO_LOOP_CHECK=1 skips it, and the hatch is for the failure this check
    reports: someone attaching a debugger to an image that is stalled, on
    purpose or not, still needs `run` and `wait-boot` to return so they can go
    and look at it. A gate with no way past it gets deleted the first time it
    is inconvenient rather than argued with.
    """
    if os.environ.get("SIM_NO_LOOP_CHECK"):
        return
    off = log_size()
    send("MEM")
    if wait_for(r"@@MEM", off, 10.0):
        return
    die("booted, but the UI loop is not running: no answer to MEM after "
        "@@READY.\n"
        "        MEM, TREE, INFO and plug_tick() all need main.c's loop body; "
        "ALIVE does\n"
        "        not, so a guest that answers ALIVE is not evidence against "
        "this.\n"
        "        LAB-17, issue #505. SIM_NO_LOOP_CHECK=1 skips this check."
        + SDL_HINT)


def cmd_wait_boot(a):
    deadline = time.time() + a.timeout
    while time.time() < deadline:
        if SER_LOG.exists() and b"@@READY" in SER_LOG.read_bytes():
            place_window()
            check_ui_loop()
            print("espsim: booted")
            return
        if not read_pid(QEMU_PID):
            die(f"qemu died:\n{QEMU_LOG.read_text()[-2000:]}")
        time.sleep(0.1)
    die(f"timeout waiting for boot; last log:\n{log_since(0)[-2000:]}")


def cmd_logs(a):
    text = log_since(0)
    lines = text.splitlines()
    if a.grep:
        lines = [l for l in lines if re.search(a.grep, l)]
    print("\n".join(lines[-a.n:]))


def ask(verb, end, secs):
    """Send `verb` and wait for the console line matching `end`; None on silence."""
    off = log_size()
    send(verb)
    return wait_for(end, off, secs)


def cmd_send(a):
    # MEM, HEALTH, WAKE and HEAPTRACE are deferred verbs whose answer *is* the
    # data, like INFO beside them (ctrl_channel.c's DEFERRED_VERBS, and
    # heaptrace_verb()'s START/STOP/SUMMARY replies) - all three were
    # missing here in turn, so each printed "no reply" over its own answer.
    # HEAPTRACE excludes HEAPTRACE_DUMP: DUMP's answer is the bracketed
    # @@HEAPTRACE_DUMP begin/end region tools/heaptrace.py reads directly,
    # not a single line this wait_for should stop on. @req LAB-17
    out = ask(" ".join(a.words), r"@@(OK|ERR|HERE|INFO|MEM|HEALTH|WAKE|HEAPTRACE(?!_DUMP)|NET|"
                                 r"WIFI|DNS|SSDP|CONN|SENT|DATA|HTTP|MQTT)", a.timeout)
    print(out.strip() if out else "espsim: no reply")


def _pointer(cmd, a):
    off = log_size()
    send(cmd)
    if not wait_for(r"@@(OK|ERR)", off, 5.0):
        die(f"no ack for: {cmd}")
    print(f"espsim: {cmd}")


def tap(x, y):
    """A tap is not done when it is acknowledged — it is done when the
    pointer comes back up, or a second tap arriving inside the hold window
    extends the same press and LVGL reports one click instead of two."""
    off = log_size()
    send(f"TAP {x} {y}")
    if not wait_for(r"@@TAPEND", off, 5.0):
        die(f"no release for: TAP {x} {y}")


def cmd_tap(a):
    tap(a.x, a.y)
    print(f"espsim: TAP {a.x} {a.y}")


def cmd_down(a):
    _pointer(f"DOWN {a.x} {a.y}", a)


def cmd_move(a):
    _pointer(f"MOVE {a.x} {a.y}", a)


def cmd_up(a):
    _pointer("UP", a)


def cmd_drag(a):
    _pointer(f"DOWN {a.x1} {a.y1}", a)
    steps = max(2, a.steps)
    for i in range(1, steps + 1):
        x = a.x1 + (a.x2 - a.x1) * i // steps
        y = a.y1 + (a.y2 - a.y1) * i // steps
        _pointer(f"MOVE {x} {y}", a)
        time.sleep(0.04)
    _pointer("UP", a)


# --------------------------------------------------------------------------
# widget tree
# --------------------------------------------------------------------------

TREE_TRIES = 12  # a dump is torn about 30% of the time in a busy lab (#1333)
TREE_KEYS = {"name", "type", "x", "y", "w", "h", "cx", "cy", "text", "hidden", "clickable", "depth"}


def whole(w, ln):
    """A widget the console did not tear: every key, each scroll axis with its max, no character stuttered 10+ times."""
    pairs = all(("scroll_" + k in w) == ("scroll_" + k + "_max" in w) for k in "xy")
    return TREE_KEYS <= w.keys() and pairs and not re.search(r"(\S)\1{9,}", ln)


def fetch_tree():
    """The widget tree; a dump with a line the serial console garbled (a key stuttering) is asked for again."""
    for _ in range(TREE_TRIES):
        text = ask("TREE", r"@@TREE_END", 5.0)
        if text is None:
            die("no widget tree returned (is the firmware booted?)")
        lines = [ln.strip()[4:] for ln in text.splitlines() if ln.strip().startswith("@@W ")]
        widgets = []
        for ln in lines:
            try:
                w = json.loads(ln)
            except json.JSONDecodeError:
                continue
            if whole(w, ln):
                widgets.append(w)
        if len(widgets) == len(lines):
            return widgets
    die(f"widget tree garbled on the console {TREE_TRIES} times running: {len(lines) - len(widgets)} of {len(lines)} lines torn")


def scroll_note(w):
    """`  scroll y=120/2245 [moving]`: where a scrolling node is, of how far it goes."""
    axes = [f'{k}={w[f"scroll_{k}"]}/{w[f"scroll_{k}_max"]}' for k in "xy" if f"scroll_{k}" in w]
    return f'  scroll {" ".join(axes)}{"" if w.get("settled", True) else " [moving]"}' if axes else ""


def cmd_tree(a):
    widgets = fetch_tree()
    if a.json:
        print(json.dumps(widgets, indent=2))
        return
    for i, w in enumerate(widgets):
        pad = "  " * w["depth"]
        name = w["name"] or "-"
        text = f'  "{w["text"]}"' if w["text"] else ""
        hidden = "  [hidden]" if w["hidden"] else ""
        at = aim(widgets, i)
        tap = f"{at[0]},{at[1]}" if at else "- [clipped]"
        print(f'{pad}{w["type"]:<7} {name:<16} '
              f'@{w["x"]},{w["y"]} {w["w"]}x{w["h"]} '
              f'tap={tap}{text}{hidden}{scroll_note(w)}')


def aim(widgets, i):
    """The centre of what LVGL can hit of widgets[i]: its box cut by every
    ancestor's, since a hit test never reaches a child outside its parent
    (#562). None when nothing is left. @req LAB-22"""
    w = widgets[i]
    x0, y0, x1, y1 = w["x"], w["y"], w["x"] + w["w"], w["y"] + w["h"]
    need = w["depth"] - 1
    for p in reversed(widgets[:i]):
        if need < 0:
            break
        if p["depth"] == need:
            x0, y0 = max(x0, p["x"]), max(y0, p["y"])
            x1, y1 = min(x1, p["x"] + p["w"]), min(y1, p["y"] + p["h"])
            need -= 1
    if x1 <= x0 or y1 <= y0:
        return None
    return x0 + (x1 - x0 - 1) // 2, y0 + (y1 - y0 - 1) // 2


def find_widget(name):
    widgets = fetch_tree()
    for i, w in enumerate(widgets):
        if w["name"] == name:
            return w, aim(widgets, i)
    die(f"no widget named {name!r} — run `espsim tree` to list them")


def scroll_into_view(name):
    """SCROLLTO: move whatever contains `name` until it is on the glass (a no-op when it is), #555."""
    text = ask(f"SCROLLTO {name}", r"@@SCROLLTO \{|@@ERR no node", 5.0)
    if not text or "@@SCROLLTO {" not in text:
        die(f"no widget named {name!r} — run `espsim tree` to list them" if text
            else f"no answer to SCROLLTO {name} in 5 s")


def finger(x, y):
    """The bench's finger (emulator builds only): a pointer read of the hardware, down for 150 ms, which the control channel does not own."""
    off = log_size()
    send(f"FINGER {x} {y}")
    if not wait_for(r"@@FINGEREND", off, 5.0):
        die(f"no release for: FINGER {x} {y}")


def cmd_click(a):
    """Scroll the widget into view, then tap the part no ancestor clips. @req LAB-1"""
    scroll_into_view(a.name)
    at = find_widget(a.name)[1]
    if at is None:
        die(f"{a.name} lies wholly outside its parents: nothing a finger could reach")
    (finger if getattr(a, "finger", False) else tap)(*at)
    print(f"espsim: clicked {a.name} at {at[0]},{at[1]}")


def cmd_text(a):
    w = find_widget(a.name)[0]
    print(w["text"])


def cmd_expect(a):
    w = find_widget(a.name)[0]
    if w["text"] != a.value:
        die(f'{a.name}: expected {a.value!r}, got {w["text"]!r}', 2)
    print(f"espsim: ok {a.name} == {a.value!r}")


# --------------------------------------------------------------------------
# screenshots
# --------------------------------------------------------------------------

def qmp(command, arguments=None, timeout=15):
    sock = socket.socket(socket.AF_UNIX)
    sock.settimeout(timeout)
    try:
        sock.connect(str(QMP_SOCK))
    except OSError as e:
        die(f"cannot reach QMP socket: {e}")
    f = sock.makefile("rwb")
    f.readline()  # greeting

    def call(cmd, args=None):
        msg = {"execute": cmd}
        if args:
            msg["arguments"] = args
        f.write((json.dumps(msg) + "\n").encode())
        f.flush()
        while True:
            line = f.readline()
            if not line:
                die("QMP connection closed")
            reply = json.loads(line)
            if "event" in reply:
                continue
            return reply

    call("qmp_capabilities")
    reply = call(command, arguments)
    sock.close()
    if "error" in reply:
        die(f"QMP {command} failed: {reply['error']}")
    return reply


def ppm_to_png(ppm_bytes):
    """Minimal P6 -> PNG. Espressif's QEMU build ships without libpng, so
    screendump can only produce PPM and we re-wrap it here."""
    if not ppm_bytes.startswith(b"P6"):
        die("screendump did not produce a P6 PPM")
    fields, pos = [], 2
    while len(fields) < 3:
        while pos < len(ppm_bytes) and ppm_bytes[pos:pos + 1].isspace():
            pos += 1
        if ppm_bytes[pos:pos + 1] == b"#":
            while ppm_bytes[pos:pos + 1] not in (b"\n", b""):
                pos += 1
            continue
        start = pos
        while pos < len(ppm_bytes) and not ppm_bytes[pos:pos + 1].isspace():
            pos += 1
        fields.append(int(ppm_bytes[start:pos]))
    pos += 1
    width, height, _maxval = fields
    pixels = ppm_bytes[pos:pos + width * height * 3]

    return encode_png(width, height, pixels)


def encode_png(width, height, rgb):
    """Pack raw RGB into a PNG. No Pillow in the IDF environment."""
    import struct
    import zlib

    raw = bytearray()
    for y in range(height):
        raw.append(0)  # filter type: none
        raw += rgb[y * width * 3:(y + 1) * width * 3]

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
            + chunk(b"IEND", b""))


def screendump():
    tmp = RUN / "screendump.ppm"
    tmp.unlink(missing_ok=True)
    qmp("screendump", {"filename": str(tmp)})
    for _ in range(100):
        if tmp.exists() and tmp.stat().st_size > 0:
            break
        time.sleep(0.05)
    else:
        die("screendump produced no file")
    data = tmp.read_bytes()
    tmp.unlink(missing_ok=True)
    return data


def cmd_shot(a):
    if HEADLESS:
        die("shot needs a display: drop SIM_DISPLAY=none and use a full "
            "lab - a tinylab has QEMU but no X stack")
    out = Path(a.out).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(ppm_to_png(screendump()))
    print(str(out))


def start_bridge():
    if read_pid(BRIDGE_PID):
        return False
    proc = subprocess.Popen([sys.executable, __file__, "_bridge"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            stdin=subprocess.DEVNULL, start_new_session=True)
    BRIDGE_PID.write_text(str(proc.pid))
    return True


def cmd_bridge_ctl(a):
    if a.state == "off":
        was = bool(read_pid(BRIDGE_PID))
        _kill(BRIDGE_PID)
        if was and read_pid(QEMU_PID):
            try:
                send("!UP")
            except SystemExit:
                pass
        print("espsim: vnc input bridge off (agent has exclusive control)")
    elif a.state == "on":
        start_bridge()
        print("espsim: vnc input bridge on (vnc clicks reach the firmware)")
    else:
        print("on" if read_pid(BRIDGE_PID) else "off")


def cmd_desktop(a):
    if HEADLESS:
        die("desktop needs a display: drop SIM_DISPLAY=none and use a full "
            "lab - a tinylab has QEMU but no X stack")
    """Grab the whole X screen — panel plus bezel, exactly what a viewer
    sees over noVNC. `shot` grabs only the guest display."""
    from Xlib import X, display as xdisplay

    dsp = xdisplay.Display(DISPLAY_NUM)
    root = dsp.screen().root
    geom = root.get_geometry()
    img = root.get_image(0, 0, geom.width, geom.height, X.ZPixmap, 0xFFFFFFFF)
    data = img.data
    if isinstance(data, str):
        data = data.encode("latin-1")

    stride = len(data) // (geom.width * geom.height)
    rgb = bytearray(geom.width * geom.height * 3)
    for i in range(geom.width * geom.height):
        b, g, r = data[i * stride], data[i * stride + 1], data[i * stride + 2]
        rgb[i * 3:i * 3 + 3] = bytes((r, g, b))

    out = Path(a.out).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(encode_png(geom.width, geom.height, bytes(rgb)))
    print(str(out))


def cmd_run(a):
    cmd_build(a)
    if read_pid(QEMU_PID):
        cmd_stop(a)
        time.sleep(0.3)
    cmd_start(a)
    a.timeout = 60
    cmd_wait_boot(a)


# --------------------------------------------------------------------------

def main():
    p = argparse.ArgumentParser(prog="espsim", description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("build", help="compose a set with plugc and merge its flash image")
    s.add_argument("ids", nargs="*", help="plugin ids to compose (default: SIM_SET, else 'launcher')")
    s.add_argument("--name", help="set directory name (default: the sorted ids)")
    s.set_defaults(fn=cmd_build)

    sub.add_parser("start", help="boot the emulator in the background").set_defaults(fn=cmd_start)
    sub.add_parser("stop", help="kill the emulator").set_defaults(fn=cmd_stop)
    sub.add_parser("restart", help="stop + start").set_defaults(fn=cmd_restart)
    sub.add_parser("status", help="is it running / booted?").set_defaults(fn=cmd_status)

    s = sub.add_parser("run", help="build + restart + wait for boot")
    s.add_argument("ids", nargs="*", help="plugin ids to compose (default: SIM_SET, else 'launcher')")
    s.add_argument("--name", help="set directory name (default: the sorted ids)")
    s.set_defaults(fn=cmd_run)

    sub.add_parser("_pump", help=argparse.SUPPRESS).set_defaults(fn=cmd_pump)
    sub.add_parser("_bridge", help=argparse.SUPPRESS).set_defaults(fn=cmd_bridge)
    sub.add_parser("frame", help="re-centre the panel in its bezel").set_defaults(fn=cmd_frame)

    s = sub.add_parser("wait-boot", help="block until the firmware signals @@READY")
    s.add_argument("--timeout", type=float, default=60)
    s.set_defaults(fn=cmd_wait_boot)

    s = sub.add_parser("logs", help="show the serial log")
    s.add_argument("-n", type=int, default=40)
    s.add_argument("--grep", default=None)
    s.set_defaults(fn=cmd_logs)

    s = sub.add_parser("bridge", help="on/off/status for VNC-click relaying")
    s.add_argument("state", nargs="?", default="status", choices=["on", "off", "status"])
    s.set_defaults(fn=cmd_bridge_ctl)

    s = sub.add_parser("desktop", help="screenshot the whole X screen (panel + bezel)")
    s.add_argument("out", nargs="?", default=str(RUN / "desktop.png"))
    s.set_defaults(fn=cmd_desktop)

    s = sub.add_parser("shot", help="screenshot the emulated panel to PNG")
    s.add_argument("out", nargs="?", default=str(RUN / "shot.png"))
    s.set_defaults(fn=cmd_shot)

    s = sub.add_parser("tap", help="tap at absolute pixel coordinates")
    s.add_argument("x", type=int); s.add_argument("y", type=int)
    s.set_defaults(fn=cmd_tap)

    s = sub.add_parser("down", help="press and hold"); s.add_argument("x", type=int); s.add_argument("y", type=int)
    s.set_defaults(fn=cmd_down)
    s = sub.add_parser("move", help="move while held"); s.add_argument("x", type=int); s.add_argument("y", type=int)
    s.set_defaults(fn=cmd_move)
    sub.add_parser("up", help="release").set_defaults(fn=cmd_up)

    s = sub.add_parser("drag", help="press, glide, release (for sliders)")
    for n in ("x1", "y1", "x2", "y2"):
        s.add_argument(n, type=int)
    s.add_argument("--steps", type=int, default=8)
    s.set_defaults(fn=cmd_drag)

    s = sub.add_parser("tree", help="dump the live LVGL widget tree")
    s.add_argument("--json", action="store_true")
    s.set_defaults(fn=cmd_tree)

    s = sub.add_parser("click", help="scroll a widget into view and tap it, by its name from the tree")
    s.add_argument("name"); s.add_argument("--finger", action="store_true", help="with the emulator's finger, a press by hand, not a stroke of the control channel"); s.set_defaults(fn=cmd_click)

    s = sub.add_parser("text", help="print a named widget's text")
    s.add_argument("name"); s.set_defaults(fn=cmd_text)

    s = sub.add_parser("expect", help="assert a named widget's text (exit 2 on mismatch)")
    s.add_argument("name"); s.add_argument("value"); s.set_defaults(fn=cmd_expect)

    s = sub.add_parser("send", help="send a raw sim-control command")
    s.add_argument("words", nargs="+")
    s.add_argument("--timeout", type=float, default=5.0)
    s.set_defaults(fn=cmd_send)

    a = p.parse_args()
    sys.exit(a.fn(a) or 0)


if __name__ == "__main__":
    main()
