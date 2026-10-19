#!/usr/bin/env python3
"""mqtt_id_check - a panel's broker name is its ident id, never a literal or the account it logs in as. @req DEV-40

    python3 tools/mqtt_id_check.py check      every tracked source; exits 1 on a finding
    python3 tools/mqtt_id_check.py selftest   plant each violation and prove it is caught

A finding is a topic `disp/<literal>/...` built in firmware or a tool, or a topic, client id or device name taken from
`PANEL_MQTT_USER`, `MQTT_LINK_ID` or `MQTT_USERNAME` (the account). Tests are exempt from the literal rule (a fixture
names a fake panel) but not from the account rule. `# mqttid: ok <reason>` (`//` in C and JavaScript) excepts a line;
exceptions are counted and printed.
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE_SUFFIXES = (".c", ".h", ".py", ".js", ".sh")
SKIP = ("managed_components/", "node_modules/", "/build/", "lumilang-ha/", "lumilang-", "docs/", "tools/mqtt_id_check.py",
        "tools/test_mqtt_id_check.py", "tools/clear_account_topics.py", "tools/test_clear_account_topics.py")
ACCOUNT = r"(PANEL_MQTT_USER|MQTT_LINK_ID|MQTT_USERNAME|s_username|s_account|s_user)"
# After `disp/`: a name that is none of a placeholder (%s, {x}, <id>, +, #, a variable or concatenation).
LITERAL_TOPIC = re.compile(r"""disp/(?![%{<+#$'"\\])([A-Za-z0-9][A-Za-z0-9_-]*)/""")
RULES = (
    ("a topic built from the account", re.compile(r"disp/.*\b" + ACCOUNT + r"\b")),
    ("a client id taken from the account", re.compile(r"client_id.*\b" + ACCOUNT + r"\b")),
    ("the account read as a panel's name", re.compile(r"""(environ|env|get)\W+["'](PANEL_MQTT_USER|MQTT_LINK_ID)["']""")),
    ("a device name taken from the account",
     re.compile(r"\b(device|board|panel_id|namespace)\w*\s*=\s*[^=].*\b" + ACCOUNT + r"\b")),
)
EXCEPTION = re.compile(r"(#|//)\s*mqttid:\s*ok\s+\S")
IS_TEST = re.compile(r"(^|/)(test_[^/]*|[^/]*_test\.[a-z]+|[^/]*selftest[^/]*|test/[^/]*|tests/[^/]*)$")


def tracked_sources(root):
    listed = subprocess.run(["git", "-C", str(root), "ls-files"], capture_output=True, text=True, check=True).stdout
    return [name for name in listed.splitlines()
            if name.endswith(SOURCE_SUFFIXES) and not any(part in "/" + name for part in SKIP)]


def findings_in(name, text):
    """[(line number, rule, line)] and the number of lines excepted."""
    found, excepted = [], 0
    for number, line in enumerate(text.splitlines(), 1):
        if EXCEPTION.search(line):
            excepted += 1
            continue
        if not IS_TEST.search(name) and LITERAL_TOPIC.search(line):
            found.append((number, "a topic with a literal id", line.strip()))
        for rule, pattern in RULES:
            if pattern.search(line):
                found.append((number, rule, line.strip()))
                break
    return found, excepted


def check(root):
    total, excepted = 0, 0
    for name in tracked_sources(root):
        try:
            text = (root / name).read_text(errors="replace")
        except OSError:
            continue
        found, skipped = findings_in(name, text)
        excepted += skipped
        for number, rule, line in found:
            print(f"{name}:{number}: {rule}: {line[:110]}")
        total += len(found)
    print(f"mqtt_id_check: {total} finding(s), {excepted} line(s) excepted")
    return 1 if total else 0


PLANTED = {
    "literal.c": 'snprintf(topic, n, "disp/admin/up/health");',
    "account_topic.c": 'snprintf(topic, n, "disp/%s/up/log", PANEL_MQTT_USER);',
    "account_client.c": ".client_id = MQTT_LINK_ID,",
    "account_device.py": 'device = os.environ["PANEL_MQTT_USER"]',
    "literal.py": 'topic = f"disp/lab-x/dn/ctrl"',
}
CLEAN = {
    "placeholder.c": 'snprintf(topic, n, "disp/%s/up/log", id);',
    "credential.c": ".username = PANEL_MQTT_USER,",
    "placeholder.py": 'topic = f"disp/{device}/dn/ctrl"',
    "excepted.c": 'snprintf(topic, n, "disp/admin/up/x");  // mqttid: ok the broker names this account',
}


def selftest():
    failures = 0
    for name, line in {**PLANTED, **CLEAN}.items():
        found, _ = findings_in(name, line)
        if bool(found) != (name in PLANTED):
            print(f"selftest: {name} {'was not caught' if name in PLANTED else 'was wrongly caught'}: {line}")
            failures += 1
    with tempfile.TemporaryDirectory() as scratch:
        subprocess.run(["git", "init", "-q", scratch], check=True)
        (Path(scratch) / "planted.c").write_text(PLANTED["literal.c"] + "\n")
        subprocess.run(["git", "-C", scratch, "add", "planted.c"], check=True)
        if check(Path(scratch)) != 1:
            print("selftest: a tracked file with a literal topic did not fail check")
            failures += 1
    print("mqtt_id_check selftest:", "FAILED" if failures else "every planted violation is caught")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("check", "selftest"))
    arguments = parser.parse_args()
    sys.exit(check(ROOT) if arguments.command == "check" else selftest())


if __name__ == "__main__":
    main()
