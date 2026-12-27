#!/usr/bin/env python3
"""The real panel firmware (QEMU) against the lab's Home Assistant: announce, discovery, light layout, tap, light change.

Run in a full lab (HA_URL, HA_TOKEN, MQTT_LINK_* in its env) whose Home Assistant has the lumilang integration.
Every step asserts; the first failure exits 1 naming it.
usage: python3 tools/haroundtrip.py [--no-build] [--keep] [--shots DIR]
"""
import argparse
import json
import os
import re
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

connect = None  # refused in main() when websockets is absent, so --help still answers
try:
    from websockets.sync.client import connect
except ImportError:
    pass

ROOT = Path(__file__).resolve().parents[1]
LIGHTS = ["light.bed_light", "light.ceiling_lights", "light.kitchen_lights"]
NAMES = ["Bed Light", "Ceiling Lights", "Kitchen Lights"]
SET = ["mqtt-link", "lumilang-remote"]


def need(name):
    if not os.environ.get(name):
        sys.exit(f"haroundtrip: ${name} is not set: run in a full lab with the Home Assistant secret")
    return os.environ[name]


def rest(method, path, body=None):
    req = urllib.request.Request(URL + path, method=method, data=None if body is None else json.dumps(body).encode(),
                                 headers={"Authorization": "Bearer " + TOKEN, "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=60) as r:
        text = r.read().decode()
        return json.loads(text) if text else None


def session():
    """An authenticated HA websocket."""
    s = connect(URL.replace("http", "ws", 1) + "/api/websocket", max_size=None)
    s.recv()
    s.send(json.dumps({"type": "auth", "access_token": TOKEN}))
    if json.loads(s.recv())["type"] != "auth_ok":
        sys.exit("haroundtrip: HA refused the token")
    return s


def stream(**cmd):
    """Send `cmd` as id 1 on a fresh session and yield every message HA sends back (the result first)."""
    with session() as s:
        s.send(json.dumps({"id": 1, **cmd}))
        while True:
            yield json.loads(s.recv())


def ws(**cmd):
    messages = stream(**cmd)
    m = next(messages)
    messages.close()
    if not m["success"]:
        raise RuntimeError(m["error"])
    return m["result"]


class Announces:
    """HA's own MQTT client watching the panel's announce topic: `live` lists the messages that arrived after the watch began."""

    def __init__(self, topic):
        self.live = []
        self.ready = threading.Event()
        threading.Thread(target=self._run, args=(topic,), daemon=True).start()
        if not self.ready.wait(30):
            sys.exit("haroundtrip: FAILED HA did not accept an mqtt/subscribe")

    def _run(self, topic):
        events = stream(type="mqtt/subscribe", topic=topic)
        next(events)
        self.ready.set()
        for m in events:
            if m.get("type") == "event" and not m["event"].get("retain"):
                self.live.append(m["event"]["payload"])


def sim(*args, check=True):
    r = subprocess.run(["espsim", *args], capture_output=True, text=True, cwd=ROOT)
    if check and r.returncode:
        raise SystemExit(f"haroundtrip: espsim {' '.join(args)} failed: {(r.stdout + r.stderr)[-600:]}")
    return r.stdout


def poll(fn, secs, every=1.0):
    """fn's first truthy result within `secs`, else None."""
    end = time.time() + secs
    while True:
        if got := fn():
            return got
        if time.time() > end:
            return None
        time.sleep(every)


def until(what, fn, secs=60, every=1.0):
    got = poll(fn, secs, every)
    if not got:
        sys.exit(f"haroundtrip: FAILED {what} (waited {secs}s)")
    return got


def state(entity):
    try:
        return rest("GET", "/api/states/" + entity)
    except urllib.error.HTTPError:
        return None


def tile_texts():
    """Each tile's state label, by tile name, from the panel's widget tree."""
    labels = re.findall(r'label\s+\S+\s+@\S+ \S+ tap=\S+\s+"([^"]*)"', sim("tree"))
    return {n: labels[i + 1] for i, n in enumerate(labels) if n in NAMES and i + 1 < len(labels)}


def show(light):
    """Page with the panel's `next` button until `light`'s tile is on the glass (a small glass shows one tile a page)."""
    for _ in NAMES:
        if light in tile_texts():
            return True
        sim("click", "next", check=False)  # a tree caught mid-rebuild has no button: the caller polls again
        time.sleep(0.5)
    return light in tile_texts()


def texts():
    """Every light's tile text, whichever page it is on; a light not found is left out."""
    return {light: tile_texts().get(light) for light in NAMES if show(light)}


def ok(step):
    print("ok", step, flush=True)


def main():
    global URL, TOKEN, PANEL
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-build", action="store_true", help="boot the set already built")
    ap.add_argument("--keep", action="store_true", help="leave the panel's config entry in HA")
    ap.add_argument("--shots", default=str(ROOT / "shots" / "haroundtrip"), help="where screenshots go")
    a = ap.parse_args()
    if connect is None:
        sys.exit("haroundtrip: python package `websockets` is missing; "
                 "run in a full lab, whose image has it")
    URL, TOKEN, PANEL = need("HA_URL"), need("HA_TOKEN"), need("MQTT_LINK_ID")
    shots = Path(a.shots)
    shots.mkdir(parents=True, exist_ok=True)
    seen = prepare()
    boot(a.no_build, seen)
    entry = adopt()
    slug = PANEL.replace("-", "_")
    deploy(entry, slug, shots)
    tap(slug, shots)
    follow(shots)
    if not a.keep:
        rest("DELETE", "/api/config/config_entries/entry/" + entry)
    print(f"PASS: the round trip holds; screenshots in {shots}")


def prepare():
    services = {s["domain"]: s["services"] for s in rest("GET", "/api/services")}
    if "show" not in services.get("lumilang", {}):
        sys.exit("haroundtrip: HA has no lumilang.show: install the lumilang integration in it")
    ok("HA answers and lumilang is loaded")
    for e in rest("GET", "/api/config/config_entries/entry?domain=lumilang"):
        if e["title"] == PANEL:
            rest("DELETE", "/api/config/config_entries/entry/" + e["entry_id"])
    # known light states to assert against
    rest("POST", "/api/services/light/turn_off", {"entity_id": LIGHTS[0]})
    for light in LIGHTS[1:]:
        rest("POST", "/api/services/light/turn_on", {"entity_id": light, "brightness_pct": 71})
    sim("stop", check=False)
    return Announces("disp/+/up/announce")   # the panel's ident id is not known until it boots


def boot(no_build, seen):
    if not no_build:
        build_run = subprocess.run(["espsim", "build", *SET], env={**os.environ, "PLUG_LINK": "openeth", "PANEL_SIM_BROKER": "1"}, cwd=ROOT,
                           capture_output=True, text=True)
        if build_run.returncode:
            sys.exit("haroundtrip: FAILED build of " + " ".join(SET) + ":\n" + (build_run.stdout + build_run.stderr)[-1500:])
    sim("start")
    sim("wait-boot", "--timeout", "120")
    ok(f"the firmware ({' + '.join(SET)}, PLUG_LINK=openeth) booted in QEMU as {PANEL}")
    until("a live announce from the panel", lambda: seen.live, 120, 2)
    announce = json.loads(seen.live[0])
    if announce.get("id") != PANEL or announce.get("ident") not in re.findall(r"(?:identity |log to disp/)([0-9a-f]{32})[ /]", sim("logs", "-n", "100000")):
        sys.exit(f"haroundtrip: FAILED the announce names another account or ident: {seen.live[0][:120]}")
    ok("the panel published its announce on the broker HA reads (a live message, not the retained one)")


def adopt():
    """HA's discovery flow for the panel, confirmed with no input; returns the config entry id."""

    def discovered():
        return next((f for f in ws(type="config_entries/flow/progress")
                     if f["handler"] == "lumilang" and f["context"].get("unique_id") == PANEL), None)

    # HA ignores a byte-identical re-announce and rediscovers from its cache when the entry goes: either way the flow is HA's
    flow = discovered() or _rediscover(discovered)
    entry = rest("POST", "/api/config/config_entries/flow/" + flow["flow_id"], {})["result"]["entry_id"]
    ok(f"HA discovered {PANEL} by its announce and added it with no input")
    online = f"binary_sensor.{PANEL.replace('-', '_')}_online"
    until("the panel online in HA", lambda: (state(online) or {}).get("state") == "on", 60)
    ok("binary_sensor online is on")
    return entry


def deploy(entry, slug, shots):
    step = rest("POST", "/api/config/config_entries/options/flow", {"handler": entry})
    fid = "/api/config/config_entries/options/flow/" + step["flow_id"]
    for body in ({"next_step_id": "screen"}, {"template": "lights"}, {"entities": LIGHTS, "title": "Room lights"}):
        step = rest("POST", fid, body)
    if step["type"] != "create_entry":
        sys.exit(f"haroundtrip: FAILED the Configure starter did not finish: {step}")
    render = until("the panel reporting the layout built", lambda: (
        lambda s: s if s and s["state"] == "built" and re.fullmatch(r"ha_room_lights(_\d+)?", s["attributes"].get("id", "")) else None)(
        state(f"sensor.{slug}_last_render")), 60)
    ok(f"layout deployed: last render built, {render['attributes']['nodes']} nodes, {render['attributes']['unknown_types']} unknown")
    until("the tiles showing the lights' states", lambda: texts() == {
        "Bed Light": "Off", "Ceiling Lights": "71%", "Kitchen Lights": "71%"}, 30)
    sim("shot", str(shots / "1-layout.png"))
    ok("the tiles show Off / 71% / 71% from the light states (bindings)")


def tap(slug, shots):
    until("the bed light's tile on the panel", lambda: show(NAMES[0]), 30)
    taps = 0
    while taps < 2:  # a dimmed panel spends the first tap on waking
        taps += 1
        until("a click on t0", lambda: "clicked" in sim("click", "t0", check=False), 15)  # t0 is missing while a page rebuilds
        if _changed(LIGHTS[0], "on"):
            break
    if state(LIGHTS[0])["state"] != "on":
        sys.exit("haroundtrip: FAILED a tap on t0 did not turn light.bed_light on (2 taps)")
    ev = state(f"event.{slug}_emit")["attributes"]
    if ev.get("verb") != "t0.tap" or ev.get("entity_id") != LIGHTS[0]:
        sys.exit(f"haroundtrip: FAILED the emit event is not t0.tap on the bed light: {ev}")
    ok(f"a tap on t0 turned light.bed_light on ({taps} tap{'s' * (taps > 1)})")
    bed = until("the panel showing the bed light on", lambda: next((t for t in [texts().get("Bed Light")] if t not in (None, "Off")), None), 30)
    sim("shot", str(shots / "2-tap-on.png"))
    ok(f"the panel followed: Bed Light shows {bed}")


def follow(shots):
    rest("POST", "/api/services/light/turn_off", {"entity_id": LIGHTS[1]})
    rest("POST", "/api/services/light/turn_on", {"entity_id": LIGHTS[2], "brightness_pct": 30})
    until("the panel following HA's light changes", lambda: (
        lambda t: t.get("Ceiling Lights") == "Off" and t.get("Kitchen Lights") == "30%")(texts()), 30)
    sim("shot", str(shots / "3-ha-change.png"))
    ok("a change made in HA reached the panel: Ceiling Lights Off, Kitchen Lights 30%")


def _rediscover(discovered):
    """No flow: HA already handled this exact announce. Reloading its MQTT integration replays the retained one."""
    time.sleep(10)
    if flow := discovered():
        return flow
    mqtt = rest("GET", "/api/config/config_entries/entry?domain=mqtt")[0]
    rest("POST", f"/api/config/config_entries/entry/{mqtt['entry_id']}/reload")
    print("note: HA had cached this announce; reloaded its MQTT integration to replay the retained one", flush=True)
    return until(f"HA discovering {PANEL}'s announce", discovered, 90, 3)


def _changed(entity, want, secs=6):
    return poll(lambda: state(entity)["state"] == want, secs)


if __name__ == "__main__":
    main()
