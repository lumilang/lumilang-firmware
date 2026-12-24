#!/usr/bin/env python3
"""Chain-loading end to end in QEMU (esp32c3, the 4 MB chain table), from a
first flash with the probe in the loader slot: CHAIN and an MQTT push are
refused while it is there, LOADER replaces it with otadata untouched, a power
cut mid-LOADER leaves the slot without an image and the app booting, and
otaflash then installs the loader and orders a chain update in one run. The loader then fetches the next
app from a url, through a download cut short, through a power cut mid-write,
and (a dev image) from retained broker chunks. Every image is signed with a throwaway key made in the work
directory; the loader refuses a replayed build numbered below the app it replaces and the NVS floor, then installs
a newer one (OTA-2).

Full lab only (a NIC, the lab's broker identity and the operator credential):

    python3 panel/test/qemu_chainload.py [--work DIR] [--keep]

@req OTA-11
@req OTA-13
@req OTA-15
@req OTA-2
"""
import argparse
import http.server
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
for tools_directory in ("panel/tools", "tools", "plugin"):
    sys.path.insert(0, str(ROOT / tools_directory))
import chainload  # noqa: E402
import espsim  # noqa: E402
import otaflash  # noqa: E402
import plugc  # noqa: E402

PORT = 8070
ORIGIN = f"http://10.0.2.2:{PORT}/"     # SLIRP's view of this pod; the images' compiled store origin
SET = ["launcher", "lumilang-remote", "mqtt-link"]   # the shipped set (plugin/flashable.json)
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def run(*cmd, env=None):
    subprocess.run(cmd, check=True, env=env, cwd=ROOT)


class Serve(http.server.SimpleHTTPRequestHandler):
    """The work dir over http. `mode`: ok, cut (the first request stops at 40 %), slow (4 KB per 50 ms)."""
    mode = "ok"
    cuts = 0

    def log_message(self, *a):
        pass

    def copyfile(self, src, dst):
        data = src.read()
        if Serve.mode == "cut" and Serve.cuts == 0:
            Serve.cuts += 1
            dst.write(data[:len(data) * 2 // 5])
            dst.flush()
            self.close_connection = True
            return
        if Serve.mode == "slow":
            try:
                for offset in range(0, len(data), 4096):
                    dst.write(data[offset:offset + 4096])
                    time.sleep(0.05)
            except (BrokenPipeError, ConnectionResetError):
                pass                                # the power cut steps kill QEMU mid-transfer
            return
        dst.write(data)


def nvs_image(work):
    """NVS as a provisioned board has it: the broker in kp.mqtt-link, and this board approved for a push."""
    e = os.environ
    rows = ["key,type,encoding,value", "kp.mqtt-link,namespace,,",
            f"uri,data,string,{e['MQTT_LINK_URI']}", f"id,data,string,{e['MQTT_LINK_ID']}",
            f"!pass,data,string,{e['MQTT_LINK_PASS']}"]
    if e.get("MQTT_LINK_CN"):
        rows.append(f"cn,data,string,{e['MQTT_LINK_CN']}")
    rows += ["ota,namespace,,", "push_ok,data,u8,1"]
    csv, out = work / "nvs.csv", work / "nvs.bin"
    csv.write_text("\n".join(rows) + "\n")
    gen = Path(e["IDF_PATH"]) / "components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py"
    try:
        run(sys.executable, str(gen), "generate", str(csv), str(out), "0x6000")
    finally:
        csv.unlink()
    return out


def build_app(work, v, env):
    run("touch", "panel/CMakeLists.txt")            # PROJECT_VER is read at configure time
    run("espsim", "build", *SET, env=dict(env, PLUG_BUILD=v))
    app = work / f"app-{v}.bin"
    shutil.copy2(espsim.PANEL / "build" / "panel.bin", app)
    ver = otaflash.describe(app.read_bytes())["version"]
    check(ver.endswith("." + v), f"app {v} built as {ver}")
    return app, ver


HANDOVER = (r'@@CHAIN \{"stored":true', r"loader: installed ", r"three attempts failed and the app is intact")


def restart_qemu():
    """A cold reset. QEMU's esp32c3 keeps code it translated across a software reset, so a restart into a
    different image runs the old one's code; each handover is therefore a fresh QEMU on the same flash file."""
    run("espsim", "stop")
    run("espsim", "start")


def handovers(off, n, timeout=600):
    """Follow n restarts into another image (app to loader, loader to app), each as a cold reset in the 1.5 s
    the image waits before restarting. Returns the serial text seen; the log restarts at 0 after each."""
    seen, end = "", time.time() + timeout
    while n and time.time() < end:
        text = espsim.log_since(off)
        hit = next((m for m in HANDOVER if re.search(m, text)), None)
        if hit:
            seen += text
            restart_qemu()
            off, n = 0, n - 1
        time.sleep(0.05)
    return seen + espsim.log_since(off), n == 0


def otaflash_start(since, *args):
    espsim.wait_for(r'@@MQTT \{"up":true', since, 120)    # ordered over the broker: the link of this boot first
    return subprocess.Popen([sys.executable, "tools/otaflash.py", espsim.panel_ident(), *args,
                             "--health-wait", "90", "--confirm-timeout", "420"], cwd=ROOT,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def chained(since, *args):
    """otaflash orders, the board hands over twice, otaflash confirms. (exit code, serial text, ok handovers)"""
    p = otaflash_start(since, *args)
    text, ok = handovers(espsim.log_size(), 2)
    out, _ = p.communicate(timeout=600)
    print(out[-2500:], flush=True)
    return p.returncode, text, ok


def booted(off, ver, timeout=240):
    text = espsim.wait_for(r"@@READY", off, timeout) or ""
    return text, ver in text


def slot(flash, label):
    """The bytes of one partition in the flash file, by the table at 0x8000."""
    blob = flash.read_bytes()
    _, _, offset, size = chainload.table(blob[0x8000:0x9000])[label]
    return blob[offset:offset + size]


def report(off):
    """The bare CHAIN report: what the loader slot holds, by the board's own reading."""
    espsim.send("CHAIN")
    text = espsim.wait_for(r'@@CHAIN \{"layout".*\}', off, 20) or ""
    found = re.search(r'"loader":"([^"]*)","loader_version":"([^"]*)"', text)
    return found.groups() if found else (None, None)


def loader_order(loader):
    blob = loader.read_bytes()
    return (f"src=url url={ORIGIN}loader/chainload.bin size={len(blob)} sha256={otaflash.hashlib.sha256(blob).hexdigest()} "
            f"version={otaflash.describe(blob)['version']} board={espsim.panel_ident()}")


def probe_slot(apps, flash, loader):
    print("2. with the probe in the loader slot, CHAIN is refused and the board says why", flush=True)
    off = espsim.log_size()
    check(report(off)[0] == "board-probe", "the board reports board-probe in its loader slot")
    version = apps["v2"][1]
    espsim.send(f"CHAIN src=url url={ORIGIN}app-v2.bin version={version} board={espsim.panel_ident()}")
    text = espsim.wait_for(r"@@ERR CHAIN[^\n]*\n", off, 20) or ""      # the whole line: the log grows a byte at a time
    check("holds board-probe, not the loader" in text, "CHAIN refused, naming the probe")


def push_refused(apps, flash, loader):
    print("2b. an MQTT push is refused on the chain table, and no slot changes", flush=True)
    before = slot(flash, "app"), slot(flash, "loader")
    off = espsim.log_size()
    push = otaflash_start(off, "--image", str(apps["v1"][0]))
    text = espsim.wait_for(r"this board chain-loads[^\n]*\n", off, 120) or ""
    push.kill()
    push.communicate()
    check("its other slot is the loader" in text, "the board refused the begin, naming the loader")
    check((slot(flash, "app"), slot(flash, "loader")) == before, "the app and loader slots are byte for byte what they were")


def loader_install(apps, flash, loader):
    print("3. LOADER replaces the probe in the loader slot, otadata untouched", flush=True)
    espsim.wait_for(r'@@MQTT \{"up":true', 0, 120)       # the link is up, so LOADER finds a network
    before = slot(flash, "otadata")
    off = espsim.log_size()
    espsim.send("LOADER " + loader_order(loader))
    text = espsim.wait_for(r"loader install: .* is in the loader slot|loader install failed", off, 300) or ""
    version = otaflash.describe(loader.read_bytes())["version"]
    check("is in the loader slot" in text, "the panel wrote and verified the loader")
    check(report(espsim.log_size()) == ("chainload", version), f"the board reports chainload {version} there")
    check(slot(flash, "loader")[:len(loader.read_bytes())] == loader.read_bytes(), "the slot holds the loader's bytes")
    check(slot(flash, "otadata") == before, "otadata is byte for byte what it was")


def loader_power_cut(apps, flash, loader):
    print("4. a power cut mid-LOADER leaves the slot with no image, and the app boots from ota_0", flush=True)
    before = slot(flash, "otadata")
    Serve.mode = "slow"
    off = espsim.log_size()
    espsim.send("LOADER " + loader_order(loader))
    mid = espsim.wait_for(r"loader install: 30%", off, 120)
    restart_qemu()                                  # the power cut: QEMU killed mid-write, the flash file as it was
    Serve.mode = "ok"
    text, fine = booted(0, apps["v1"][1])
    check(mid is not None and fine and "chain loader" not in text, f"cut part-way, and {apps['v1'][1]} booted")
    check(slot(flash, "loader")[0] == 0xFF, "the loader slot holds no image header")
    check(report(espsim.log_size())[0] == "empty", "the board reports its loader slot empty")
    check(slot(flash, "otadata") == before, "otadata is byte for byte what it was")


def by_url(apps, flash, loader):
    print("5. otaflash installs the missing loader, then orders a chain update from a url", flush=True)
    before = slot(flash, "otadata")
    exit_code, log, ok = chained(0, "--image", str(apps["v2"][0]), "--chain-url", ORIGIN + "app-v2.bin",
                                 "--loader-url", ORIGIN + "loader/chainload.bin", "--loader-image", str(loader))
    check("loader install: " in log and "is in the loader slot" in log, "otaflash sent LOADER first and it installed")
    check(ok and "chain loader" in log and "installed " + apps["v2"][1] in log, "the new loader fetched, verified and installed the app")
    check(exit_code == 0, "otaflash --chain-url saw the board come back on the new version")
    check(slot(flash, "otadata") != before, "otadata did change once CHAIN ordered the loader (the comparison sees a write)")


def cut_download(apps, flash, loader):
    print("6. a download cut at 40 % is retried", flush=True)
    Serve.mode, Serve.cuts = "cut", 0
    rc, log, ok = chained(0, "--image", str(apps["v3"][0]), "--chain-url", ORIGIN + "app-v3.bin")
    check("the download stopped at" in log and "retrying in" in log, "the cut download failed and was retried")
    check(ok and rc == 0 and "installed " + apps["v3"][1] in log, "and the retry installed it")


def power_cut(apps, flash, loader):
    print("7. a power cut mid-write ends in the loader, which finishes the job", flush=True)
    Serve.mode = "slow"
    v4, ver4 = apps["v4"]
    sha = otaflash.hashlib.sha256(v4.read_bytes()).hexdigest()
    off = espsim.log_size()
    espsim.send(f"CHAIN src=url url={ORIGIN}app-v4.bin size={v4.stat().st_size} sha256={sha} version={ver4} "
                f"board={espsim.panel_ident()}")
    _, ok = handovers(off, 1, 60)
    mid = espsim.wait_for(r"loader: 30%", 0, 240)
    check(ok and mid is not None, "the app handed over and the loader was part-way through the write")
    restart_qemu()                                  # the power cut: QEMU killed mid-write, the flash file as it was
    Serve.mode = "ok"
    log, ok = handovers(0, 1, 300)
    check(ok and "chain loader" in log and "order 1:" in log, "the board came back up in the loader, the order intact")
    _, fine = booted(0, ver4)
    check(fine, f"and booted {ver4} once it was written")


def by_topic(apps, flash, loader):
    print("8. a dev image takes the image from retained broker chunks", flush=True)
    rc, log, ok = chained(0, "--image", str(apps["v5"][0]), "--chain-topic")
    check(ok and rc == 0 and "installed " + apps["v5"][1] in log, "otaflash --chain-topic confirmed it")


def stamped(apps, name, number):
    """v5 copied to app-<name>.bin as version <stem>.<name> with build `number`, signed again with the throwaway key."""
    work = apps["v5"][0].parent
    scratch = work / "stamp"
    (scratch / "build").mkdir(parents=True, exist_ok=True)
    shutil.copy2(apps["v5"][0], plugc.app_bin(scratch))
    version = apps["v5"][1].rsplit(".", 1)[0] + "." + name
    plugc.stamp_version(plugc.app_bin(scratch), version, number)
    plugc.sign(scratch, os.environ["PANEL_OTA_KEY"])
    shutil.move(plugc.app_bin(scratch), work / f"app-{name}.bin")
    apps[name] = work / f"app-{name}.bin", version
    return version


def order(apps, name):
    espsim.send(f"CHAIN src=url url={ORIGIN}app-{name}.bin version={apps[name][1]} board={espsim.panel_ident()}")


def installed_and_kept(apps, name, off):
    """Two handovers into `name`, then its confirmation: the loader boots no app still on probation after a refusal."""
    log, ok = handovers(off, 2, 300)
    _, fine = booted(0, apps[name][1])
    kept = espsim.wait_for(r"this image works", 0, 300) is not None
    return log, ok and fine and kept


def build_floor(apps, flash, loader):
    print("9. the loader refuses a replayed build numbered below the app it replaces, then installs a newer one", flush=True)
    for name, number in (("f200", 200), ("f100", 100), ("f201", 201), ("f202", 202)):
        stamped(apps, name, number)
    off = espsim.log_size()
    order(apps, "f200")
    _, ok = installed_and_kept(apps, "f200", off)
    check(ok, "f200, signed and numbered 200, installed over build 0 and confirmed")
    before, running = slot(flash, "app"), espsim.log_since(0)
    off = espsim.log_size()
    order(apps, "f100")
    log, ok = handovers(off, 2, 400)
    check("build floor raised to 200" in running + log, "f200 kept its own number as the NVS floor")
    check(ok and "build 100 was built before the newest image this panel ran (200)" in log,
          "the loader refused f100 by its build number, three times, and booted the app again")
    check(slot(flash, "app") == before, "the app slot is byte for byte what it was")
    _, fine = booted(0, apps["f200"][1])
    check(fine, "and f200 is running again")
    off = espsim.log_size()
    order(apps, "f201")
    log, ok = installed_and_kept(apps, "f201", off)
    check(ok and "installed " + apps["f201"][1] in log, "f201, numbered above the floor, installs and is confirmed")


def rollback(apps, flash, loader):
    print("10. an app that never confirms itself is rolled back to the loader, which says so", flush=True)
    off = espsim.log_size()
    order(apps, "f202")
    _, ok = handovers(off, 2, 300)
    espsim.wait_for(r"@@READY", 0, 240)
    restart_qemu()                                  # killed on probation, before panel_ota_confirm()
    text = espsim.wait_for(r"failed its probation", 0, 120) or ""
    check(ok and "rolled back" in text, "the bootloader returned to the loader and it reported the rollback")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--work", default="/tmp/qemu_chainload")
    ap.add_argument("--keep", action="store_true", help="leave the emulator running at the end")
    a = ap.parse_args()
    for k in ("MQTT_LINK_URI", "MQTT_LINK_ID", "MQTT_LINK_PASS", "MQTT_HOST", "MQTT_USERNAME"):
        if not os.environ.get(k):
            sys.exit(f"qemu_chainload: {k} is not set - a full lab's login shell has it (lab skill)")
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    key = work / "throwaway.pem"
    if not key.exists():
        run("openssl", "genrsa", "-out", str(key), "3072")
    os.environ["PANEL_OTA_KEY"] = key.read_text()     # never the lab's dev key; otaflash inherits it too
    os.environ.pop("PANEL_OTA_DEV_KEY", None)
    env = dict(os.environ, PLUG_LINK="openeth", PLUG_TABLE="chain", PANEL_STORE_ORIGIN=ORIGIN,
               PANEL_MQTT_OTA="1", PANEL_SIM_BROKER="1")

    run(sys.executable, "tools/chainload.py", "build", "esp32c3", "--dev", "--qemu", "-B", str(work / "loader"), env=env)
    loader = work / "loader" / "chainload.bin"
    probe = work / "probe"
    run("bash", "-c", f'. "$IDF_PATH/export.sh" >/dev/null 2>&1 && idf.py -C probe -B "{probe}" '
        f'-DSDKCONFIG="{probe}/sdkconfig" -DIDF_TARGET=esp32c3 build >/dev/null')
    apps = {"v1": build_app(work, "v1", env)}
    flash = work / "flash.bin"
    run(sys.executable, "tools/chainload.py", "image", str(espsim.PANEL / "build"), str(probe / "board-probe.bin"),
        "--nvs", str(nvs_image(work)), "-o", str(flash))
    apps.update({name: build_app(work, name, env) for name in ("v2", "v3", "v4", "v5")})

    srv = http.server.ThreadingHTTPServer(("0.0.0.0", PORT), lambda *x: Serve(*x, directory=str(work)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    os.environ["SIM_FLASH"] = str(flash)
    espsim.FLASH_IMG = flash
    run("espsim", "stop")

    print("1. a fresh flash boots the app (blank otadata)", flush=True)
    run("espsim", "start")                          # truncates the serial log: offsets restart at 0
    off = 0
    text, ok = booted(off, apps["v1"][1])
    check(ok and "chain loader" not in text, f"booted {apps['v1'][1]} without the loader")

    for step in (probe_slot, push_refused, loader_install, loader_power_cut, by_url, cut_download, power_cut, by_topic,
                 build_floor, rollback):
        step(apps, flash, loader)

    srv.shutdown()
    if not a.keep:
        run("espsim", "stop")
    print(f"qemu chainload: {'FAILED ' + str(len(fails)) if fails else 'ok'}", flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
