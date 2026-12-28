#!/usr/bin/env python3
"""chainload - build the chain loader, hold it to its budget, place it.

    python3 tools/chainload.py build <chip> [--dev] [--qemu] [-B dir]
    python3 tools/chainload.py parts <flash-parts-dir> <chainload.bin>
    python3 tools/chainload.py image <app-build-dir> <chainload.bin|probe.bin> -o flash.bin [--nvs nvs.bin]

build: loader/ for one chip; refuses an image over OTA-12's budget or within
16 KiB of the size where signing adds a 64 KiB step, one that links LVGL, and
a release image (no --dev) carrying the broker-topic path (OTA-13). With PANEL_OTA_KEY set, a chip plugc signs for is built to check signatures and signed.
parts: adds the loader to a published flash-parts dir's flasher_args.json at
the `loader` slot its own partition table names, so the page writes it.
image: one 4 MB flash image (bootloader, table, app, the `loader` slot's
image, optional NVS) for QEMU; otadata stays blank, which boots the app. The
slot takes the loader, or the probe a combined first flash leaves there.
Exit 0 done, 1 refused, 2 usage.

@req OTA-11 @req OTA-12 @req OTA-13 @req OTA-15
"""
import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "plugin"))
from plugc import SIGN_CHIPS  # noqa: E402  the panel's own rule: a loader is signed where its app is

LOADER = ROOT / "loader"
BUDGET = 917504            # OTA-12: the 0xF0000 slot less 64 KiB
FLASH = 4 * 1024 * 1024
# A signed image is padded to 64 KiB and gains a 4 KiB signature sector, so code past this moves it a whole step up.
CODE_STEP = (BUDGET - 4096) // 65536 * 65536
CODE_MARGIN = 16 * 1024
TOPIC_SYMBOLS = ("chain_chunk_topic", "chain_order_chunks", "link_fetch_topic")
DISPLAY_SYMBOLS = ("lv_init", "esp_lcd_new_panel_io_spi", "lv_display_create")


def refuse(msg):
    print(f"refused: {msg}", file=sys.stderr)
    sys.exit(1)


# Not a login shell: a lab's profile exports PANEL_MQTT_OTA=1, which would undo a release build's env.
def idf(cmd, env=None):
    r = subprocess.run(["bash", "-c", f'. "$IDF_PATH/export.sh" >/dev/null 2>&1 && {cmd}'], env=env)
    if r.returncode:
        refuse(f"`{cmd}` failed (above)")


def symbols(elf, env):
    nm = "riscv32-esp-elf-nm" if env["CHAIN_CHIP"] in ("esp32c3", "esp32c6", "esp32h2") \
        else f"xtensa-{env['CHAIN_CHIP']}-elf-nm"
    r = subprocess.run(["bash", "-c", f'. "$IDF_PATH/export.sh" >/dev/null 2>&1 && {nm} -C "{elf}"'],
                       capture_output=True, text=True)
    if r.returncode:
        refuse(f"{nm} could not read {elf}: {r.stderr.strip()}")
    return {line.split()[-1] for line in r.stdout.splitlines() if line.strip()}


def sign(app, key):
    fd, pem = tempfile.mkstemp(suffix=".pem")
    try:
        os.write(fd, (key + "\n").encode())
        os.close(fd)
        unsigned = app.with_name(app.stem + ".unsigned.bin")
        shutil.copy2(app, unsigned)
        idf(f'espsecure.py sign_data --version 2 --keyfile "{pem}" --output "{app}" "{unsigned}" '
            f'&& espsecure.py verify_signature --version 2 --keyfile "{pem}" "{app}"')
        unsigned.unlink()
    finally:
        os.unlink(pem)


def image_bytes(app):
    """The image proper: the bootloader's view less the zero-address segment esptool adds to pad a signed image to 64 KiB."""
    blob = app.read_bytes()
    end, used = 24, 24
    for _ in range(blob[1]):
        load, size = struct.unpack_from("<II", blob, end)
        end += 8 + size
        used += 0 if load == 0 else 8 + size
    return (used + 1 + 15) // 16 * 16 + (32 if blob[23] else 0)


def gates(a, app, elf, env):
    """The budget, no display, and the topic path present exactly in a dev build. @req OTA-12 @req OTA-13"""
    size = app.stat().st_size
    syms = symbols(elf, env)
    shown = sorted(syms & set(DISPLAY_SYMBOLS))
    topic = sorted(syms & set(TOPIC_SYMBOLS))
    if shown:
        refuse(f"the loader links a display ({', '.join(shown)}), which it must never carry")
    if not a.dev and topic:
        refuse(f"a release loader carries the broker-topic path ({', '.join(topic)}); build it without PANEL_MQTT_OTA")
    if a.dev and not topic:
        refuse("a --dev loader has no broker-topic path: PANEL_MQTT_OTA did not reach the build")
    code = image_bytes(app)
    if code > CODE_STEP - CODE_MARGIN:
        refuse(f"the loader image is {code} bytes, {CODE_STEP - code} short of {CODE_STEP}, where signing adds 64 KiB; "
               f"trim it to keep {CODE_MARGIN} bytes spare")
    if size > BUDGET:
        refuse(f"the loader is {size} bytes, over its {BUDGET}-byte budget; trim it before it outgrows its slot")
    return size


def cmd_build(a):
    out = Path(a.B or f"/tmp/chainload-{a.chip}{'-dev' if a.dev else ''}{'-qemu' if a.qemu else ''}").resolve()
    env = dict(os.environ, CHAIN_CHIP=a.chip)
    env.pop("PANEL_MQTT_OTA", None)
    if a.dev:
        env["PANEL_MQTT_OTA"] = "1"
    key = (env.get("PANEL_OTA_KEY") or "").strip() if a.chip in SIGN_CHIPS else ""
    frags = ["sdkconfig.defaults"] + (["sdkconfig.qemu"] if a.qemu else []) \
        + ([str(ROOT / "panel" / "sdkconfig.signed")] if key else [])
    app = out / "chainload.bin"
    for stale in (app, out / ".bin_timestamp"):   # signing appends, and only a missing stamp makes IDF write the bin again
        stale.unlink(missing_ok=True)
    idf(f'idf.py -C "{LOADER}" -B "{out}" -DSDKCONFIG="{out}/sdkconfig" -DIDF_TARGET={a.chip} '
        f'-DSDKCONFIG_DEFAULTS="{";".join(frags)}" build', env)
    if key:
        sign(app, key)
    size = gates(a, app, out / "chainload.elf", env)
    flavour = "".join(f" {f}" for f, on in (("dev", a.dev), ("qemu", a.qemu), ("signed", key)) if on)
    print(f"chainload {a.chip}{flavour}: {size} bytes, budget {BUDGET}, {BUDGET - size} to spare -> {app}")


def table(blob):
    out = {}
    for i in range(0, len(blob) - 31, 32):
        e = blob[i:i + 32]
        if struct.unpack_from("<H", e, 0)[0] != 0x50AA:
            break
        off, size = struct.unpack_from("<II", e, 4)
        out[e[12:28].split(b"\0")[0].decode()] = (e[2], e[3], off, size)
    return out


def slot(tab, label, need):
    if label not in tab or tab[label][0] != 0:
        refuse(f"the partition table has no app slot `{label}`: not a chain-load table")
    _, _, off, size = tab[label]
    if need > size:
        refuse(f"{need} bytes do not fit `{label}` ({size})")
    return off


def cmd_parts(a):
    d, loader = Path(a.dir), Path(a.loader)
    tab = table((d / "partition_table" / "partition-table.bin").read_bytes())
    off = slot(tab, "loader", loader.stat().st_size)
    spec = json.loads((d / "flasher_args.json").read_text())
    shutil.copy2(loader, d / "chainload.bin")
    spec["flash_files"][f"{off:#x}"] = "chainload.bin"
    spec["chainload"] = {"offset": f"{off:#x}", "file": "chainload.bin"}
    (d / "flasher_args.json").write_text(json.dumps(spec, indent=4) + "\n")
    print(f"chainload.bin at {off:#x} in {d}")


def cmd_image(a):
    b = Path(a.build)
    spec = json.loads((b / "flasher_args.json").read_text())
    tab = table((b / "partition_table" / "partition-table.bin").read_bytes())
    img = bytearray(b"\xff" * FLASH)

    def put(off, data):
        img[off:off + len(data)] = data
    for off, rel in spec["flash_files"].items():
        put(int(off, 16), (b / rel).read_bytes())
    loader = Path(a.loader).read_bytes()
    put(slot(tab, "loader", len(loader)), loader)
    project = loader[80:112].split(b"\0")[0].decode(errors="replace")   # esp_app_desc_t.project_name
    if a.nvs:
        _, _, off, size = tab["nvs"]
        nvs = Path(a.nvs).read_bytes()
        if len(nvs) > size:
            refuse(f"the NVS image is {len(nvs)} bytes and `nvs` is {size}")
        put(off, nvs)
    Path(a.o).write_bytes(img)
    print(f"{a.o}: {len(spec['flash_files'])} build parts, {project} in the loader slot at {tab['loader'][2]:#x}"
          f"{', nvs' if a.nvs else ''}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = p.add_subparsers(dest="cmd", required=True)
    b = s.add_parser("build")
    b.add_argument("chip")
    b.add_argument("--dev", action="store_true", help="PANEL_MQTT_OTA: with the broker-topic source")
    b.add_argument("--qemu", action="store_true", help="openeth instead of Wi-Fi")
    b.add_argument("-B")
    b.set_defaults(fn=cmd_build)
    t = s.add_parser("parts")
    t.add_argument("dir")
    t.add_argument("loader")
    t.set_defaults(fn=cmd_parts)
    i = s.add_parser("image")
    i.add_argument("build")
    i.add_argument("loader")
    i.add_argument("-o", required=True)
    i.add_argument("--nvs")
    i.set_defaults(fn=cmd_image)
    a = p.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
