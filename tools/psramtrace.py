#!/usr/bin/env python3
"""PSRAM line fills and write-backs per frame, per site and per data structure, on an esp32s3 under QEMU.

    python3 tools/psramtrace.py setup                         # QEMU with plugins + the cache plugin (a full lab, ~6 min)
    python3 tools/psramtrace.py run DOC[:STATE][=LABEL] ... [--arm A|B|C] [--cmin N] [--track] [--out DIR]
    python3 tools/psramtrace.py report --out DIR [--top N]

The image is plugc's `launcher` set for esp32s3 with sdkconfig.psram, then tools/psramtrace/bench.sdkconfig (quad
PSRAM, as QEMU emulates; one core; 100 Hz), and tools/psramtrace/bench_main.c in place of app_main. Each document is
written into ota_1 and booted once under -icount with tools/psramtrace/psramcache.c, an icache/dcache model sized
from the built sdkconfig that counts a miss as a PSRAM fill from the guest's own MMU table. Per document: open,
full repaints, idle frames, state patches (+ settle) and drags, each a window; `--track` also logs LumiLang's live
blocks so fills are attributed to LumiLang / LVGL pool / rodata / text / other.

Arms (where luminode_mem(), LumiLang's own allocator, puts its blocks; switched by --wrap in the bench, no source edit):
A as built (PSRAM), B internal RAM, C internal only for a block of at least --cmin bytes. A block that does not fit
internally (keeping --reserve free) falls back to PSRAM and is counted (`int_refused`).

Time is an estimate, not a measurement: fills x a per-line latency range for quad and octal PSRAM (FILL_NS, derived
from IDF's own command/dummy settings, see research/psram-access.md). QEMU has no cache, PSRAM or DMA timing.
"""
import argparse
import bisect
import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent / "psramtrace"
ROOT = HERE.parents[1]
PANEL = ROOT / "panel"
SET = "psrtbench"
SETDIR = PANEL / "sets" / "esp32s3" / SET
BUILD = SETDIR / "build.psrt"
SDK = SETDIR / "sdkconfig.psrt"
FRAGMENTS = ["sdkconfig.defaults", "sdkconfig.defaults.esp32s3", "sdkconfig.psram", "sdkconfig.qemu-esp32s3", str(HERE / "bench.sdkconfig")]
GLASS_FRAGMENTS = ["sdkconfig.defaults", "sdkconfig.defaults.esp32s3", "sdkconfig.psram", str(HERE / "bench.glass.sdkconfig")]
OTA1, OTA1_SIZE = 0x320000, 0x300000        # panel/partitions.csv
QDIR = Path(os.environ.get("PSRT_QEMU_DIR", "/opt/qplug"))
QEMU_TAG = "esp-develop-9.2.2-20260417"      # the lab image's qemu-xtensa, rebuilt with --enable-plugins
CPU_HZ = 240e6
# ns per 32-byte line moved, (low, high): bus clocks at 80 MHz from IDF's esp_psram settings, low = bus time
# alone, high = + refresh-doubled latency (octal) / CS and arbitration overhead. research/psram-access.md derives them.
FILL_NS = {"quad": (1050, 1400), "octal": (360, 600)}
FLASH_NS = (1950, 2400)   # a 32-byte line from this image's DIO flash at 80 MHz (code/rodata when not in PSRAM)
sys.path.insert(0, str(ROOT / "lumilang"))

# what each document is driven through: state patches (merged into the document's state) and drags (x0 y0 x1 y1 steps)
WORK = {
    "clock-face": {"patch": [{"h12m": 649, "mm_n": 49, "sec_n": s} for s in (55, 56, 57, 58, 59, 0)]},
    "instrument_radar": {"patch": [{"tgt_brg": [-28 + i, 6 - i, 41, 0, 0, 0, 0, 0]} for i in range(6)]},
    "room_scene": {"patch": [{"lamp.on": 0}, {"lamp.on": 1}, {"ceiling.level": 30}, {"ceiling.level": 80},
                             {"blind.position": 50}, {"blind.position": 0}]},
    "energy_house": {"patch": [{"pv_power": v} for v in (5.1, 3.3, 6.0, 2.2, 7.5, 4.0)]},
    "_house": {"patch": [{"pv_kw": v} for v in (5.1, 3.3, 6.0)] + [{"view": 1}, {"view": 0}]},
    "turntable_house_v2": {"patch": [{"pv_kw": 5.1}, {"view": 1}, {"view": 0}], "drag": ["120 160 360 160 12"]},
    "turntable_house_3d": {"patch": [{"pv_kw": 5.1}, {"view": 1}, {"view": 0}], "drag": ["120 160 360 160 12"]},
}


def sh(cmd, **kw):
    return subprocess.run(["bash", "-c", f". \"$IDF_PATH/export.sh\" >/dev/null 2>&1 && {cmd}"], **kw)


def setup(_a):
    """Espressif's QEMU, rebuilt with --enable-plugins (theirs is built without), and the cache plugin."""
    q = QDIR / "qemu"
    if not (q / "build" / "qemu-system-xtensa").exists():
        subprocess.run("apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq pkg-config libglib2.0-dev "
                       "libpixman-1-dev libgcrypt20-dev libslirp-dev python3-venv flex bison zlib1g-dev >/dev/null",
                       shell=True, check=True)
        QDIR.mkdir(parents=True, exist_ok=True)
        if not q.exists():
            subprocess.run(["git", "clone", "-q", "--depth", "1", "--branch", QEMU_TAG,
                            "https://github.com/espressif/qemu.git", str(q)], check=True)
        (q / "build").mkdir(exist_ok=True)
        subprocess.run("../configure --target-list=xtensa-softmmu --enable-plugins --enable-gcrypt --enable-slirp "
                       "--disable-sdl --disable-gtk --disable-vnc --disable-docs --disable-werror >/dev/null && "
                       f"ninja -j{os.cpu_count()} qemu-system-xtensa >/dev/null", shell=True, check=True,
                       cwd=q / "build")
    so = QDIR / "libpsramcache.so"
    subprocess.run(f"gcc -O2 -shared -fPIC -Wall -Wextra -I{q}/include/qemu $(pkg-config --cflags glib-2.0) "
                   f"-o {so} {HERE / 'psramcache.c'}", shell=True, check=True)
    print(f"psramtrace: {q / 'build' / 'qemu-system-xtensa'} and {so}")


def build(fragments=None, build_directory=None, sdk=None, components=()):
    fragments, build_directory, sdk = fragments or FRAGMENTS, build_directory or BUILD, sdk or SDK
    env = dict(os.environ, PLUG_SET_VERSION=SET)
    env.pop("PANEL_OTA_KEY", None)
    sys.path.insert(0, str(ROOT / "plugin"))
    import plugc
    # Composed on every run: CI parks this set across checkouts, and stale links miss a capability's new requirement.
    plugc.generate(plugc.resolve_for_target(["launcher"], "esp32s3", env), SETDIR, "esp32s3")
    digest = hashlib.sha256(b"".join((PANEL / fragment if not os.path.isabs(fragment) else Path(fragment)).read_bytes()
                                     for fragment in fragments)).hexdigest()
    stamp = sdk.with_name(sdk.name + ".sha256")
    if sdk.exists() and (not stamp.exists() or stamp.read_text() != digest):
        sdk.unlink()
    command = (f"idf.py -C {PANEL} -B {build_directory} -DIDF_TARGET=esp32s3 -DSDKCONFIG={sdk} "
           f"-DSDKCONFIG_DEFAULTS='{';'.join(fragments)}' "
           f"-DEXTRA_COMPONENT_DIRS='{';'.join([f'{SETDIR}/components', f'{HERE}/wrap', *components])}' "
           f"-DPANEL_DEBUG_DUMP=ON -DPANEL_DEBUG_MODULES='{HERE}/bench_main.c' "
           f"-DNET_AGENT_IO_CAP=2048 -DSIM_LINE_MAX=6144 build")
    if sh(command, env=env).returncode:
        sys.exit("psramtrace: build failed")
    stamp.write_text(digest)
    for sub in ("merge_bin", "merge-bin"):
        if sh(f"cd {build_directory} && esptool.py --chip esp32s3 {sub} --fill-flash-size 16MB -o flash.bin @flash_args",
              capture_output=True).returncode == 0:
            break
    else:
        sys.exit("psramtrace: flash merge failed")


def sdkconf(sdk=None):
    sdk = sdk or SDK
    conf = sdk.read_text()

    def val(k):
        m = re.search(rf"^{k}=(.*)$", conf, re.M)
        return m[1] if m else None
    geo = {}
    for c, pre, ways in (("icache", "INSTRUCTION_CACHE", "ICACHE"), ("dcache", "DATA_CACHE", "DCACHE")):
        size, line, w = (val(f"CONFIG_ESP32S3_{pre}_SIZE"), val(f"CONFIG_ESP32S3_{pre}_LINE_SIZE"),
                         val(f"CONFIG_ESP32S3_{ways}_ASSOCIATED_WAYS"))
        if not (size and line and w):
            sys.exit(f"psramtrace: {c} geometry not in {sdk}; refusing to guess")
        geo[c] = f"{int(size, 0)}:{int(w)}:{int(line)}"
    keys = ("CONFIG_SPIRAM_MODE_QUAD", "CONFIG_SPIRAM_MODE_OCT", "CONFIG_SPIRAM_SPEED_80M",
            "CONFIG_SPIRAM_FETCH_INSTRUCTIONS", "CONFIG_SPIRAM_RODATA", "CONFIG_SPIRAM_XIP_FROM_PSRAM",
            "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL", "CONFIG_FREERTOS_UNICORE", "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ",
            "CONFIG_COMPILER_OPTIMIZATION_PERF")
    geo["sdkconfig"] = {k[7:]: val(k) or "unset" for k in keys}
    return geo


def out_of(cmd):
    """stdout of `cmd`, which must succeed (CI-14: a binutils failure is not an empty symbol table)."""
    return subprocess.run(cmd, capture_output=True, text=True, check=True).stdout


def tool(name):
    found = glob.glob(f"/opt/esp/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp32s3-elf-{name}")
    return found[0] if found else f"xtensa-esp32s3-elf-{name}"


class Syms:
    """Function ranges from the ELF's symbol table; text/rodata extents from its section headers."""

    def __init__(self, elf):
        out = out_of([tool("nm"), "-S", "--defined-only", "-C", str(elf)])
        rows = []
        for line in out.splitlines():
            p = line.split(None, 3)
            if len(p) == 4 and p[2] in "tTwW":
                rows.append((int(p[0], 16), int(p[1], 16), p[3]))
        rows.sort()
        self.lo = [r[0] for r in rows]
        self.rows = rows
        self.sections = {}
        out = out_of([tool("objdump"), "-h", str(elf)])
        for m in re.finditer(r"^\s*\d+\s+(\S+)\s+([0-9a-f]+)\s+([0-9a-f]+)", out, re.M):
            self.sections[m[1]] = (int(m[3], 16), int(m[3], 16) + int(m[2], 16))
        self.elf = elf

    ROM = sorted(glob.glob("/opt/esp/tools/esp-rom-elfs/*/esp32s3_rev0_rom.elf"))

    def rom(self):
        """ROM functions (memcpy, memset live there) from Espressif's ROM ELF, loaded on first use."""
        if not hasattr(self, "_rom"):
            self._rom = Syms(Path(self.ROM[-1])) if self.ROM and self.elf.name != Path(self.ROM[-1]).name else None
        return self._rom

    def fn(self, a):
        if a < 0x40370000 and self.rom():
            return "ROM " + self.rom().fn(a)
        i = bisect.bisect_right(self.lo, a) - 1
        if i >= 0 and a < self.rows[i][0] + max(self.rows[i][1], 1):
            return self.rows[i][2]
        return f"?{a:08x}"

    def lines(self, addrs):
        """addr -> 'fn at file:line (inlined into ...)'"""
        res = {}
        for a in addrs:
            if a < 0x40370000:
                res[a] = self.fn(a)
                continue
            o = out_of([tool("addr2line"), "-i", "-f", "-C", "-e", str(self.elf), hex(a)]).splitlines()
            pairs = [(o[i], re.sub(r".*/(panel|components|managed_components|esp-idf|idf)/", r"\1/", o[i + 1]))
                     for i in range(0, len(o) - 1, 2)]
            res[a] = " <- ".join(f"{f} {loc}" for f, loc in pairs)
        return res


def bundle(name, params, doc, st0, patches, drags):
    parts = ["PSRT1", name, params, doc, json.dumps(st0, separators=(",", ":"))]
    st, ps = dict(st0), []
    for p in patches:
        st = dict(st, **p)
        ps.append(json.dumps(st, separators=(",", ":")))
    parts += [str(len(ps))] + ps + [str(len(drags))] + drags
    body = b"".join(p.encode() + b"\0" for p in parts)
    if len(body) + 4 > OTA1_SIZE:
        sys.exit(f"psramtrace: {name}: bundle {len(body)} B over ota_1's {OTA1_SIZE}")
    return struct.pack("<I", len(body)) + body


def boot(image, plugin_args, log, timeout):
    qemu = QDIR / "qemu" / "build" / "qemu-system-xtensa"
    so = QDIR / "libpsramcache.so"
    if not qemu.exists() or not so.exists():
        sys.exit("psramtrace: no plugin-enabled QEMU; run `psramtrace.py setup` (a full lab)")
    p = subprocess.Popen([str(qemu), "-nographic", "-M", "esp32s3", "-m", "8M", "-icount", "shift=3,sleep=off",
                          "-drive", f"file={image},if=mtd,format=raw", "-serial", "mon:stdio",
                          "-plugin", f"{so}," + ",".join(plugin_args)],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True,
                         errors="replace")
    out = []
    timer = threading.Timer(timeout, p.terminate)
    timer.start()
    try:
        for line in p.stdout:
            out.append(line)
            if line.startswith("@@PSRT done") or re.search(r"Guru Meditation|abort\(\) was called|Backtrace:", line):
                break
    finally:
        timer.cancel()
        p.terminate()      # SIGTERM: QEMU exits cleanly and the plugin's atexit writes the series
        try:
            p.wait(30)
        except subprocess.TimeoutExpired:
            p.kill()
    text = "".join(out)
    Path(log).write_text(text)
    return text


ROWS = {"D": ("d", 16), "I": ("i", 16), "G": ("g", 16), "U": ("u", 16)}   # per-phase rows: list, base of field 1


def parse_trace(path):
    """The plugin's output: marks (M), phases (P, then D/I/G/U rows), the series (T), console bytes (C), exit (E)."""
    t = {"marks": [], "phases": [], "series": [], "head": None, "exit": None, "uart": []}
    for line in Path(path).read_text().splitlines():
        f = line.split()
        k = f[0] if f else ""
        if k == "H":
            t["head"] = line[2:]
        elif k == "P":
            t["phases"].append({"seq": int(f[1]), "insns": int(f[2]), "d": [], "i": [], "g": [], "u": []})
        elif k in ROWS:
            t["phases"][-1][ROWS[k][0]].append([int(f[1], ROWS[k][1])] + [int(x) for x in f[2:]])
        elif k in ("M", "T"):
            t["marks" if k == "M" else "series"].append([int(x) for x in f[1:]])
        elif k == "C":
            t["uart"].append(int(f[1]))
        elif k == "E":
            t["exit"] = [int(x) for x in f[1:]]
    return t


def windows(console, trace):
    """Each @@W window paired with its two marks: insns, ipf, dpf, wb deltas."""
    ws = []
    for m in re.finditer(r"^@@W (\d+) (\S+) (-?\d+) (\d+) (\d+) (-?\d+)", console, re.M):
        k = int(m[1])
        if 2 * k + 1 >= len(trace["marks"]):
            break
        a, b = trace["marks"][2 * k], trace["marks"][2 * k + 1]
        d = [y - x for x, y in zip(a, b)]
        ws.append({"kind": m[2], "idx": int(m[3]), "icount": int(m[4]), "flushes": int(m[5]), "vus": int(m[6]),
                   "insns": d[1],
                   "ipf": d[2], "dpf": d[3], "wb": d[4], "iff": d[5], "dff": d[6]})
    return ws


def pair(arg, a, out):
    """(key, ota_1 bundle) for DOC[:STATE][=LABEL] under arm a.arm."""
    import libdoc  # noqa: E402  lumilang/libdoc.py, as tools/rendercost.py inlines a `use`
    label = None
    if "=" in arg:
        arg, label = arg.rsplit("=", 1)
    doc, _, state = arg.partition(":")
    doc = Path(doc).resolve()
    stem = doc.name[: -len(".lumi.json")]
    st_path = Path(state).resolve() if state else doc.with_name(f"{stem}.state.json")
    st0 = json.loads(st_path.read_text()) if st_path.exists() else {}
    text = json.dumps(json.loads(Path(libdoc.resolved_path(doc, out)).read_text()), separators=(",", ":"),
                      ensure_ascii=False)
    work = WORK.get(stem) or (WORK["_house"] if stem.endswith("_house") else {})
    key = f"{label or stem}.{a.arm}{a.cmin if a.arm == 'C' else ''}"
    params = (f"w={a.w} h={a.h} dpi={a.dpi} band={a.band} idle={a.idle} static={a.static} settle={a.settle} "
              f"arm={a.arm} cmin={a.cmin} reserve={a.reserve} track={int(a.track)}")
    return key, bundle(stem, params, text, st0, work.get("patch", []), work.get("drag", []))


def glass(a):
    """The same bench, octal PSRAM, for a board on a USB cable: one image, one bundle per (document, arm)."""
    if not os.environ.get("IDF_PATH"):
        sys.exit("psramtrace: IDF_PATH is not set")
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    gb, gs = SETDIR / "build.glass", SETDIR / "sdkconfig.glass"
    if not a.no_build:
        build(GLASS_FRAGMENTS, gb, gs)
    conf = sdkconf(gs)["sdkconfig"]
    if conf["SPIRAM_MODE_OCT"] != "y":
        sys.exit("psramtrace: the glass image is not octal; refusing")
    lines = [f"# image: {gb}/flash.bin (octal PSRAM, bench app; no network). Flash once:",
             f"esptool.py --chip esp32s3 -p $PORT write_flash 0x0 {gb}/flash.bin",
             "# then per bundle: write it, reset, and keep the console until '@@PSRT done':"]
    for arm in a.arms:
        a.arm = arm
        for arg in a.pairs:
            key, blob = pair(arg, a, out)
            (out / f"{key}.bundle").write_bytes(blob)
            lines.append(f"esptool.py --chip esp32s3 -p $PORT write_flash {OTA1:#x} {out}/{key}.bundle && "
                         f"python3 -m serial.tools.miniterm $PORT 115200 | tee {out}/{key}.glass.log")
    (out / "glass-steps.sh").write_text("\n".join(lines) + "\n")
    print(f"psramtrace: {out}/glass-steps.sh; then `psramtrace.py glass-report {out}/*.glass.log`")


def glass_doc(a):
    """glassdemo_doc.c for glassdemo.c: the document (minified, `use` inlined) and its state without `yaw`."""
    import libdoc  # noqa: E402
    doc = Path(a.doc).resolve()
    stem = doc.name[: -len(".lumi.json")]
    st = json.loads(doc.with_name(f"{stem}.state.json").read_text()) if doc.with_name(f"{stem}.state.json").exists() \
        else {}
    st.pop("yaw", None)
    text = json.dumps(json.loads(Path(libdoc.resolved_path(doc, Path(a.out))).read_text()), separators=(",", ":"),
                      ensure_ascii=False)

    def lit(s):
        b = s.encode()
        return "\n".join('"' + "".join(f"\\x{c:02x}" for c in b[i:i + 64]) + '"' for i in range(0, len(b), 64))
    out = Path(a.out) / "glassdemo_doc.c"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(f"/* generated by tools/psramtrace.py glass-doc from {doc.name}; not committed */\n"
                   f"const char psrtg_name[] = {lit(stem)};\nconst char psrtg_state[] = {lit(json.dumps(st, separators=(',', ':')))};\n"
                   f"const char psrtg_doc[] =\n{lit(text)};\nvoid glassdemo_doc_register(void) {{}}\n")
    print(f"psramtrace: {out} ({len(text)} B document). Build a test image with:\n"
          f"  PANEL_DEBUG_DUMP=1 PANEL_DEBUG_MODULES={HERE / 'glassdemo.c'}:{out} "
          f"python3 plugin/plugc.py --target esp32s3 build <plugins> --name <name>")


def glass_report(a):
    """Per window kind and log: median, min and max wall microseconds over the runs given."""
    rows = {}
    for log in a.logs:
        text = Path(log).read_text(errors="replace")
        key = Path(log).name.replace(".glass.log", "")
        base = re.sub(r"\.run\d+$", "", key)
        for m in re.finditer(r"^@@W \d+ (\S+) -?\d+ \d+ (\d+) (\d+)", text, re.M):
            rows.setdefault((base, m[1]), []).append(int(m[3]))
    print("| bundle | window | n | median ms | min ms | max ms |")
    print("|---|---|---|---|---|---|")
    for (b, k), v in sorted(rows.items()):
        v.sort()
        print(f"| {b} | {k} | {len(v)} | {v[len(v) // 2] / 1e3:.2f} | {v[0] / 1e3:.2f} | {v[-1] / 1e3:.2f} |")


def variant(a):
    """The image a run uses: the bench, or a variant (--frag/--component) in a build dir and sdkconfig of its own."""
    global BUILD, SDK
    fragments, components = list(FRAGMENTS), [str(Path(component).resolve()) for component in a.component or []]
    if a.frag or components:
        tag = a.tag or "-".join([Path(fragment).stem for fragment in a.frag or []] + [Path(component).name for component in components])
        fragments += [str(Path(fragment).resolve()) for fragment in a.frag or []]
        BUILD, SDK = SETDIR / f"build.{tag}", SETDIR / f"sdkconfig.{tag}"
    if not a.no_build:
        build(fragments, BUILD, SDK, components)


def trace_pair(arg, a, out, plugin_args):
    """Boot one (document, arm) under the plugin and parse what it wrote."""
    key, blob = pair(arg, a, out)
    img = out / "flash.pair.bin"
    shutil.copyfile(BUILD / "flash.bin", img)
    with open(img, "r+b") as f:
        f.seek(OTA1)
        f.write(blob)
    tr = out / f"{key}.trace"
    print(f"psramtrace: {key}: booting", flush=True)
    console = boot(img, [f"out={tr}"] + plugin_args, out / f"{key}.log", a.timeout)
    trace = parse_trace(tr)
    return key, {"done": "ok" if "@@PSRT done ok" in console else "unfinished",
                 "windows": windows(console, trace), "phase_names": re.findall(r"^@@PHASE (\S+)", console, re.M),
                 "psrt": [json.loads(m) for m in re.findall(r"^@@PSRT (\{.*\})\s*$", console, re.M)],
                 "fa": re.findall(r"^@@FA (.*)$", console, re.M), "trace": str(tr)}


def run(a):
    if not os.environ.get("IDF_PATH"):
        sys.exit("psramtrace: IDF_PATH is not set")
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    variant(a)
    geo, elf = sdkconf(), BUILD / "panel.elf"
    syms = Syms(elf)
    marks = {r[2]: r[0] for r in syms.rows if r[2] in ("psrt_mark", "psrt_phase")}
    plugin_args = [f"icache={geo['icache']}", f"dcache={geo['dcache']}", f"mark={marks['psrt_mark']:#x}",
                   f"phase={marks['psrt_phase']:#x}", f"bucket={a.bucket}"]
    results = json.loads((out / "results.json").read_text()) if (out / "results.json").exists() else {}
    for arg in a.pairs:
        key, r = trace_pair(arg, a, out, plugin_args)
        r.update(geo=geo, elf=str(elf), elf_sha256=hashlib.sha256(elf.read_bytes()).hexdigest())
        results[key] = r
        (out / "results.json").write_text(json.dumps(results, indent=1))
        print(f"psramtrace: {key}: {r['done']}, {len(r['windows'])} windows", flush=True)


def ms(fills, mode, which, flash=0):
    return (fills * FILL_NS[mode][which] + flash * FLASH_NS[which]) / 1e6


def summary(r):
    """Per window kind: median insns, ipf, dpf, wb and the estimated stall range."""
    by = {}
    for w in r["windows"]:
        by.setdefault(w["kind"], []).append(w)
    rows = {}
    for k, ws in by.items():
        def med(f, ws=ws):
            v = sorted(f(w) for w in ws)
            return v[len(v) // 2]
        fills = med(lambda w: w["ipf"] + w["dpf"] + w["wb"])
        ffills = med(lambda w: w["iff"] + w["dff"])
        rows[k] = {"n": len(ws), "insns": med(lambda w: w["insns"]), "ipf": med(lambda w: w["ipf"]),
                   "dpf": med(lambda w: w["dpf"]), "wb": med(lambda w: w["wb"]), "fills": fills, "ffills": ffills,
                   "max_fills": max(w["ipf"] + w["dpf"] + w["wb"] for w in ws),
                   "drew": sum(1 for w in ws if w["flushes"]),
                   "icount": med(lambda w: w["icount"]),
                   "cpu_ms": med(lambda w: w["icount"]) / CPU_HZ * 1e3,
                   "quad_ms": (ms(fills, "quad", 0, ffills), ms(fills, "quad", 1, ffills)),
                   "octal_ms": (ms(fills, "octal", 0, ffills), ms(fills, "octal", 1, ffills))}
    return rows


def classify(r, syms):
    """Data fills by 4 KB page -> region; a page shared by two regions is split by overlap."""
    fa = []
    for line in r["fa"]:
        for tok in line.split():
            p, n = tok.split(":")
            fa.append((int(p, 16), int(p, 16) + int(n, 16)))
    pool = next((x["pool"] for x in r["psrt"] if "pool" in x), None)
    ro = [v for k, v in syms.sections.items() if k.startswith(".flash.rodata") or k == ".flash.appdesc"]
    regions = [("lvgl_pool", [(pool[0], pool[0] + pool[1])] if pool else []), ("lumilang", fa), ("rodata", ro)]
    return regions


def timeline(a):
    """Boot an image (the real app, not the bench) with the cache model and place its console lines on the fill series."""
    geo = sdkconf(Path(a.sdkconfig))
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    tr = out / "timeline.trace"
    console = boot(Path(a.image), [f"out={tr}", f"icache={geo['icache']}", f"dcache={geo['dcache']}",
                                   f"bucket={a.bucket}"], out / "timeline.log", a.seconds)
    t = parse_trace(tr)
    raw = console.encode("utf-8", "replace")
    # QEMU's console turns \n into \r\n on the way out? It does not with -serial mon:stdio; bytes map one to one
    events, pos = [], 0
    for line in console.splitlines(keepends=True):
        b = len(line.encode("utf-8", "replace"))
        if pos < len(t["uart"]) and re.search(a.events, line):
            events.append((t["uart"][pos] // a.bucket, line.strip()[:90]))
        pos += b
    del raw
    series = {s[0]: s[1:] for s in t["series"]}
    last = max(series) if series else 0
    csv = ["bucket,cpu_ms_at_cpi1,ifills,dfills,wb"]
    for b in range(last + 1):
        i, d, w = series.get(b, (0, 0, 0))
        csv.append(f"{b},{b * a.bucket / CPU_HZ * 1e3:.3f},{i},{d},{w}")
    (out / "timeline.csv").write_text("\n".join(csv) + "\n")
    print(f"psramtrace: {len(t['uart'])} console bytes placed, {last + 1} buckets of {a.bucket} instructions; "
          f"{out / 'timeline.csv'}")
    print("| bucket | CPU ms (CPI 1) | fills in bucket (I+D+WB) | peak bucket within +-20 | event |")
    print("|---|---|---|---|---|")
    for b, text in events:
        near = [sum(series.get(x, (0, 0, 0))) for x in range(b - 20, b + 21)]
        print(f"| {b} | {b * a.bucket / CPU_HZ * 1e3:.1f} | {sum(series.get(b, (0, 0, 0)))} | {max(near)} | {text} |")


def render_ifills(res, syms):
    """PSRAM instruction fills per function over the repaint, patch and drag phases of every result."""
    tot = {}
    for r in res.values():
        tr, names = parse_trace(r["trace"]), r["phase_names"]
        for i, ph in enumerate(tr["phases"]):
            if i < len(names) and names[i] in ("repaint", "patch", "drag"):
                for addr, pf, _ff in ph["i"]:
                    tot[syms.fn(addr)] = tot.get(syms.fn(addr), 0) + pf
    return tot


def owners(arcs):
    """function -> (archive, object) for every text symbol defined in the build's component archives."""
    own = {}
    for arc in arcs:
        for line in out_of([tool("nm"), "-A", "--defined-only", arc]).splitlines():
            f = line.split()
            if len(f) == 3 and f[1] in "tT" and ":" in f[0]:
                obj = f[0].split(":")[1]
                own.setdefault(f[2], (os.path.basename(arc), obj[:-6] if obj.endswith(".c.obj") else obj.rsplit(".", 1)[0]))
    return own


IRAM_SKIP = ("build_self", "vfprintf", "tlsf_", "bench_", "psrt_", "__wrap", "fa_", "frame_run", "flush_cb",
             "read_cb", "win_", "phase")   # open-only, the bench's own, or the heap (heapiram.sdkconfig moves it)


def iram_lf(a):
    """A linker fragment putting the functions with the most PSRAM instruction fills (in --out's repaint, patch and
    drag phases) into IRAM, up to --budget bytes of text: fix (a), measured by `run --component DIR`."""
    res = json.loads((Path(a.out) / "results.json").read_text())
    first = next(iter(res.values()))
    syms = Syms(Path(first["elf"]))
    size = {r[2]: r[1] for r in syms.rows}
    tot = render_ifills(res, syms)
    own = owners(glob.glob(str(Path(first["elf"]).parent / "esp-idf/*/*.a")) or glob.glob(str(BUILD / "esp-idf/*/*.a")))
    picked, used, by = [], 0, {}
    for f, v in sorted(tot.items(), key=lambda kv: -kv[1]):
        ok = "$" not in f and not f.startswith(IRAM_SKIP) and f in own and size.get(f)
        if ok and used + size[f] <= a.budget:
            picked.append(v)
            used += size[f]
            by.setdefault(own[f][0], []).append(f"    {own[f][1]}:{f} (noflash)")
    lf = [f"# generated by tools/psramtrace.py iram-lf --budget {a.budget}: hottest render functions by PSRAM I-fills"]
    for i, (arc, ents) in enumerate(sorted(by.items())):
        lf += [f"[mapping:psrt_hot{i}]", f"archive: {arc}", "entries:"] + ents
    d = Path(a.dir)
    d.mkdir(parents=True, exist_ok=True)
    (d / "hot.lf").write_text("\n".join(lf) + "\n")
    (d / "CMakeLists.txt").write_text("idf_component_register(LDFRAGMENTS hot.lf)\n")
    print(f"psramtrace: {len(picked)} functions, {used} B of text, "
          f"{100 * sum(picked) / max(1, sum(tot.values())):.1f}% of render I-fills -> {d}")


def compare(a):
    """Arms side by side: per document and window kind, medians and the internal RAM each arm took."""
    arms = {}
    for d in a.dirs:
        f = Path(d) / "results.json"
        if f.exists():
            for k, r in json.loads(f.read_text()).items():
                doc, arm = k.rsplit(".", 1)
                arms.setdefault(doc, {})[f"{Path(d).name}:{arm}"] = r
    print("| document | window | arm | M insn | CPU ms (CPI 1, 240 MHz) | I fills | D fills | WB | PSRAM total | "
          "flash fills | stall ms if quad | stall ms if octal | int RAM taken (B) |")
    print("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for doc, by in arms.items():
        first = by[next(iter(by))]
        base = next((x["int_free"] for x in first.get("psrt", []) if "open" in x), None)
        for kind in ("open", "repaint", "idle", "patch", "settle", "press", "drag", "release"):
            for arm, r in by.items():
                s = summary(r).get(kind)
                if not s:
                    continue
                opened = next((x for x in r["psrt"] if "open" in x), {})
                took = base - opened["int_free"] if base is not None and "int_free" in opened else None
                print(f"| {doc} | {kind} | {arm} | {s['icount'] / 1e6:.3f} | {s['cpu_ms']:.1f} | {s['ipf']} | {s['dpf']} | "
                      f"{s['wb']} | {s['fills']} | {s['ffills']} | {s['quad_ms'][0]:.2f}-{s['quad_ms'][1]:.2f} | "
                      f"{s['octal_ms'][0]:.2f}-{s['octal_ms'][1]:.2f} | {took if kind == 'open' else ''} |")


def report(a):
    res = json.loads((Path(a.out) / "results.json").read_text())
    for key, r in res.items():
        print(f"\n## {key} ({r['done']}) - " + " ".join(f"{k}={v}" for k, v in r["geo"]["sdkconfig"].items()))
        print("| window | n | drew | M insn (ICOUNT) | CPU ms @240 MHz CPI 1 | I fills | D fills | WB | all | worst | "
              "quad stall ms | octal stall ms |")
        print("|---|---|---|---|---|---|---|---|---|---|---|---|")
        for k, s in summary(r).items():
            print(f"| {k} | {s['n']} | {s['drew']} | {s['icount'] / 1e6:.3f} | {s['cpu_ms']:.2f} | {s['ipf']} | {s['dpf']} | {s['wb']} | "
                  f"{s['fills']} | {s['max_fills']} | {s['quad_ms'][0]:.2f}-{s['quad_ms'][1]:.2f} | "
                  f"{s['octal_ms'][0]:.2f}-{s['octal_ms'][1]:.2f} |")
        for x in r["psrt"]:
            if "lumilang_mem" in x or "open" in x or "int_free" in x:
                print("  ", json.dumps(x))
        if a.top:
            sites(r, a.top)


def sites(r, top):
    syms = Syms(Path(r["elf"]))
    trace = parse_trace(r["trace"])
    names = r["phase_names"]
    regions = classify(r, syms)
    for i, ph in enumerate(trace["phases"]):
        name = names[i] if i < len(names) else f"#{i}"
        if name == "boot":
            continue
        d = sorted(ph["d"], key=lambda x: -(x[2] + x[4]))[:top]
        it = {}
        for addr, pf, _ff in ph["i"]:
            f = syms.fn(addr)
            it[f] = it.get(f, 0) + pf
        print(f"\n### phase {name}: top data sites (PSRAM fills + write-backs), stride histogram "
              "[0, <=32, <=128, <=1K, <=64K, >64K]")
        det = syms.lines([x[0] for x in d])
        for x in d:
            print(f"  {x[2] + x[4]:>8} fills {x[2]:>8} wb {x[4]:>7} acc {x[1]:>9}  {list(x[5:])}  {det.get(x[0])}")
        print(f"### phase {name}: top icache functions (PSRAM fills)")
        for f, n in sorted(it.items(), key=lambda kv: -kv[1])[:top]:
            print(f"  {n:>8}  {f}")
        reg = {}
        for base, ifl, dfl, wb in ph["g"]:
            if base >= 0x42000000:
                reg["text"] = reg.get("text", 0) + ifl
                continue
            lo, hi = base, base + 4096
            share = {}
            for rn, spans in regions:
                ov = sum(max(0, min(hi, b) - max(lo, s)) for s, b in spans)
                if ov:
                    share[rn] = ov / 4096
            rest = max(0.0, 1 - sum(share.values()))
            for rn, fr in list(share.items()) + [("other_psram_heap", rest)]:
                reg[rn] = reg.get(rn, 0) + (dfl + wb) * fr
        print(f"### phase {name}: fills by region " + ", ".join(f"{k} {v:.0f}" for k, v in
                                                                sorted(reg.items(), key=lambda kv: -kv[1])))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], epilog=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("setup", help="build plugin-enabled QEMU and the cache plugin (full lab)")
    r = sub.add_parser("run", help="build the bench image and trace documents")
    r.add_argument("pairs", nargs="+")
    r.add_argument("--arm", choices="ABC", default="A")
    r.add_argument("--cmin", type=int, default=4096, help="arm C: smallest block placed internally")
    r.add_argument("--reserve", type=int, default=16384, help="internal bytes arm B/C never takes")
    r.add_argument("--track", action="store_true", help="log LumiLang's live blocks for region attribution")
    r.add_argument("--frag", action="append", help="sdkconfig fragment appended last (repeatable); own build dir")
    r.add_argument("--component", action="append", help="extra component dir (e.g. a linker fragment); own build dir")
    r.add_argument("--tag", help="name of the variant's build dir (default: from --frag/--component)")
    r.add_argument("--no-build", action="store_true")
    r.add_argument("--out", default="/tmp/psramtrace")
    r.add_argument("--timeout", type=int, default=3600)
    r.add_argument("--bucket", type=int, default=240000, help="time-series bucket, instructions (240k = 1 ms CPI 1)")
    for k, v in (("w", 480), ("h", 320), ("dpi", 150), ("band", 51), ("idle", 60), ("static", 5), ("settle", 10)):
        r.add_argument(f"--{k}", type=int, default=v)
    g = sub.add_parser("glass", help="build the octal bench image and per-arm bundles for a board on USB")
    g.add_argument("pairs", nargs="+")
    g.add_argument("--arms", nargs="+", default=["A", "B"], choices="ABC")
    g.add_argument("--cmin", type=int, default=4096)
    g.add_argument("--reserve", type=int, default=16384)
    g.add_argument("--track", action="store_true")
    g.add_argument("--no-build", action="store_true")
    g.add_argument("--out", default="/tmp/psramtrace-glass")
    for k, v in (("w", 480), ("h", 320), ("dpi", 150), ("band", 51), ("idle", 60), ("static", 5), ("settle", 10)):
        g.add_argument(f"--{k}", type=int, default=v)
    gd = sub.add_parser("glass-doc", help="glassdemo_doc.c: a document for the self-driving glass test image")
    gd.add_argument("doc")
    gd.add_argument("--out", default="/tmp/psramtrace-glassdoc")
    gr = sub.add_parser("glass-report", help="wall-time table from glass console logs (KEY[.runN].glass.log)")
    gr.add_argument("logs", nargs="+")
    t = sub.add_parser("timeline", help="boot a real image with the cache model; fills over time, console events placed")
    t.add_argument("--image", required=True, help="merged 16 MB flash.bin (quad PSRAM build)")
    t.add_argument("--sdkconfig", required=True, help="that build's sdkconfig (cache geometry)")
    t.add_argument("--seconds", type=int, default=300, help="wall seconds before QEMU is stopped")
    t.add_argument("--bucket", type=int, default=240000)
    t.add_argument("--events", default=r"wifi|nvs|NVS|flash|lcd|LCD|rgb|first|READY|frame|ota|mqtt|psram|spiram",
                   help="regex of console lines to place on the series")
    t.add_argument("--out", default="/tmp/psramtrace-timeline")
    il = sub.add_parser("iram-lf", help="fix (a): a linker-fragment component with the hottest functions in IRAM")
    il.add_argument("dir")
    il.add_argument("--out", default="/tmp/psramtrace", help="a run's results (A arm, --track not needed)")
    il.add_argument("--budget", type=int, default=16384, help="bytes of text")
    c = sub.add_parser("compare", help="arms side by side from several --out directories")
    c.add_argument("dirs", nargs="+", help="the first is the baseline the internal-RAM column is taken against")
    p = sub.add_parser("report", help="tables from --out's results.json")
    p.add_argument("--out", default="/tmp/psramtrace")
    p.add_argument("--top", type=int, default=0, help="also the top N sites per phase")
    a = ap.parse_args()
    {"setup": setup, "run": run, "report": report, "glass": glass, "glass-report": glass_report,
     "compare": compare, "timeline": timeline,
     "glass-doc": glass_doc, "iram-lf": iram_lf}[a.cmd](a)


if __name__ == "__main__":
    main()
