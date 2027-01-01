"""docs/mqtt.md has every topic the panel takes or sends, and what it says an own server may send is what mqtt_link.c lets through.

    python3 panel/test/test_mqtt_topics.py

The sources are the list; the page is held to them. test_hand_verbs.py runs it in CI. @req SEC-72
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCES = [*(ROOT / "plugin" / "plugins" / "mqtt-link").glob("mqtt_link*.c"), ROOT / "plugin" / "plugins" / "lumilang-remote" / "lumilang_remote.c"]
# The pairing with Home Assistant, before any server is kept: its own guest session, never an own server's.
PAIRING = {"adopt", "verify"}


def code():
    return "\n".join(re.sub(r"/\*.*?\*/", "", path.read_text(), flags=re.S) for path in SOURCES)


def named(text, direction):
    """The leaves the sources take (`dn`) or send (`up`), a name that varies as `<name>`."""
    call = r'cap_mqtt_subscribe(?:_pieces)?\((?:SOURCE_LEAF )?"([^"]+)"' if direction == "dn" else r'cap_mqtt_publish\("([^"]+)"'
    found = set(re.findall(call, text)) | set(re.findall(rf'"disp/%s/{direction}/([a-z/]+)"', text))
    found = {"lumilang/state/<name>" if leaf == "+" else leaf.replace("+", "<name>") for leaf in found}
    return found - PAIRING


def documented(page, direction):
    """{leaf: its row} of the page's table for that direction."""
    title = "## Topics to the panel" if direction == "dn" else "## Topics from the panel"
    section = page.split(title, 1)[1].split("\n## ", 1)[0]
    rows = [line.strip("|").split("|") for line in section.splitlines() if line.startswith("| `")]
    return {leaf: [cell.strip() for cell in row] for row in rows for leaf in re.findall(r"`([^`]+)`", row[0])}


def failures():
    text, page = code(), (ROOT / "docs" / "mqtt.md").read_text()
    fails = []
    for direction in ("dn", "up"):
        taken, told = named(text, direction), documented(page, direction)
        fails += [f"docs/mqtt.md has no {direction}/{leaf}" for leaf in sorted(taken - set(told))]
        fails += [f"docs/mqtt.md has {direction}/{leaf}, which no source names" for leaf in sorted(set(told) - taken)]
    prefix = re.search(r'SCREEN\[\] = "([^"]+)"', text)[1]
    for leaf, row in documented(page, "dn").items():
        if (row[1] == "yes") != leaf.startswith(prefix):
            fails.append(f"docs/mqtt.md says an own server may{'' if row[1] == 'yes' else ' not'} send dn/{leaf}; server_may() says otherwise")
    return fails


if __name__ == "__main__":
    wrong = failures()
    print("\n".join(f"FAIL {line}" for line in wrong) or "test_mqtt_topics: ok")
    sys.exit(bool(wrong))
