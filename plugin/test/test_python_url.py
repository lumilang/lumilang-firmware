#!/usr/bin/env python3
"""A script's address is read once: where the request goes is where its secret may go (SEC-67).

    python3 plugin/test/test_python_url.py     (needs ESP-IDF: IDF_PATH, else /opt/esp/idf)

Compiles cap_python's python_url.h with ESP-IDF's own http_parser.c, the parser esp_http_client connects by, and compares
the two over written and random addresses under ASan and UBSan.

@req SEC-67
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PARSER = Path(os.environ.get("IDF_PATH", "/opt/esp/idf")) / "components" / "http_parser"


def main() -> int:
    if not (PARSER / "http_parser.c").exists():
        print(f"FAIL  no http_parser.c in {PARSER}: set IDF_PATH")
        return 1
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory) / "test_python_url"
        subprocess.run(["cc", "-std=gnu99", "-O1", "-g", "-Wall", "-fsanitize=address,undefined", "-o", str(binary),
                        str(HERE / "test_python_url.c"), str(PARSER / "http_parser.c"), f"-I{PARSER}",
                        f"-I{HERE.parent / 'caps' / 'cap_python'}"], check=True)
        return subprocess.run([str(binary)], check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
