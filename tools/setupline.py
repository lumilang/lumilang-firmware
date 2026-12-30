#!/usr/bin/env python3
"""
setupline — send a setup line to a development board over the broker.

@req DEV-29 @req HW-195

    tools/setupline.py <device-id> 'mirror_x=1 tctrl=GT911'   # change those fields
    tools/setupline.py <device-id> 'id=dlc35010r ctrl=… …'     # replace the configuration
    tools/setupline.py <device-id> --restore                   # the one before, back
    tools/setupline.py <device-id> --show                      # the stored line, nothing changed
    tools/setupline.py <device-id> --watch 70                  # read up/setup and up/device

The line is the console's `setup` line without the word `setup`: the same
field table, the same checks (panel/main/panel_setup.c), here read from lumilang-tools'
setup_fields.json. A line with `id=` replaces the configuration and goes through the
composer (order, `dmm`, required fields); any line is sent led by `len=N`. The board answers on
disp/<id>/up/setup with the console's JSON (`pass=***` never needed: Wi-Fi is
refused over MQTT), restarts into what it stored, and puts it on trial: the glass is asked for 30 s (60 s while no setup was ever kept there), and
with nobody there to answer, or when the board restarts a second time first, the previous configuration is put
back; the broker plays no part in the revert, and the board says `reverted` once it reaches the broker. This
waits for the board to say `confirmed` (or `reverted`) and exits 0 on `confirmed`. A line of FREE
fields alone (HW-143: bgr, invert, batt, part, bsense, chg ...) starts no trial: it is
done once the board says `stored` and restarts into `cfg` `mqtt`, and asks no one; a line of
`part=` alone is done on `applied: live`, with no restart. `confirm=skip` (or `ask`) rides beside
the fields, or alone: while the board holds it, nothing is tried on the glass (DEV-29).

PROD-BLOCKER, like tools/otaflash.py, and refused by the board unless it is:
an image built with PANEL_MQTT_OTA, a board approved through dn/ota/approve
(`otaflash.py <id> --approve`), and a publish on the `server` credential.
Before sending, this checks the same things from outside: the board's
retained health says `ota_push: approved`, and the board is live right now
(`ALIVE` answered on the control channel, else two health ticks). Never point
it at a board somebody else owns.

Credentials: MQTT_HOST, MQTT_PORT, MQTT_USERNAME, MQTT_PASSWORD, read from
the environment (a full lab's) and never printed.
"""
import argparse
import json
import os
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "lumilang-tools" / "packages" / "board-fingerprint" / "python"))
import board_setup  # noqa: E402  - the schema's parser, composer and seal
import otaflash   # noqa: E402  - Conn and env, not a second MQTT client


def answers_alive(connection, topics, seconds):
    """Whether the board answers ALIVE on its control channel within `seconds`. @req LAB-16"""
    connection.publish(topics["dn/ctrl"], b"ALIVE", qos=0)
    end = time.time() + seconds
    while time.time() < end:
        if any(topic == topics["up/ctrl"] and "@@HERE" in payload for topic, payload in connection.pump(0.3)):
            return True
    return False


def second_health_refusal(connection, health_topic, seconds):
    """None once a second health message arrives within `seconds`, else why not: the first is retained, of unknown age."""
    end, count = time.time() + seconds, 0
    while time.time() < end:
        count += sum(topic == health_topic for topic, _ in connection.pump(1.0))
        if count > 1:
            return None
    return ("only the retained health arrived within %.0fs: the board has not published since" if count else
            "no health arrived within %.0fs: the broker has heard nothing from this board") % seconds


def split_choices(words):
    """(the fields as a line, the `confirm=` words, why not): confirm= is the board's choice, not a field the schema knows."""
    choices = [word for word in words if word.startswith("confirm=")]
    if any(word not in ("confirm=skip", "confirm=ask") for word in choices):
        return None, [], "confirm= takes skip or ask"
    return " ".join(word for word in words if not word.startswith("confirm=")), choices, None


def words_refusal(words):
    """Why a line of `words` is not sent at all, or None."""
    if not words:
        return "an empty line changes nothing"
    if words[0] == "setup":
        return "send the fields without the word `setup`"
    if any(w.startswith(("ssid=", "pass=")) for w in words):
        return ("Wi-Fi is refused over MQTT: a network the board cannot join takes it off "
                "the broker, out of reach of the revert. Set it on the glass, the console or the page")
    return split_choices(words)[2]


def prepare(line):
    """(the sealed line to send, why not, what the line lacks). The board refuses the same things; saying so here
    sends nothing at all. A line with `id=` is composed; a change to named fields is checked and sent as written."""
    words = line.split()
    why = words_refusal(words)
    if why:
        return None, why, []
    line, choices, _ = split_choices(words)
    if not line:
        return board_setup.seal_line(" ".join(choices)), None, []
    parsed = board_setup.parse_line(line)
    errors = [error for error in parsed["errors"] if error != "line.id:required" or "id" in parsed["fields"]]
    composed = board_setup.compose_line(parsed["fields"]) if "id" in parsed["fields"] and not errors else None
    if composed:
        errors, line = composed["errors"], composed["line"]
    if errors:
        return None, "the schema refuses it: " + ", ".join(errors), []
    sealed = board_setup.seal_line(" ".join([line] + choices))
    if len(sealed.encode()) > board_setup.SCHEMA["line_max"]:
        return None, "a setup line is at most %d bytes with its len=" % board_setup.SCHEMA["line_max"], []
    return sealed, None, composed["lacks"] if composed else []


def refusal(line):
    """Why this tool will not send `line`, or None."""
    return prepare(line)[1]


def health_refusal(health):
    """Why the board's retained health says it will refuse, or None."""
    if health is None:
        return "no retained up/health: nothing has heard from this board"
    push = health.get("ota_push")
    if push == "absent":
        return "this image carries no MQTT receiver (built without PANEL_MQTT_OTA)"
    if push != "approved":
        return "this board is not approved: `tools/otaflash.py <id> --approve` enrols it, as for a push"
    return None


def free_keys(line):
    """The line's keys when every one is FREE (HW-143), so no trial can start; else none. A key the table lacks asks."""
    free = {row["key"] for row in board_setup.SCHEMA["fields"] if row["confirm"] == "free"} | {"confirm"}
    keys = [word.split("=", 1)[0] for word in line.split()]
    keys = [key for key in keys if key != "len"]
    return keys if keys and all(key in free for key in keys) else []


def device_of(payload):
    try:
        device = json.loads(payload)
    except ValueError:
        return None
    return device if isinstance(device, dict) else None


def answer_of(payload):
    try:
        a = json.loads(payload)
    except ValueError:
        return None
    return a if isinstance(a, dict) and a.get("t") == "setup" else None


def settled(answer):
    """Why `answer` ends a line well on its own: confirmed on the glass, or needing no restart (DEV-29); else None."""
    if answer.get("confirmed"):
        return "confirmed: back on the broker on %s" % (answer.get("id") or "no configuration")
    if "line" in answer:
        return "stored line: %s" % answer["line"]
    if answer.get("applied") == "live":
        return "applied live, no restart: %s" % answer.get("changed", "")
    if answer.get("stored") and "confirm" in answer:
        return "saved: confirm=%s, the board unchanged" % answer["confirm"]
    return None


def outcome(answers, restore=False, devices=(), untried_keys=()):
    """(done, ok, why) from the up/setup answers so far, in order. A restore
    is not on trial, so its own answer ends it. `untried_keys` (the line's keys, none asking) and a
    restarted board's up/device ends a stored line the same way."""
    for answer in answers:
        if answer.get("stored") is False or answer.get("restored") is False:
            return True, False, "refused: %s" % answer.get("err", "?")
        if restore and answer.get("restored"):
            return True, True, "restored %s; it restarts into it" % (answer.get("id") or "no configuration")
        if answer.get("reverted"):
            return True, False, "reverted: %s" % answer.get("note", "")
        if settled(answer):
            return True, True, settled(answer)
    stored = any(answer.get("stored") for answer in answers)
    if stored and untried_keys and any(device.get("cfg") == "mqtt" for device in devices):
        return True, True, "applied, no glass confirmation needed: fields %s start no trial" % " ".join(untried_keys)
    return False, False, ""


def args():
    ap = argparse.ArgumentParser(description="Send a setup line to a development board over the broker (DEV-29).")
    ap.add_argument("device")
    ap.add_argument("line", nargs="?", help="the setup line's fields, quoted as one argument")
    ap.add_argument("--restore", action="store_true", help="put the previous configuration back")
    ap.add_argument("--show", action="store_true", help="print the stored line; changes nothing")
    ap.add_argument("--watch", type=float, metavar="SECONDS", help="only read up/setup and up/device")
    ap.add_argument("--ctrl-timeout", type=float, default=5.0)
    ap.add_argument("--gate-window", type=float, default=120.0)
    ap.add_argument("--confirm-timeout", type=float, default=420.0,
                    help="seconds to wait for confirmed or reverted (420: past the trial, a restart and the link)")
    return ap.parse_args()


def watch(conn, t, secs):
    end = time.time() + secs
    while time.time() < end:
        for topic, payload in conn.pump(1.0):
            if topic in (t["up/setup"], t["up/device"]):
                print("  %s %s" % (topic.split("/", 2)[2], payload))
    return 0


def gate(conn, t, a):
    """Why nothing is sent (approval, then liveness), or None."""
    health, end = None, time.time() + 3.0
    while health is None and time.time() < end:   # pump() returns after the SUBACK, before the retained health
        for topic, payload in conn.pump(1.0):
            if topic == t["up/health"]:
                health = json.loads(payload)
    why = health_refusal(health)
    if why or answers_alive(conn, t, a.ctrl_timeout):
        return why
    return second_health_refusal(conn, t["up/health"], a.gate_window)


def message(arguments):
    """(the leaf under disp/<id>/, its body) for --restore, --show or a line."""
    if arguments.restore:
        return "dn/setup/restore", b""
    return "dn/setup/line", b"show" if arguments.show else arguments.line.encode()


def send(conn, t, a):
    leaf, body = message(a)
    # QoS 1, never retained: the board refuses a retained line, which would run on every reconnect.
    conn.publish("disp/%s/%s" % (a.device, leaf), body, qos=1)
    print("setupline: sent on %s" % leaf)
    answers, devices, end = [], [], time.time() + a.confirm_timeout
    untried = [] if a.restore or a.show else free_keys(a.line)
    while time.time() < end:
        for topic, payload in conn.pump(1.0):
            if topic == t["up/setup"]:
                print("  <- %s" % payload)
                answers += [x for x in [answer_of(payload)] if x]
            elif topic == t["up/device"] and answers:
                print("  device %s" % payload)
                devices += [x for x in [device_of(payload)] if x]
        done, ok, why = outcome(answers, a.restore, devices, untried)
        if done:
            print("setupline: %s" % why)
            return 0 if ok else 1
    print("setupline: no confirmed or reverted within %.0f s - read `--watch 70`" % a.confirm_timeout)
    return 1


def main():
    a = args()
    sealed, why, lacks = (None, None, []) if a.watch or a.restore or a.show else prepare(a.line or "")
    if why:
        print("setupline: %s - nothing sent" % why)
        return 2
    a.line = sealed or a.line
    for lack in lacks:
        print("setupline: the line lacks %s: %s" % (lack["field"], lack["why"]))
    if not a.watch:
        ns, why = otaflash.identity_gate(a.device)   # a line reaches every board on the namespace. @req DEV-35
        if why:
            print("setupline: %s - nothing sent" % why)
            return 2
        a.device = ns
    host, port = otaflash.env("MQTT_HOST"), int(os.environ.get("MQTT_PORT", "1883"))
    conn = otaflash.Conn(host, port, otaflash.env("MQTT_USERNAME"), otaflash.env("MQTT_PASSWORD"),
                         "setupline-%d" % (os.getpid() % 100000))
    t = {k: "disp/%s/%s" % (a.device, k) for k in ("up/health", "up/setup", "up/device", "dn/ctrl", "up/ctrl")}
    conn.subscribe(t["up/health"], t["up/setup"], t["up/device"], t["up/ctrl"])
    print("connected %s:%d" % (host, port))
    try:
        if a.watch:
            return watch(conn, t, a.watch)
        why = gate(conn, t, a)
        if why:
            print("setupline: %s - nothing sent" % why)
            return 2
        print("setupline: %s is live" % a.device)
        return send(conn, t, a)
    finally:
        conn.close()


if __name__ == "__main__":
    sys.exit(main())
