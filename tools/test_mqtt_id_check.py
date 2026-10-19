#!/usr/bin/env python3
"""mqtt_id_check fires on each planted violation, and is quiet on this tree. @req DEV-40"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
checked = subprocess.run([sys.executable, str(ROOT / "tools" / "mqtt_id_check.py"), "selftest"], capture_output=True, text=True)
print(checked.stdout, end="")
if checked.returncode:
    sys.exit("test_mqtt_id_check: the check cannot fire")
tree = subprocess.run([sys.executable, str(ROOT / "tools" / "mqtt_id_check.py"), "check"], capture_output=True, text=True)
print(tree.stdout, end="")
sys.exit(tree.returncode)
