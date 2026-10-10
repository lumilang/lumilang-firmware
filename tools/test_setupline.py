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
