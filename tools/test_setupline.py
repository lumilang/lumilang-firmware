#!/usr/bin/env python3
"""setupline's refusals and verdicts, no broker. @req DEV-29"""
import argparse
import io
import sys
import contextlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import setupline  # noqa: E402

fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        fails.append(what)


check(setupline.refusal("mirror_x=1") is None, "a field line is sent")
check("Wi-Fi" in setupline.refusal("w=320 ssid=Net"), "ssid= is refused before anything is sent")
check("Wi-Fi" in setupline.refusal("pass=x"), "and pass=")
check("without the word" in setupline.refusal("setup w=1"), "the word setup is not part of the line")
check(setupline.refusal("") is not None and setupline.refusal("w=" + "1" * 520) is not None, "empty and over-long")
check("foo" in setupline.refusal("mirror_x=1 foo=2"), "a key the schema lacks is refused by name")
check(setupline.prepare("mirror_x=1")[0] == "len=10 mirror_x=1", "a change is sent led by len=, counting the bytes after it")
sealed, why, lacks = setupline.prepare("id=x ctrl=C bus=spi w=10 h=10 sig=1,2,3,4,5,6 wmm=30 hmm=40")
check(sealed and sealed.endswith("wmm=30 hmm=40 dmm=50") and why is None, "a line with id= is composed: dmm derived, the schema's order")
check(setupline.prepare("id=x ctrl=C bus=spi w=10 h=10 sig=1,2,3,4,5,6 dmm=99 wmm=30 hmm=40")[1] is not None, "a size that disagrees with itself is refused")
check([lack["field"] for lack in setupline.prepare("id=x ctrl=C bus=dsi w=10 h=10 sig=-1,2 rgb=1,1,1,1,1,1,1,0 dsi=2,1000,3,2500")[2]] == ["size", "sdio"],
      "a DSI line without sdio says so instead of storing silently")
check(setupline.refusal("w=1 " + "tctrl=" + "a" * 15 + " ctrl=" + "b" * 23 + " h=" + "1" * 470) is not None, "a sealed line over 511 bytes is refused")
check("no retained" in setupline.health_refusal(None), "no health: not sent")
check("PANEL_MQTT_OTA" in setupline.health_refusal({"ota_push": "absent"}), "no receiver: not sent")
check("--approve" in setupline.health_refusal({"ota_push": "unapproved"}), "unapproved: not sent")
check(setupline.health_refusal({"ota_push": "approved"}) is None, "approved: sent")
stored = {"t": "setup", "stored": True, "id": "x"}
check(setupline.outcome([stored]) == (False, False, ""), "stored alone is not the end: the trial is")
check(setupline.outcome([stored, {"t": "setup", "confirmed": True, "id": "x"}])[:2] == (True, True), "confirmed is")
check(setupline.outcome([{"t": "setup", "reverted": True, "note": "n"}])[:2] == (True, False), "reverted fails")
check(setupline.outcome([{"t": "setup", "stored": False, "err": "e"}])[:2] == (True, False), "a refusal fails")
check(setupline.outcome([{"t": "setup", "restored": True, "id": ""}], restore=True)[:2] == (True, True),
      "a restore ends at its own answer")
check(setupline.answer_of('{"t":"setup","stored":true}') == {"t": "setup", "stored": True}
      and setupline.answer_of("not json") is None, "answers are the console's JSON")


class FakeConnection:
    """Replays broker messages after the publish, one batch per pump(); nothing arrives once they run out."""

    def __init__(self, batches):
        self.batches, self.published = list(batches), []

    def publish(self, topic, body, qos=0):
        self.published.append(topic)

    def pump(self, seconds):
        return self.batches.pop(0) if self.batches else []


TOPICS = {key: "disp/d/" + key for key in ("up/setup", "up/device")}
STORED = (TOPICS["up/setup"], '{"t":"setup","stored":true,"id":"x"}')
RESTARTED = (TOPICS["up/device"], '{"v":1,"cfg":"mqtt"}')


def gate_refusal(batches):
    """What gate() says when the board's health comes after `batches`, the liveness checks passing."""
    topics = {key: "disp/d/" + key for key in ("up/health", "dn/ctrl", "up/ctrl")}
    arguments = argparse.Namespace(ctrl_timeout=0.1, gate_window=0.1)
    alive, setupline.answers_alive = setupline.answers_alive, lambda *_: True
    try:
        return setupline.gate(FakeConnection(batches), topics, arguments)
    finally:
        setupline.answers_alive = alive


HEALTH = ("disp/d/up/health", '{"ota_push":"approved"}')
check(gate_refusal([[], [HEALTH]]) is None, "the retained health after the SUBACK's empty pump still reaches the gate")
HERE = ("disp/d/up/ctrl", "@@HERE")
GATE_TOPICS = {key: "disp/d/" + key for key in ("up/health", "dn/ctrl", "up/ctrl")}
check(setupline.answers_alive(FakeConnection([[HEALTH], [HERE]]), GATE_TOPICS, 0.1), "a board that answers ALIVE is live")
check(not setupline.answers_alive(FakeConnection([[HEALTH], [("disp/x/up/ctrl", "@@HERE")]]), GATE_TOPICS, 0.05),
      "another board's answer does not make this one live")
check(setupline.second_health_refusal(FakeConnection([[HEALTH], [HEALTH]]), HEALTH[0], 0.1) is None, "a second health message is a live board")
check("only the retained" in setupline.second_health_refusal(FakeConnection([[HEALTH]]), HEALTH[0], 0.05), "the retained health alone is no live board")
check("no health" in setupline.second_health_refusal(FakeConnection([]), HEALTH[0], 0.05), "a silent board is no live board")


def sent(line, batches, timeout=0.3):
    """(exit code, what it printed) for `line` sent to a board that says `batches`."""
    arguments = argparse.Namespace(device="d", line=setupline.prepare(line)[0], restore=False, show=False, confirm_timeout=timeout)
    printed = io.StringIO()
    with contextlib.redirect_stdout(printed):
        code = setupline.send(FakeConnection(batches), TOPICS, arguments)
    return code, printed.getvalue()


POWER = "part=ina226:touch:0x41:-:10000:1:2 bsense=current_sign,-,-"
check(setupline.free_keys(setupline.prepare(POWER)[0]) == ["part", "bsense"], "power-monitor and battery-sense fields are FREE: no trial")
check(setupline.free_keys(setupline.prepare("exhold=0x44:0:1 " + POWER)[0]) == [], "one CONFIRM field (exhold, power) and the line may start a trial")
CHARGE = "chg=0x44:7:1,0x44:5:0"
check(setupline.free_keys(setupline.prepare(CHARGE)[0]) == ["chg"], "chg (the charger switches) is FREE: no trial")
check(setupline.free_keys(setupline.prepare("exhold=0x44:0:1,0x44:3:1 " + CHARGE)[0]) == [], "chg beside exhold, which also holds the C6's supply, may ask")
code, said = sent(CHARGE, [[STORED], [RESTARTED]])
check(code == 0 and "applied, no glass confirmation needed: fields chg start no trial" in said, "a chg-only line is applied once the board restarted into cfg mqtt, no confirm")
code, said = sent(CHARGE, [[STORED]])
check(code == 1 and "applied" not in said, "and stored alone is not enough: the restart is awaited")
check(setupline.outcome([{"t": "setup", "line": "id=x w=1", "confirm": "ask"}])[:2] == (True, True), "show ends on the line")
check(setupline.prepare("confirm=skip")[0] == "len=12 confirm=skip", "confirm= alone is sent without the schema")
check(setupline.prepare("mirror_x=1 confirm=ask")[0] == "len=22 mirror_x=1 confirm=ask", "and beside fields, after them")
check(setupline.prepare("confirm=never")[1] == "confirm= takes skip or ask", "any other confirm= is refused")
check(setupline.free_keys(setupline.prepare("confirm=skip part=pcf85063:touch:0x51:-")[0]) == ["part", "confirm"], "confirm= starts no trial")
check(setupline.outcome([{"t": "setup", "stored": True, "applied": "live", "changed": "part"}])[:2] == (True, True),
      "a part-only line ends on applied live")
check(setupline.outcome([{"t": "setup", "stored": True, "share": True, "confirm": "skip"}])[:2] == (True, True),
      "confirm= alone ends on its own answer")
check(setupline.free_keys("len=10 mirror_x=1") == [] and setupline.free_keys("len=3 foo=1") == [], "a display field or a key the table lacks asks")
code, said = sent(POWER, [[STORED], [RESTARTED]])
check(code == 0 and "applied, no glass confirmation needed: fields part bsense start no trial" in said, "a power-only line is applied once the board restarted into cfg mqtt, no confirm")
code, said = sent(POWER, [[STORED]])
check(code == 1 and "applied" not in said, "stored alone is not enough: the restart is awaited")
code, said = sent("mirror_x=1", [[STORED], [RESTARTED]])
check(code == 1 and "applied" not in said, "a display line is not applied by a restart: it waits for confirmed or reverted")
code, said = sent("mirror_x=1", [[STORED], [RESTARTED], [(TOPICS["up/setup"], '{"t":"setup","confirmed":true,"id":"x"}')]])
check(code == 0 and "confirmed" in said, "a display line ends on the glass confirmation as before")
code, said = sent(POWER, [[STORED, (TOPICS["up/setup"], '{"t":"setup","reverted":true,"note":"n"}')]])
check(code == 1 and "reverted" in said, "a power-only line still fails on reverted")
check("300 s" not in setupline.__doc__ and "three times" not in setupline.__doc__ and "30 s" in setupline.__doc__,
      "the tool says what the firmware does: 30 s on the glass or a second boot reverts, no 300 s or three-boot rule")
sys.exit(1 if fails else 0)
