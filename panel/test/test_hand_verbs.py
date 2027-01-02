#!/usr/bin/env python3
"""Every verb the panel's own screens and their plugins send is decided: it needs a press by hand (panel/main/control_hand.c) or it is
listed here with the reason it stays open to the control channel. A new verb nobody decided, or an entry whose verb no source
names any more, fails.

    python3 panel/test/test_hand_verbs.py

@req SEC-63
"""
import glob
import re
import sys
from pathlib import Path

import test_mqtt_topics   # docs/mqtt.md, which no CI step names

ROOT = Path(__file__).resolve().parents[2]
SOURCES = ["panel/main/*.c", "panel/main/*.h", "panel/main/screens/*.json", "plugin/plugins/python-host/*.c",
           "plugin/plugins/local-edit/*.c", "plugin/plugins/local-edit/*.json", "plugin/plugins/lumilang-remote/*.c",
           "plugin/plugins/lumilang-remote/*.json", "plugin/plugins/*/plugin.json"]
VERB = re.compile(r'"((?:sys|network|local|remote)\.[a-z_.]*[a-z_.]|app\.[a-z_]{2,})"')

# Open: the verb opens, closes or moves a screen, sets a look or a preference, only asks, or declines; or what it does is the
# person's to confirm by other means. Each reason is the decision.
OPEN = {
    "sys.agent.more": "opens the sheet of a connected program, and closes it",
    "sys.agent.no": "declines, or ends a trial", "sys.agent.end": "ends every connection",
    "sys.agent.": "what the sheet's verbs start with; each is decided above",
    "sys.server.forget_cancel": "declines",
    "sys.server.again": "asks the join for a new code to show",
    "sys.server.back": "closes the address field",
    "sys.server.skip": "Not now: leaves the join",
    "sys.server.leave": "leaves the join",
    "sys.server": "opens the join screen; joining needs the code shown on the glass, typed at the server",
    "sys.wifi": "opens the Wi-Fi screen",
    "sys.wifi.scan": "looks for networks",
    "sys.wifi.skip": "leaves the Wi-Fi screen",
    "sys.wifi.back": "back one step",
    "sys.channel": "the row: from Production it asks, which needs a hand (control_hand.c, the question hook); from Development it returns to Production, which OTA-18 allows from afar",
    "sys.channel_cancel": "declines",
    "sys.ota_check": "asks for an update; the image is signed and its source is sys.source",
    "sys.restart": "the control channel's own RESTART does the same",
    "sys.brightness": "a preference", "sys.checkin": "a preference", "sys.close": "closes the sheet",
    "sys.dark_from": "a preference", "sys.display": "a preference", "sys.dtest": "the display test",
    "sys.fps": "a preference", "sys.home": "navigation", "sys.back": "navigation", "sys.settings": "navigation",
    "sys.nav": "a preference", "sys.nav.expand": "navigation", "sys.light": "a preference", "sys.light_from": "a preference",
    "sys.look": "a preference", "sys.rotate": "a preference, confirmed on the glass (HW-72)", "sys.sleep": "a preference",
    "sys.theme_mode": "a preference", "sys.touchtest": "the touch test, which only a finger can pass",
    "sys.boot.settings": "opens the sheet from the boot screen",
    "network.deny": "declines",
    "app.again": "starts the open app again after its script ended, with the network it already had or had not",
    "remote.pair": "opens the join screen, as sys.server",
    "remote.wait": "a screen of the remote app", "remote.demo": "a screen of the remote app",
    "local.http": "the page's own address, not a verb",
}


def named():
    found = {}
    for pattern in SOURCES:
        for path in glob.glob(str(ROOT / pattern)):
            if "/test" in path or Path(path).name.startswith("test_"):
                continue
            for match in VERB.finditer(Path(path).read_text()):
                found.setdefault(match[1], set()).add(Path(path).name)
    return found


def table():
    text = (ROOT / "panel" / "main" / "control_hand.c").read_text()
    body = text[text.index("NEEDS_HAND[] = {"):text.index("};", text.index("NEEDS_HAND[] = {"))]
    return re.findall(r'^\s*"([a-z_.]+)",', body, re.M)


# The plugin manager's own screen: a prefix it takes is in hand_verbs (plugin_manager.c) or open here with its reason.
MANAGER_OPEN = {"ask.": "asks 'Remove?' and changes nothing; the answer is rm.", "home": "navigation", "reload": "reads the store again"}


def manager_verbs():
    source = (ROOT / "plugin" / "plugins" / "plugin-manager" / "plugin_manager.c").read_text()
    found = set(re.findall(r'strn?cmp\(verb, "([a-z]+\.?)"', source))
    listed = set(re.findall(r'"([a-z]+\.)"', re.search(r"hand_verbs\[\] = \{([^}]*)\}", source).group(1)))
    return found, listed


def script_failures():
    engine = (ROOT / "lumilang" / "engine" / "lumilang_python.inc").read_text()
    header = (ROOT / "panel" / "main" / "control_hand.h").read_text()
    name = re.search(r'#define HAND_SCRIPT_FROM "([^"]+)"', header).group(1)
    if not re.search(r'lumiev_report\(NULL, verb, "%s", value\)' % re.escape(name), engine):
        return [f"HAND_SCRIPT_FROM is '{name}', but python_emit in lumilang_python.inc reports another source"]
    return []


def own_view_failures():
    """A plugin that lists hand-only verbs says when its view is its own, or its verbs could never be completed."""
    fails = []
    for path in sorted((ROOT / "plugin" / "plugins").glob("*/*.c")):
        text = path.read_text()
        if ".hand_verbs" in text and ".own_view" not in text:
            fails.append(f"{path.name}: lists hand_verbs but no own_view")
    return fails


def manager_failures():
    found, listed = manager_verbs()
    fails = [f"plugin-manager takes '{verb}': decide it, in hand_verbs (plugin_manager.c) or MANAGER_OPEN with its reason"
             for verb in sorted(found - listed - set(MANAGER_OPEN))]
    return fails + [f"hand_verbs names '{verb}', which plugin_manager.c does not take" for verb in sorted(listed - found)]


def undecided(verbs, needs):
    fails = []
    for verb in sorted(verbs):
        if verb in needs or verb.startswith("sys.wifi.pick.") or OPEN.get(verb):
            continue
        reason = "an open verb names no reason" if verb in OPEN else f"({', '.join(sorted(verbs[verb]))}): decide it, in control_hand.c or in OPEN with its reason"
        fails.append(f"{verb}: {reason}")
    return fails


def stale(verbs, needs):
    fails = [f"{verb}: in control_hand.c, but no screen or plugin names it" for verb in needs
             if not any(name != "control_hand.c" for name in verbs.get(verb, ()))]
    fails += [f"{verb}: both open and in control_hand.c" for verb in needs if verb in OPEN]
    return fails + [f"{verb}: listed open, but no source names it" for verb in OPEN if verb not in verbs]


def main():
    verbs, needs = named(), table()
    fails = own_view_failures() + script_failures() + manager_failures() + undecided(verbs, needs) + stale(verbs, needs) + test_mqtt_topics.failures()
    for fail in fails:
        print("FAIL", fail)
    print(f"test_hand_verbs: {len(verbs)} verbs, {len(needs)} need a hand, {len(fails)} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
