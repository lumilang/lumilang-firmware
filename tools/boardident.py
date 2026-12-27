#!/usr/bin/env python3
"""
boardident — which boards answer to a name right now, and the one namespace a command for it may go to.

@req DEV-35

    tools/boardident.py <name>     # every live board answering as <name>: namespace, ident id, model
    tools/boardident.py --fleet    # every name more than one live board answers to

A board's session is its ident id (SEC-10) once its key exists, and its topics move from disp/<username>/ to
disp/<ident>/ once the broker grants them; its announce names all three (`id`, `account`,
`ident`). A name is a username, an ident id or an announced `name`. Every board on a namespace answers ALIVE with
`@@HERE {"ident": ...}`, so two boards sharing one name are two answers here, not one flapping session.

`gate()` is what tools/otaflash.py, and other tools call before they send anything:
more than one live board behind the namespace a name resolves to is a refusal, naming each.

Credentials: MQTT_HOST, MQTT_PORT, MQTT_USERNAME, MQTT_PASSWORD (a full lab's), never printed.
"""
import argparse
import json
import os
import re
import time
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import otaflash  # noqa: E402  - Conn and env

IDENT_RE = re.compile(r"^[0-9a-f]{32}$")
HERE_RE = re.compile(r"^@@HERE(?: (\{.*\}))?$")
ANSWER_SECONDS = 3.0
RETAINED_SECONDS = 1.5


def here_ident(line):
    """(True, ident or None) for an ALIVE answer line, (False, None) for anything else."""
    match = HERE_RE.match(line.strip())
    if not match:
        return False, None
    try:
        said = json.loads(match.group(1)) if match.group(1) else {}
    except ValueError:
        said = {}
    ident = said.get("ident") if isinstance(said, dict) else None
    return True, ident if isinstance(ident, str) and IDENT_RE.match(ident) else None


def answers_of(messages):
    """[(namespace, ident or None), ...] from [(topic, payload), ...]: one per @@HERE on a disp/<ns>/up/ctrl."""
    found = []
    for topic, payload in messages:
        parts = topic.split("/")
        if len(parts) != 4 or parts[0] != "disp" or parts[2:] != ["up", "ctrl"]:
            continue
        for line in payload.splitlines():
            is_here, ident = here_ident(line)
            if is_here:
                found.append((parts[1], ident))
    return found


def boards_of(answers):
    """The distinct boards among the answers: one per ident id, and one per answer without one (an older image)."""
    boards = sorted({(ns, ident) for ns, ident in answers if ident})
    boards += [(ns, None) for ns, ident in answers if not ident]
    return boards


def announced(announces):
    """[(namespace, announce dict), ...] from retained announces; an emptied one is gone."""
    found = []
    for topic, payload in announces:
        parts = topic.split("/")
        if len(parts) != 4 or parts[2:] != ["up", "announce"] or not payload:
            continue
        try:
            said = json.loads(payload)
        except ValueError:
            continue
        if isinstance(said, dict):
            found.append((parts[1], said))
    return found


def candidates(announces, name):
    """The namespaces a command for `name` may reach, `name` itself first: every one whose retained announce answers
    to it (`id`, `account`, `name` or `ident`), and for an ident id no announce names, every account's namespace - a
    board not yet bound answers under its username, whose announce another board may have emptied."""
    found, named = [name], False
    spaces = announced(announces)
    for ns, said in spaces:
        if name in (said.get("id"), said.get("account"), said.get("name"), said.get("ident")):
            named = True
            found += [ns] if ns not in found else []
    if IDENT_RE.match(name) and not named:
        found += sorted({said.get("account") or ns for ns, said in spaces} - {name})
    return found


def verdict(name, answers):
    """(namespace, refusal or None) for a command meant for `name`, from the live answers behind it. For an ident id,
    only the namespaces it answered on count, every board answering there included."""
    if IDENT_RE.match(name):
        spaces = {ns for ns, ident in answers if ident == name}
        answers = [answer for answer in answers if answer[0] in spaces]
    boards = boards_of(answers)
    if len(boards) > 1:
        listed = "; ".join("%s on disp/%s/" % (ident or "an image without an ident id", ns) for ns, ident in boards)
        return None, ("refused: %d live boards answer to %s (%s). One command would reach each board on a shared "
                      "namespace: name a board by its ident id once the broker granted it its own, or take "
                      "the others off the broker" % (len(boards), name, listed))
    if boards:
        return boards[0][0], None
    return name, None


def connect(tag):
    host, port = otaflash.env("MQTT_HOST"), int(os.environ.get("MQTT_PORT", "1883"))
    return otaflash.Conn(host, port, otaflash.env("MQTT_USERNAME"), otaflash.env("MQTT_PASSWORD"),
                         "%s-%d" % (tag, os.getpid() % 100000))


def listen(conn, seconds):
    end = time.time() + seconds
    got = []
    while time.time() < end:
        got += conn.pump(0.3)
    return got


def ask(conn, namespaces, seconds=ANSWER_SECONDS):
    """ALIVE on each namespace at once; every @@HERE that comes back within `seconds`."""
    conn.subscribe(*["disp/%s/up/ctrl" % ns for ns in namespaces])
    for ns in namespaces:
        conn.publish("disp/%s/dn/ctrl" % ns, b"ALIVE", qos=0)
    return answers_of(listen(conn, seconds))


def retained_announces(conn):
    conn.subscribe("disp/+/up/announce")
    return listen(conn, RETAINED_SECONDS)


def gate(name, conn=None):
    """(namespace, refusal or None): where a command for `name` goes, refused while more than one board answers."""
    own = conn is None
    conn = conn or connect("boardident")
    try:
        names = candidates(retained_announces(conn), name)
        return verdict(name, ask(conn, names))
    finally:
        if own:
            conn.close()


def fleet(conn):
    """{name: [(namespace, ident), ...]} for every name more than one live board answers to."""
    by_name = {}
    for ns, said in announced(retained_announces(conn)):
        name = said.get("account") or ns
        by_name.setdefault(name, set()).update({ns, name})   # the account's own namespace, where unbound boards are
    answers = ask(conn, sorted({ns for spaces in by_name.values() for ns in spaces}))
    shared = {}
    for name, spaces in by_name.items():
        boards = boards_of([answer for answer in answers if answer[0] in spaces])
        if len(boards) > 1:
            shared[name] = boards
    return shared


def main():
    ap = argparse.ArgumentParser(description="Which live boards answer to a name (DEV-35).")
    ap.add_argument("name", nargs="?", help="a username, an ident id or an announced name")
    ap.add_argument("--fleet", action="store_true", help="list every name more than one live board answers to")
    a = ap.parse_args()
    if not a.fleet and not a.name:
        ap.error("name a board, or --fleet")
    conn = connect("boardident")
    try:
        if a.fleet:
            shared = fleet(conn)
            for name, boards in sorted(shared.items()):
                print("%s: %d live boards: %s" % (name, len(boards), ", ".join(
                    "%s on disp/%s/" % (ident or "no ident id", ns) for ns, ident in boards)))
            print("boardident: %d name(s) shared by more than one live board" % len(shared))
            return 2 if shared else 0
        names = candidates(retained_announces(conn), a.name)
        answers = ask(conn, names)
        for ns, ident in boards_of(answers):
            print("live: disp/%s/ ident %s" % (ns, ident or "none (an image without one)"))
        ns, why = verdict(a.name, answers)
        print("boardident: %s" % (why or ("%s answers on disp/%s/" % (a.name, ns) if answers
                                           else "nothing answers to %s right now" % a.name)))
        return 2 if why else 0
    finally:
        conn.close()


if __name__ == "__main__":
    sys.exit(main())
