#!/usr/bin/env python3
"""Chain-loading end to end in QEMU (esp32c3, the 4 MB chain table): an app
hands over to the loader, which fetches the next app over the network and boots
it - from a url, through a download cut short, through a power cut mid-write,
and (a dev image) from retained broker chunks.

Full lab only (a NIC, the lab's broker identity and the operator credential):

    python3 panel/test/qemu_chainload.py [--work DIR] [--keep]

@req OTA-11
@req OTA-13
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
for tools_dir in ("panel/tools", "tools"):
    sys.path.insert(0, str(ROOT / tools_dir))
import espsim  # noqa: E402
import otaflash  # noqa: E402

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
            for i in range(0, len(data), 4096):
                dst.write(data[i:i + 4096])
                time.sleep(0.05)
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


HANDOVER = (r'@@CHAIN \{"stored":true', r"loader: installed ")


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
    return subprocess.Popen([sys.executable, "tools/otaflash.py", os.environ["MQTT_LINK_ID"], *args,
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


def by_url(apps):
    print("2. CHAIN from a url, over the broker", flush=True)
    rc, log, ok = chained(0, "--image", str(apps["v2"][0]), "--chain-url", ORIGIN + "app-v2.bin")
    check(ok and "chain loader" in log and "installed " + apps["v2"][1] in log, "the loader fetched, verified and installed it")
    check(rc == 0, "otaflash --chain-url saw the board come back on the new version")


def cut_download(apps):
    print("3. a download cut at 40 % is retried", flush=True)
    Serve.mode, Serve.cuts = "cut", 0
    rc, log, ok = chained(0, "--image", str(apps["v3"][0]), "--chain-url", ORIGIN + "app-v3.bin")
    check("the download stopped at" in log and "retrying in" in log, "the cut download failed and was retried")
    check(ok and rc == 0 and "installed " + apps["v3"][1] in log, "and the retry installed it")


def power_cut(apps):
    print("4. a power cut mid-write ends in the loader, which finishes the job", flush=True)
    Serve.mode = "slow"
    v4, ver4 = apps["v4"]
    sha = otaflash.hashlib.sha256(v4.read_bytes()).hexdigest()
    off = espsim.log_size()
    espsim.send(f"CHAIN src=url url={ORIGIN}app-v4.bin size={v4.stat().st_size} sha256={sha} version={ver4} "
                f"board={os.environ['MQTT_LINK_ID']}")
    _, ok = handovers(off, 1, 60)
    mid = espsim.wait_for(r"loader: 30%", 0, 240)
    check(ok and mid is not None, "the app handed over and the loader was part-way through the write")
    restart_qemu()                                  # the power cut: QEMU killed mid-write, the flash file as it was
    Serve.mode = "ok"
    log, ok = handovers(0, 1, 300)
    check(ok and "chain loader" in log and "order 1:" in log, "the board came back up in the loader, the order intact")
    _, fine = booted(0, ver4)
    check(fine, f"and booted {ver4} once it was written")


def by_topic(apps):
    print("5. a dev image takes the image from retained broker chunks", flush=True)
    rc, log, ok = chained(0, "--image", str(apps["v5"][0]), "--chain-topic")
    check(ok and rc == 0 and "installed " + apps["v5"][1] in log, "otaflash --chain-topic confirmed it")


def rollback(apps):
    print("6. an app that never confirms itself is rolled back to the loader, which says so", flush=True)
    ver5 = apps["v5"][1]
    off = espsim.log_size()
    espsim.send(f"CHAIN src=url url={ORIGIN}app-v5.bin version={ver5} board={os.environ['MQTT_LINK_ID']}")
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
    env = dict(os.environ, PLUG_LINK="openeth", PLUG_TABLE="chain", PANEL_STORE_ORIGIN=ORIGIN,
               PANEL_MQTT_OTA="1")

    run(sys.executable, "tools/chainload.py", "build", "esp32c3", "--dev", "--qemu", "-B", str(work / "loader"), env=env)
    _, v1 = build_app(work, "v1", env)
    flash = work / "flash.bin"
    run(sys.executable, "tools/chainload.py", "image", str(espsim.PANEL / "build"), str(work / "loader" / "chainload.bin"),
        "--nvs", str(nvs_image(work)), "-o", str(flash))
    apps = {v: build_app(work, v, env) for v in ("v2", "v3", "v4", "v5")}

    srv = http.server.ThreadingHTTPServer(("0.0.0.0", PORT), lambda *x: Serve(*x, directory=str(work)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    os.environ["SIM_FLASH"] = str(flash)
    espsim.FLASH_IMG = flash
    run("espsim", "stop")

    print("1. a fresh flash boots the app (blank otadata)", flush=True)
    run("espsim", "start")                          # truncates the serial log: offsets restart at 0
    off = 0
    text, ok = booted(off, v1)
    check(ok and "chain loader" not in text, f"booted {v1} without the loader")

    for step in (by_url, cut_download, power_cut, by_topic, rollback):
        step(apps)

    srv.shutdown()
    if not a.keep:
        run("espsim", "stop")
    print(f"qemu chainload: {'FAILED ' + str(len(fails)) if fails else 'ok'}", flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
