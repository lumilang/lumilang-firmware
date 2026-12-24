#!/usr/bin/env python3
"""A push to a panel whose apps hold its internal RAM, on QEMU esp32s3 without PSRAM, its log session over TLS.

    python3 panel/test/qemu_ota_starved.py [--work DIR] [--no-build] [--expect-fail] [--rounds N [--free]]

One PANEL_SIM build (launcher, mqtt-link, the OpenCores NIC). Brokers on this lab's loopback: plain for mqtt-link and
tools/otaflash.py, TLS (a throwaway CA) for the log session that takes the push, one record a publish. HOLDRAM leaves
free holes too small for a record of otaflash's chunk (it stands for the apps). Checks (OTA-23):
1. the push stops, the panel restarts once with no app started, otaflash sends again and the image installs;
2. that image, on probation, is kept although its apps take the RAM back once its broker session is up;
3. after a power cycle a push with the RAM free is received where it is, with no restart, and kept.
--expect-fail: an image from before OTA-23 never installs the first push. --rounds N: N pushes in a row, each onto the
image the round before kept, until N were installed and kept (whether a board ever goes quiet after 100 %); --free
pushes with the RAM free. A round in which QEMU's process ends or its console goes quiet for a minute is
counted apart, with the emulator's threads and both cores' program counters in --work, and run again on a fresh flash.
A tinylab or a full lab.
OTA_STARVED_PORT (default 18861, and the one after it) lets runs side by side each build and serve their own.
Exit 0 when every check passed.

@req OTA-23
"""
import argparse
import asyncio
import os
import re
import shutil
import socket
import ssl
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "panel" / "test"), str(ROOT / "plugin")]
from mqtt_router import Router  # noqa: E402
from qemu_python import Panel, merged  # noqa: E402  - the QEMU esp32s3 console harness
import plugc  # noqa: E402

PLAIN = int(os.environ.get("OTA_STARVED_PORT", "18861"))
TLS = PLAIN + 1
NAME = "starved.test"
SET = "otastarved" + ("" if PLAIN == 18861 else str(PLAIN))   # a build per port: the broker address is built in
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET / "build"
HOLES = "HOLDRAM 1536 8"        # below a 2 KB record, above an Ethernet frame
RESTART = r"restarting to receive"
NOWHERE = "http://10.0.2.2:9/"   # a store and firmware site nobody serves: this test pushes
KEPT = "cancelling the rollback"
MONITOR = Path(f"/tmp/qemu_ota_starved-{PLAIN}.monitor")
# One host thread for both cores (QEMU's -accel tcg,thread=): with one each, QEMU stopped ("Bad ram pointer"), a
# peripheral read faulted or the console went quiet in about half the rounds, on main too; OTA_STARVED_TCG=multi for that.
THREADS = os.environ.get("OTA_STARVED_TCG", "single")
EMULATOR_STOPPED = r"^qemu-system-xtensa: "
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def certificates(work):
    """A throwaway CA and a server certificate for NAME: (ca, certificate, key)."""
    ca, key, certificate = work / "ca.crt", work / "server.key", work / "server.crt"
    extensions = work / "server.ext"
    extensions.write_text(f"subjectAltName=DNS:{NAME}\n")

    def openssl(*arguments):
        subprocess.run(["openssl", *map(str, arguments)], check=True, capture_output=True)

    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=starved test CA",
            "-keyout", work / "ca.key", "-out", ca)
    openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", f"/CN={NAME}", "-keyout", key, "-out", work / "server.csr")
    openssl("x509", "-req", "-in", work / "server.csr", "-CA", ca, "-CAkey", work / "ca.key", "-CAcreateserial",
            "-days", "2", "-extfile", extensions, "-out", certificate)
    return ca, certificate, key


async def whole_packets(reader, writer):
    """MQTT packets from the broker, one write each, so each publish is a TLS record of its own, as mosquitto sends."""
    while True:
        head = await reader.readexactly(1)
        length, shift, sizes = 0, 0, b""
        while True:
            byte = await reader.readexactly(1)
            sizes += byte
            length |= (byte[0] & 127) << shift
            shift += 7
            if not byte[0] & 128:
                break
        writer.write(head + sizes + await reader.readexactly(length))
        await writer.drain()


async def copy(reader, writer):
    while data := await reader.read(4096):
        writer.write(data)
        await writer.drain()


async def front(board_reader, board_writer):
    broker_reader, broker_writer = await asyncio.open_connection("127.0.0.1", PLAIN)
    directions = [asyncio.create_task(whole_packets(broker_reader, board_writer)),
                  asyncio.create_task(copy(board_reader, broker_writer))]
    done, pending = await asyncio.wait(directions, return_when=asyncio.FIRST_COMPLETED)
    for task in pending:
        task.cancel()
    for task in done:
        task.exception()   # a dropped session is what the test is about
    board_writer.close()
    broker_writer.close()


def serve_tls(certificate, key):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, key)

    async def forever():
        server = await asyncio.start_server(front, "127.0.0.1", TLS, ssl=context)
        async with server:
            await server.serve_forever()

    threading.Thread(target=asyncio.run, args=(forever(),), daemon=True).start()


def environment(**extra):
    """The caller's environment without any broker or signing setting a lab gives its builds."""
    kept = {name: value for name, value in os.environ.items()
            if not name.startswith(("PANEL_", "MQTT_", "PLUG_LINK"))}
    kept.update(extra)
    return kept


def build(ca):
    plain, tls = f"mqtt://10.0.2.2:{PLAIN}", f"mqtts://10.0.2.2:{TLS}"
    shutil.rmtree(BUILD.parent, ignore_errors=True)   # CMake reads the environment once
    subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                    "--name", SET], cwd=ROOT, check=True,
                   env=environment(PANEL_SIM="1", PANEL_PSRAM="0", PLUG_LINK="openeth", PANEL_OTA_KEY="",
                                   PANEL_STORE_ORIGIN=NOWHERE, PANEL_FIRMWARE_ORIGIN=NOWHERE,
                                   PANEL_MQTT_OTA="1", PANEL_MQTT_URI=tls, PANEL_MQTT_USER="starved",
                                   PANEL_MQTT_PASS="bench", PANEL_MQTT_CA=str(ca), PANEL_MQTT_CN=NAME,
                                   MQTT_LINK_URI=plain, MQTT_LINK_ID="starved", MQTT_LINK_PASS="bench",
                                   MQTT_LINK_HEALTH_S="5"))


def stamped(work, label):
    path = work / f"app-{label}.bin"
    shutil.copy2(BUILD / "panel.bin", path)
    stem = path.read_bytes()[plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    plugc.stamp_version(path, f"{stem}.{label}")
    return path, f"{stem}.{label}"


def otaflash(identity, *arguments):
    """tools/otaflash.py against the plain broker: (exit status, its output)."""
    ran = subprocess.run([sys.executable, str(ROOT / "tools" / "otaflash.py"), identity, *arguments], cwd=ROOT,
                         env=environment(MQTT_HOST="127.0.0.1", MQTT_PORT=str(PLAIN), MQTT_USERNAME="server",
                                         MQTT_PASSWORD="bench"),
                         capture_output=True, text=True, timeout=900)
    return ran.returncode, ran.stdout + ran.stderr


def push(board, identity, image):
    """The push, and the console lines the panel wrote during it."""
    start = len(board.log)
    # --image takes the flag whatever the RAM: otaflash cannot read which plugins bytes it did not compose hold
    status, output = otaflash(identity, "--image", str(image), "--target", "esp32s3", "--timeout", "40",
                              "--confirm-timeout", "180", "--i-can-power-cycle-this-board")
    board.drain(5)
    for line in output.splitlines():
        if status or re.search(r"refused|aborted|installed|confirmed|otaflash:|again|stopped|board runs|PLUGLIST", line):
            print(f"      {line.strip()[:200]}", flush=True)
    return status, board.log[start:]


def seen(lines, pattern):
    return [line for line in lines if re.search(pattern, line)]


def hold(board, verb):
    board.send(verb)
    answer = board.wait(r"@@HOLDRAM ", 60)
    print(f"      {verb}: {answer}", flush=True)
    return answer is not None


def wait_for_receiver(broker, identity, timeout=120):
    wanted = f"disp/{identity}/dn/ota/+"
    deadline = time.time() + timeout
    while time.time() < deadline:
        with broker.lock:
            if any(topic == wanted for _, topic in broker.subscribers):
                return True
        time.sleep(1)
    return False


def attempt(board, identity, work, label):
    """One push: (otaflash exit, version, restarts to receive, whether the boot after the restart started no app,
    whether the image installed)."""
    image, version = stamped(work, label)
    status, lines = push(board, identity, image)
    restarts = seen(lines, RESTART)
    after = lines[lines.index(restarts[0]):] if restarts else []
    boot = next((index for index, line in enumerate(after) if re.search(rf"image {re.escape(version)},", line)),
                len(after))
    quiet = bool(seen(after[:boot], r"receiving only")) and not seen(after[:boot], r"@@PLUG \{")
    return status, version, len(restarts), quiet, status == 0 and bool(seen(lines, rf"image {re.escape(version)},"))


def starved_push(board, identity, work, label, expect_fail=False):
    """Check 1: a push onto held RAM restarts the panel once, with no app, and installs. True once installed."""
    check(hold(board, HOLES), "the apps' RAM is held")
    status, version, restarts, quiet, installed = attempt(board, identity, work, label)
    if expect_fail:
        check(not installed and not restarts, f"an image from before OTA-23 never installs it (otaflash exit {status})")
        return False
    check(restarts == 1, f"the panel restarted to receive once ({restarts})")
    check(quiet, "that boot started no app")
    check(installed, f"and the push installed {version} (otaflash exit {status})")
    return installed


def emulator_stopped(board):
    """QEMU's process gone: a reset of the guest restarts it in place, so only QEMU itself ends it."""
    return board.process.poll() is not None


def quiet_for(board, seconds):
    """Whether the console said nothing for <seconds>."""
    count = len(board.log)
    board.drain(seconds)
    return len(board.log) == count


def emulator_state(board, path):
    """Host CPU QEMU's threads spent in five seconds, their kernel wait, and both cores' program counters at its start and
    end (QEMU's monitor, one connection), into <path>; the ticks."""
    tasks = Path(f"/proc/{board.process.pid}/task")
    def ticks():
        spent = {}
        for task in tasks.iterdir():
            try:   # a thread may end between the listing and the read
                spent[task.name] = sum(int(field) for field in (task / "stat").read_text().rsplit(")", 1)[1].split()[11:13])
            except OSError:
                pass
        return spent
    def ask(connection, command):
        connection.sendall(command.encode() + b"\n")
        answer, deadline = b"", time.time() + 10
        while time.time() < deadline and answer.count(b"(qemu)") < 1:
            try:
                answer += connection.recv(65536)
            except (TimeoutError, OSError):
                break
        return answer.decode(errors="replace")
    counters = ""
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(10)
        try:
            connection.connect(str(MONITOR))
            ask(connection, "")   # the banner and first prompt
            counters, before = ask(connection, "info registers -a"), ticks()
            time.sleep(5)
            counters += "\n---\n" + ask(connection, "info registers -a")
        except OSError as error:
            before, counters = ticks(), f"the monitor: {error}"
            time.sleep(5)
    spent = {name: total - before.get(name, total) for name, total in ticks().items()}
    waits = {name: (tasks / name / "wchan").read_text() for name in spent if (tasks / name).exists()}
    counters = "\n".join(line for line in counters.splitlines() if re.match(r"(CPU#|PC=|---|the monitor)", line.strip()))
    path.write_text(f"host CPU ticks per thread in 5 s: {spent}\nkernel waits: {waits}\n{counters}\n")
    return sum(spent.values())


def rounds(board, broker, identity, work, wanted, free):
    """Pushes until <wanted> were installed and kept; the board at the end."""
    passed = stopped = silent = restarted = 0
    while passed < wanted and stopped + silent <= wanted:
        label = f"r{passed + stopped + silent + 1}"
        start = len(board.log)
        held = free or hold(board, HOLES)
        status, version, restarts, quiet, installed = attempt(board, identity, work, label)
        kept = installed and board.wait(KEPT, 200) is not None
        hushed = not kept and quiet_for(board, 60)
        if emulator_stopped(board):
            stopped += 1
            said = [line for line in board.log[-20:] if re.search(EMULATOR_STOPPED, line)]
            print(f"round {label}: QEMU stopped, exit {board.process.returncode} ({said[-1][:100] if said else 'no line'}); "
                  "again on a fresh flash", flush=True)
            (work / f"console-{label}-emulator.log").write_text("\n".join(board.log[start:]) + "\n")
            board, identity = fresh(board, broker)
            continue
        if hushed:
            silent += 1
            spent = emulator_state(board, work / f"emulator-{label}.txt")
            print(f"round {label}: the console went quiet (last: {board.log[-1][:100]}); QEMU spent {spent} host "
                  f"ticks in 5 s; again on a fresh flash", flush=True)
            (work / f"console-{label}-quiet.log").write_text("\n".join(board.log[start:]) + "\n")
            board, identity = fresh(board, broker)
            continue
        ok = held and kept and restarts <= 1 and (quiet or not restarts)
        check(ok, f"round {label}: {version} installed and kept (otaflash exit {status}, restarts {restarts})")
        if not ok:
            (work / f"console-{label}.log").write_text("\n".join(board.log[start:]) + "\n")
            return board
        passed += 1
        restarted += restarts
        board.stop()   # a power cycle: the next round's apps hold their RAM afresh
        board, identity = boot(broker)
        wait_for_receiver(broker, identity)
    print(f"rounds: {passed} installed and kept, {restarted} of them after a restart to receive; QEMU stopped in "
          f"{stopped} more and went quiet in {silent}", flush=True)
    check(passed == wanted, f"{wanted} rounds installed and kept")
    return board


def fresh(board, broker):
    """After QEMU stopped: a new flash, approved again."""
    board.stop()
    (BUILD / "flash16.bin").unlink(missing_ok=True)
    board, identity = boot(broker)
    if identity and wait_for_receiver(broker, identity):
        otaflash(identity, "--approve")
    return board, identity


def kept_with_ram_taken(board, broker, identity):
    """Check 2: the new image's apps take the RAM back once its broker session is up; it is kept all the same."""
    check(wait_for_receiver(broker, identity), "the new image's receiver listens")
    start = len(board.log)
    check(hold(board, HOLES), "its apps take the RAM back")
    kept = board.wait(rf"{KEPT}|did not confirm in time", 200)
    check(kept is not None and KEPT in kept and not seen(board.log[start:], r"did not confirm in time"),
          "and it is kept, not rolled back")


def free_push(board, broker, identity, work):
    """Check 3: with the RAM free, a push is received where it is and the image kept."""
    check(wait_for_receiver(broker, identity), "after a power cycle the receiver listens")
    image, version = stamped(work, "v3")
    status, lines = push(board, identity, image)
    check(status == 0 and not seen(lines, RESTART), f"{version} installed with no restart before it (otaflash exit {status})")
    check(bool(seen(lines, KEPT)) or board.wait(KEPT, 200) is not None, "and kept")


def boot(broker):
    """A power-on of the flash file; (board, identity or None)."""
    MONITOR.unlink(missing_ok=True)
    # real time: the pusher and the deadlines share one clock
    board = Panel(BUILD / "flash16.bin" if (BUILD / "flash16.bin").exists() else merged(BUILD), psram=False, icount=None,
                  extra=["-monitor", f"unix:{MONITOR},server,nowait", "-accel", f"tcg,thread={THREADS}"])
    made = board.wait(r"identity [0-9a-f]{32} \(", 240)
    identity = re.search(r"identity ([0-9a-f]{32})", made).group(1) if made else None
    return board, identity


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", default="/tmp/qemu_ota_starved", help="certificates, images and the console log")
    parser.add_argument("--no-build", action="store_true", help="boot the build the set directory holds, its CA in --work")
    parser.add_argument("--expect-fail", action="store_true", help="the build is from before OTA-23: it must not install")
    parser.add_argument("--rounds", type=int, default=0, help="pushes in a row until this many were installed and kept")
    parser.add_argument("--free", action="store_true", help="with --rounds: push with the RAM free")
    arguments = parser.parse_args()
    work = Path(arguments.work)
    work.mkdir(parents=True, exist_ok=True)
    if arguments.no_build:
        ca, certificate, key = work / "ca.crt", work / "server.crt", work / "server.key"
    else:
        ca, certificate, key = certificates(work)
    broker = Router(PLAIN)
    broker.start()
    serve_tls(certificate, key)
    if not arguments.no_build:
        build(ca)
    (BUILD / "flash16.bin").unlink(missing_ok=True)   # a fresh flash: no approval, no image from an earlier run
    board, identity = boot(broker)
    try:
        check(bool(identity) and wait_for_receiver(broker, identity), "the panel dials the TLS broker and listens for a push")
        if identity and not fails:
            status, output = otaflash(identity, "--approve")
            check(status == 0, f"and is approved ({output.strip().splitlines()[-1] if output.strip() else status})")
        if fails:
            pass
        elif arguments.rounds:
            board = rounds(board, broker, identity, work, arguments.rounds, arguments.free)
        else:
            print("1. a push to a panel whose apps hold its internal RAM", flush=True)
            if starved_push(board, identity, work, "v2", arguments.expect_fail):
                print("2. the new image, on probation, whose apps take the RAM back", flush=True)
                kept_with_ram_taken(board, broker, identity)
                print("3. a power cycle, then a push with the RAM free", flush=True)
                board.drain(2)
                (work / "console-1.log").write_text("\n".join(board.log) + "\n")
                board.stop()
                board, identity = boot(broker)
                free_push(board, broker, identity, work)
    finally:
        board.drain(2)
        board.stop()
        (work / "console.log").write_text("\n".join(board.log) + "\n")
        broker.stop()
    print(f"qemu_ota_starved: {'FAILED ' + str(len(fails)) if fails else 'ok'}", flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
