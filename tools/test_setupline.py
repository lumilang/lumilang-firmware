#!/usr/bin/env python3
"""setupline's refusals and verdicts, no broker. @req DEV-29"""
import sys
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
sys.exit(1 if fails else 0)
