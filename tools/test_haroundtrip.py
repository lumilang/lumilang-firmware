#!/usr/bin/env python3
"""The absence of haroundtrip's one third-party import is a named refusal, not a traceback (#1265).

    python3 tools/test_haroundtrip.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "haroundtrip.py"
FAILED = []


def check(name, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + name + ("" if ok else f" - {detail}"))
    if not ok:
        FAILED.append(name)


def run(*args, env_extra):
    with tempfile.TemporaryDirectory() as shadow:
        # A package that cannot be imported stands in for a lab image without it.
        (Path(shadow) / "websockets").mkdir()
        (Path(shadow) / "websockets" / "__init__.py").write_text("raise ImportError('absent')\n")
        env = {k: v for k, v in os.environ.items() if k not in ("HA_URL", "HA_TOKEN", "MQTT_LINK_ID")}
        env.update(PYTHONPATH=shadow, **env_extra)
        return subprocess.run([sys.executable, str(TOOL), *args], capture_output=True, text=True, env=env, timeout=60)


def main():
    r = run(env_extra={"HA_URL": "http://ha.invalid", "HA_TOKEN": "x", "MQTT_LINK_ID": "p"})
    check("without websockets: exit 1 naming the package, no traceback",
          r.returncode == 1 and "websockets" in r.stderr
          and "Traceback" not in r.stderr, f"rc={r.returncode} stderr={r.stderr[-600:]!r}")

    r = run("--help", env_extra={})
    check("--help answers with no HA env and no websockets", r.returncode == 0 and "usage" in r.stdout,
          f"rc={r.returncode} stderr={r.stderr[-600:]!r}")
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
