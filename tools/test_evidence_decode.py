#!/usr/bin/env python3
"""evidence_decode.py reads the page's report as NVS keys, otadata, app versions and a decoded backtrace. @req WEB-103"""
import contextlib
import hashlib
import io
import json
import re
import stat
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import evidence_decode  # noqa: E402

GOLDEN = Path(__file__).resolve().parent / "testdata" / "evidence-report.json"
FAILS = []


def check(ok, what):
    print(("  ok    " if ok else "  FAIL  ") + what)
    if not ok:
        FAILS.append(what)


def run(args):
    out, refusal = io.StringIO(), ""
    try:
        with contextlib.redirect_stdout(out):
            evidence_decode.main(args)
    except SystemExit as stop:
        refusal = str(stop.code)
    return out.getvalue(), refusal


text, refusal = run([str(GOLDEN)])
order = [text.find(mark) for mark in ("NVS:", "otadata:", "app slots:", "serial:")]
check(not refusal and order == sorted(order) and -1 not in order, "NVS, otadata, app slots and the serial log come in that order")
check("panelcfg" in text and "src (string 5 bytes) = 'hang'" in text and "pend (u8) = 1" in text and "floor (i32) = -5" in text, "NVS keys per namespace, with the panel's own values")
check("pass (string 22 bytes) = dropped, hash 33930598" in text and "PLANTED" not in text, "a dropped secret shows its length and hash, never empty and never its value")
check("sector 1: sequence 0x2, state pending verify, checksum good" in text and "the bootloader picks: ota_1 (sequence 2, pending verify)" in text, "otadata: the slot and pending verify")
check("ota_0 at 0x20000: panel 1.4.0" in text and "ota_1 at 0x320000: panel 1.5.0-dev" in text, "each app slot's version")
check("Backtrace: 0x42012345" in text and "left undecoded; the ELF to give begins bbbbccddeeff0011" in text, "without an ELF the addresses stay and the ELF to give is named")

report = json.loads(GOLDEN.read_text())
with tempfile.TemporaryDirectory() as directory:
    elf = Path(directory) / "panel.elf"
    elf.write_bytes(b"\x7fELF" + bytes(14) + (94).to_bytes(2, "little") + bytes(40))
    sha = hashlib.sha256(elf.read_bytes()).hexdigest()[:16]
    stub = Path(directory) / "addr2line"
    stub.write_text("#!/bin/sh\nshift 5\nfor a in \"$@\"; do echo \"$a\"; echo planted_panic_function; echo /src/planted.c:12; done\n")
    stub.chmod(stub.stat().st_mode | stat.S_IEXEC)
    mine = dict(report, serial=dict(report["serial"], text=report["serial"]["text"].replace("bbbbccddeeff0011", sha)))
    (Path(directory) / "mine.json").write_text(json.dumps(mine))
    text, refusal = run([str(Path(directory) / "mine.json"), "--elf", str(elf), "--addr2line", str(stub)])
    check(not refusal and "0x42012345 planted_panic_function:/src/planted.c:12" in text, "a matching ELF decodes the backtrace to the function's name")
    text, refusal = run([str(GOLDEN), "--elf", str(elf), "--addr2line", str(stub)])
    check(not refusal and "planted_panic_function" not in text and f"(not decoded: the log names ELF bbbbccddeeff0011, {elf} is {sha}" in text, "another ELF is refused in one line and nothing is decoded")
    guard = 'fault: {"reset":4,"fault":{"kind":"fault","bt":["0x42012345"],"elf":"%s"}}' % sha
    crashed = dict(report, serial=dict(report["serial"], text=guard))
    (Path(directory) / "guard.json").write_text(json.dumps(crashed))
    text, refusal = run([str(Path(directory) / "guard.json"), "--elf", str(elf), "--addr2line", str(stub)])
    check(not refusal and "0x42012345 planted_panic_function" in text, "the panel's crash-guard line decodes against the ELF it names")
    panel = Path(__file__).resolve().parent.parent / "panel"
    hook = (panel / "main" / "lvhook" / "lv_assert_hook.c").read_text()
    printed = re.search(r'PANEL_ASSERT_PRINT\("(LVGL assert: [^"]*)"', hook)
    # the chip prints as much of the SHA as IDF keeps: CONFIG_APP_RETRIEVE_LEN_ELF_SHA, 9 unless a fragment sets it
    kept = min((int(length) for fragment in panel.glob("sdkconfig*")
                for length in re.findall(r"^CONFIG_APP_RETRIEVE_LEN_ELF_SHA=(\d+)", fragment.read_text(), re.M)), default=9)
    said = printed.group(1).encode().decode("unicode_escape") % (9, 20, 8, 0x42012345, sha[:kept]) if printed else ""
    asserted = dict(report, serial=dict(report["serial"], text=said))
    (Path(directory) / "assert.json").write_text(json.dumps(asserted))
    text, refusal = run([str(Path(directory) / "assert.json"), "--elf", str(elf), "--addr2line", str(stub)])
    named = evidence_decode.SHA_LINE.search(said)
    check(not refusal and "0x42012345 planted_panic_function" in text and named and named.group(1) == sha[:kept], "the line LVGL's assert hook prints on the chip (lv_assert_hook.c) decodes against the ELF it names")
    bare = dict(report, flash=dict(report["flash"], nvs={"why": "read failed"}, otadata={"why": "read failed"}))
    (Path(directory) / "bare.json").write_text(json.dumps(bare))
    text, refusal = run([str(Path(directory) / "bare.json")])
    check(not refusal and "NVS: not read (read failed)" in text and "otadata: not read (read failed)" in text, "a region that was not read says so")
    (Path(directory) / "other.json").write_text('{"schema": "screen/1"}')
    check(run([str(Path(directory) / "other.json")])[1].endswith("is not an evidence/1 report"), "another document is refused")
print(f"{len(FAILS)} failure(s)")
sys.exit(1 if FAILS else 0)
