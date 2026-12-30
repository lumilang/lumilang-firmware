#!/usr/bin/env python3
"""test_mcp_app - the panel's MCP app: every page in both languages, and that only a press by hand answers what it asks.

Builds mcp-app with everything around it as lines (mcp_app_host.c) under ASan and UBSan. With --states it writes the state of every
page to <folder>/<page>-<language>.json, which `harness.py render mcp-app --doc plugin/plugins/mcp-app/mcp_app.lumi.json --state` draws.

    python3 plugin/test/test_mcp_app.py [--states folder]
"""
# @req SEC-29
import json
import re
import sys
import tempfile
from pathlib import Path

import mcp_panel_build
from mcp_panel_build import COMPONENTS, HERE, LINK, PLUGINS, ROOT, SANITIZE
from test_mcp_link import (ABSENT, ALLOW, ASKING, CHECKING, CLOSED, CODE, DECLINE, FAILED, FINISHING, GRANT, LEAVE, NO_TIME, PAIR, PAIRED, REACHING,
                           REFUSE, REFUSED, RENEW, SERVICE_BUSY, TIMED_OUT, TOO_MANY, UNPAIR, WITHDRAW)

APP = PLUGINS / "mcp-app"
STARTED_BY_AN_AGENT = {"example-browser", "samsung-tv"}   # apps like any other, though one reads the store and one keeps a key
WHO, OTHER = "k***@example.org", "m***@example.com"


def build(scratch):
    import subprocess
    import test_plug_verify
    binary = Path(scratch) / "mcp_app_host"
    folders = [LINK / "include", COMPONENTS / "plug" / "include", ROOT / "plugin" / "caps" / "cap_control" / "include",
               ROOT / "plugin" / "caps" / "cap_time" / "include", ROOT / "plugin" / "host" / "shim"]
    done = subprocess.run([test_plug_verify.harness.CC, "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror", *SANITIZE, "-O1", "-g", f'-DMCP_APP_DOCUMENT="{APP / "mcp_app.lumi.json"}"', "-o", str(binary),
                           *[f"-I{folder}" for folder in folders], str(HERE / "mcp_app_host.c"), str(APP / "mcp_app.c")], capture_output=True, text=True)
    if done.returncode:
        sys.exit(f"test_mcp_app: build failed:\n{done.stderr[-5000:]}")
    return binary


class App:
    def __init__(self, binary):
        self.program = mcp_panel_build.Panel(binary)
        self.state, self.rows, self.held, self.documents = {}, [], 0, 0

    def do(self, line):
        self.rows = [row.split("\t") for row in self.program.ask(line)]
        assert ["unknown"] not in self.rows, line
        for row in self.rows:
            if row[0] == "state":
                self.state = json.loads(row[1])
            elif row[0] == "held":
                self.held, self.documents = int(row[1]), int(row[2])
        return self

    def acts(self):
        return [int(row[1]) for row in self.rows if row[0] == "act"]

    def said(self, word):
        return [row[1:] for row in self.rows if row[0] == word]

    def view(self, page=CLOSED, live=0, replaced=0, renew=0, permissions=1, account=WHO, asking=OTHER, refused="-", ended=0, unsaved=0):
        return self.do(f"view {page} {live} {replaced} {renew} {permissions} {account} {asking} {refused} {ended} {unsaved}")

    def tap(self, verb, hand=True, wait=1500):
        """A press that begins `wait` ms after the last thing that happened, and what it emits."""
        self.do(f"pass {wait}").do(f"press {'hand' if hand else 'verb'}").do("pass 80")
        return self.do(f"emit {verb}")


def the_app_opens_where_it_should(binary):
    app = App(binary)
    app.do("open")
    assert app.acts() == [PAIR] and app.held, app.rows
    app.view(CODE)
    assert app.state["code"] == "7K2QX9MD" and "9:58" in app.state["text"] and "4:11" in app.state["text"]
    app.do("close")
    assert app.acts() == [LEAVE]
    app.view(live=1).do("open")
    assert not app.acts() and app.state["title"] == WHO and "16:46 on 2 Jan" in app.state["text"], app.state


def an_ended_access_is_said_before_a_new_code(binary):
    for language, words in (("en", "has ended"), ("de", "beendet")):
        app = App(binary)
        app.do(f"language {language}").view(ended=1).do("open")
        assert not app.acts() and words in app.state["title"] and app.state["first_verb"] == "code", (app.rows, app.state)
        app.tap("code")
        assert app.said("act") == [[str(PAIR), "1"]]
        app.view(CODE, ended=1)
        assert app.state["code"], "the code is not shown"


def only_a_hand_begins_the_tries_again(binary):
    app = App(binary)
    app.do("pass 9000").do("open")
    assert app.said("act") == [[str(PAIR), "0"]], app.rows
    app.view(TOO_MANY)
    assert "Too many" in app.state["title"] and app.state["first_verb"] == "code"
    assert not app.tap("code", hand=False).acts()
    assert app.tap("code").said("act") == [[str(PAIR), "1"]]
    app = App(binary)
    app.do("pass 9000").do("press hand").do("pass 300").do("open")
    assert app.said("act") == [[str(PAIR), "1"]], app.rows


def a_permission_not_stored_is_said(binary):
    app = App(binary)
    app.view(live=1).do("open").tap("permissions")
    assert "text" not in app.state
    app.view(live=1, unsaved=1)
    assert "restart" in app.state["text"] and len(app.state["rows"]) == 5, app.state


def a_panel_that_starts_in_the_app_stays_paired(binary):
    """A set whose only app is this one opens it at boot, before mcp-link has read what is kept."""
    app = App(binary)
    app.do("view unread").do("open").do("pass 100")
    assert not app.acts(), "it asked for a code before it knew whether the panel is paired"
    app.view(live=1)
    assert not app.acts() and app.state["title"] == WHO, app.rows


def only_a_press_by_hand_answers(binary):
    app = App(binary)
    app.do("open").view(ASKING)
    assert app.state["first_verb"] == "refuse" and app.state["second_verb"] == "allow" and OTHER in app.state["text"]
    for verb in ("allow", "refuse"):
        assert not app.tap(verb, hand=False).acts(), "a control verb answered"
    app = App(binary)
    app.do("open").view(CODE).do("pass 5000").do("press hand").do("pass 10").view(ASKING)
    assert not app.do("emit allow").acts(), "a press from before the question answered it"
    assert not app.tap("allow", wait=900).acts(), "a press in the first second answered"
    assert app.tap("allow", wait=100).acts() == [ALLOW]
    app = App(binary)
    app.do("open").view(ASKING)
    assert app.tap("refuse").acts() == [REFUSE]
    for verb in ("unpair.yes", "renew.yes", "may.1", "unpair", "code"):
        assert not app.tap(verb).acts(), f"{verb} worked on another page"
    app = App(binary)
    app.view(live=1).do("open").tap("unpair", hand=False)
    assert app.state["title"] == WHO, "a control verb moved the app"
    app.tap("unpair")
    assert app.state["title"].startswith("Unpair") and WHO in app.state["text"] and app.held
    assert not app.tap("unpair.yes", wait=0).acts() and not app.tap("unpair.yes", hand=False).acts()
    assert app.tap("unpair.yes").acts() == [UNPAIR]


def permissions_are_switched_one_by_one(binary):
    app = App(binary)
    app.view(live=1, permissions=0b101).do("open").tap("permissions")
    assert [row["on"] for row in app.state["rows"]] == [0, 1, 0, 0, 0]
    assert not app.tap("may.1", hand=False).acts()
    assert app.tap("may.1").said("act") == [[str(GRANT), "1"]]
    assert app.tap("may.2").said("act") == [[str(WITHDRAW), "2"]]
    for verb in ("may.0", "may.6", "may.", "may.x"):
        assert not app.tap(verb).acts(), verb
    app.do("emit sys.back")
    assert app.said("back-consumed") == [[]] and app.state["title"] == WHO


def more_time_is_asked_for_and_given_by_hand(binary):
    app = App(binary)
    app.do("set front 0").view(live=1, renew=1)
    assert not app.said("opened")
    app.do("set front 1").do("pass 100").do("pass 100")
    assert app.state["second_verb"] == "renew.yes" and app.held, app.state
    assert not app.tap("renew.yes", wait=0).acts() and not app.tap("renew.yes", hand=False).acts()
    assert app.tap("renew.yes").acts() == [RENEW]
    app = App(binary)
    app.view(live=1, renew=1).do("pass 100")
    assert app.tap("renew.no").acts() == [DECLINE]


def an_agents_screen_comes_and_goes(binary):
    app = App(binary)
    app.view(live=1).do("mail 1 7").do("pass 200")
    assert app.said("shown") == [["7", ""]] and app.said("glass") == [["1"]], app.rows
    for verb in ("allow", "unpair.yes", "renew.yes", "ok", "sys.restart"):
        app.tap(verb)
        assert not app.acts() and app.said("input") == [[verb, ""]], verb
    assert app.do("value slider").said("input") == [["slider", "21.5"]]
    assert app.do("mail 2 8").said("shown") == [["8", ""]]
    assert not app.tap("mcp.open", hand=False).said("glass"), "a control verb left the agent's screen"
    assert app.tap("mcp.open").said("glass") == [["0"]] and app.state["title"] == WHO
    assert app.do("mail 2 9").said("shown") == [["9", "no_screen"]]
    app.do("mail 1 10")
    assert not app.said("shown") and app.state["title"] == WHO, "a screen took away the page a person was using"
    assert not app.do("pass 9000").said("shown")
    assert app.do("pass 1000").said("shown") == [["10", ""]]
    app.do("mail 3 0")
    assert app.said("glass") == [["0"]] and app.state["title"] == WHO
    app.do("set draws 0").do("mail 1 11")
    assert app.said("shown") == [["11", "document"]] and app.state["title"] == WHO
    app.do("set draws 1").tap("unpair").do("mail 1 12").do("pass 14000")
    assert not app.said("shown"), "a screen covered a question"
    assert app.do("pass 2000").said("shown") == [["12", "busy"]]
    app.do("close").do("set front 0").do("mail 1 13").do("pass 16000")
    assert app.said("shown") == [["13", "busy"]] and app.documents == 0
    app.do("set front 1").do("mail 1 14").do("pass 100").do("mail 2 15").do("close")
    assert app.documents == 0, "a document was left behind"


def the_code_is_drawn(binary):
    app = App(binary)
    app.do("open").view(CODE)
    groups = []

    def find(node):
        if node["type"] == "shapes":
            groups.append(node["children"])
        for child in node.get("children", []):
            find(child)
    find(json.loads(app.said("document")[0][0])["root"])
    points = [[point for line in group for point in line["points"]] for group in groups]
    assert len(groups) == 2 and all(0 < x < 100 and 0 < y < 100 for group in points for x, y in group)
    for group in points:   # four characters, each in its own quarter
        assert {int(x * 23 / 100) // 6 for x, _ in group} == {0, 1, 2, 3}, group
    app.do("pass 1000").view(CODE)
    assert not app.said("document"), "the same code was drawn again"


def a_word_cut_short_is_no_word(binary):
    """No text of a page runs into the state's size, and each is a sentence in both languages."""
    for name, state in states(binary):
        assert len(json.dumps(state, ensure_ascii=False)) < 1300, name
        if "text" in state and "code" not in state:
            assert re.search(r"[.?!]$", state["text"]), (name, state["text"])


def a_checked_code_names_the_panel(binary):
    """As the website's question does, so that a person knows which panel is meant."""
    for language in ("en", "de"):
        app = App(binary)
        assert "93aa 34dc" in app.do(f"language {language}").do("open").view(CHECKING).state["text"], language


def states(binary):
    """(name, state) of every page, English and German."""
    pairing = {"absent": ABSENT, "no-time": NO_TIME, "reaching": REACHING, "busy": SERVICE_BUSY, "code": CODE, "checking": CHECKING,
               "asking": ASKING, "finishing": FINISHING, "paired": PAIRED, "refused": REFUSED, "timed-out": TIMED_OUT, "failed": FAILED, "too-many": TOO_MANY, "closed": CLOSED}
    for language in ("en", "de"):
        for name, page in pairing.items():
            app = App(binary)
            yield f"{name}-{language}", app.do(f"language {language}").do("open").view(page).state
        app = App(binary)
        yield f"asking-switch-{language}", app.do(f"language {language}").do("open").view(ASKING, live=1, replaced=1).state
        for name, verb in {"access": None, "permissions": "permissions", "unpair": "unpair", "renew": "more"}.items():
            app = App(binary)
            app.do(f"language {language}").view(live=1, permissions=0b101).do("open")
            yield f"{name}-{language}", (app.tap(verb) if verb else app).state
        app = App(binary)
        yield f"ended-{language}", app.do(f"language {language}").view(ended=1).do("open").state
        app = App(binary)
        app.do(f"language {language}").view(live=1, unsaved=1).do("open")
        yield f"not-stored-{language}", app.tap("permissions").state
        app = App(binary)
        yield f"not-accepted-{language}", app.do(f"language {language}").view(live=1, refused="pairing_unknown").do("open").state


def the_deaf_time_is_the_contracts(_):
    assert re.search(r"#define PROMPT_DEAF_MS (\d+)", (APP / "mcp_app.c").read_text())[1] == re.search(r"MCP_PROMPT_DEAF_MS (\d+)", (LINK / "mcp_values.h").read_text())[1]


def a_press_is_by_hand_or_not(_):
    """The core's half: the lines of ctrl_channel.c that keep whose press it was, over the real strokes."""
    import subprocess
    import test_plug_verify
    source = (ROOT / "panel" / "main" / "ctrl_channel.c").read_text()
    cuts = [re.search(pattern, source, re.S | re.M)[0] for pattern in (r"^#if PANEL_HAND_PRESS\n.*?^#endif\n", r"^static void ctrl_read_cb\(.*?^}\n", r"^static const char \*line_admit\(.*?^}\n")]
    with tempfile.TemporaryDirectory(prefix="hand-press-") as scratch:
        (Path(scratch) / "hand_press_cut.inc").write_text("\n".join(cuts).replace("lv_tick_", "host_tick_"))   # the host file owns the clock
        subprocess.run([test_plug_verify.harness.CC, "-Wall", "-DPANEL_HAND_PRESS=1", *SANITIZE, "-g", "-o", f"{scratch}/press", f"-I{scratch}", f"-I{ROOT / 'panel' / 'main'}",
                        f"-I{COMPONENTS / 'plug' / 'include'}", f"-I{ROOT / 'plugin' / 'host' / 'shim'}", str(HERE / "hand_press_host.c"), str(ROOT / "panel" / "main" / "ctrl_stroke.c")], check=True)
        subprocess.run([f"{scratch}/press"], check=True, stdout=subprocess.DEVNULL)


def the_account_is_mcp_links_alone(_):
    takers = [manifest.parent.name for manifest in PLUGINS.glob("*/plugin.json")
              if any(need["cap"] == "account" for need in json.loads(manifest.read_text()).get("requires", []))]
    assert takers == ["mcp-link"], takers


def the_panels_own_plugins_are_marked(_):
    """An agent starts and stops no app that reaches the server, the plugins, Python or an account; plugc puts them in g_plug_own."""
    own = {"mqtt", "plugins", "store", "python", "mcp", "account", "keep"}
    for manifest in PLUGINS.glob("*/plugin.json"):
        plugin = json.loads(manifest.read_text())
        if plugin["kind"] == "app" and own & {need["cap"] for need in plugin.get("requires", [])} and plugin["id"] not in STARTED_BY_AN_AGENT:
            assert plugin.get("system") or plugin.get("home"), f"{plugin['id']}: say `system`, or name it in STARTED_BY_AN_AGENT"


def main():
    with tempfile.TemporaryDirectory(prefix="mcp-app-") as scratch:
        binary = build(scratch)
        if "--states" in sys.argv:
            folder = Path(sys.argv[sys.argv.index("--states") + 1])
            folder.mkdir(parents=True, exist_ok=True)
            for name, state in states(binary):
                (folder / f"{name}.json").write_text(json.dumps(state, ensure_ascii=False))
            return 0
        checks = [the_app_opens_where_it_should, an_ended_access_is_said_before_a_new_code, only_a_hand_begins_the_tries_again, a_permission_not_stored_is_said,
                  a_panel_that_starts_in_the_app_stays_paired, only_a_press_by_hand_answers, permissions_are_switched_one_by_one, more_time_is_asked_for_and_given_by_hand,
                  an_agents_screen_comes_and_goes, the_code_is_drawn, a_checked_code_names_the_panel, a_word_cut_short_is_no_word, the_deaf_time_is_the_contracts,
                  a_press_is_by_hand_or_not, the_account_is_mcp_links_alone, the_panels_own_plugins_are_marked]
        for check in checks:
            check(binary)
            print(f"ok {check.__name__}")
    print(f"test_mcp_app: {len(checks)} checks hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
