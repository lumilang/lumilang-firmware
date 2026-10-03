#!/usr/bin/env python3
"""backtrace.py reads a fault line, refuses the wrong ELF and prints function:file:line. @req DEV-21"""
import contextlib
import hashlib
import io
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import backtrace  # noqa: E402

FAILS = []


def check(ok, what):
    print(("  ok    " if ok else "  FAIL  ") + what)
    if not ok:
        FAILS.append(what)


def run(args):
    out, err = io.StringIO(), ""
    try:
        with contextlib.redirect_stdout(out):
            backtrace.main(args)
    except SystemExit as e:
        err = str(e.code)
    return out.getvalue(), err


LINE = ('fault: {"reset":4,"fault":{"kind":"fault","cause":"StoreProhibited: x","task":"lvgl",'
        '"pc":"0x42012345","bt":["0x42012345","0x42001234"],"up_ms":5,"heap":1,"count":1,'
        '"version":"v","elf":"%s"}}')

with tempfile.TemporaryDirectory() as tmp:
    elf = Path(tmp) / "panel.elf"
    elf.write_bytes(b"\x7fELF" + bytes(14) + (94).to_bytes(2, "little") + bytes(40))
    sha = hashlib.sha256(elf.read_bytes()).hexdigest()[:16]
    fake = Path(tmp) / "a2l"
    fake.write_text("#!/bin/sh\nprintf '0x42012345\\nboom\\n/src/a.c:10\\nouter\\n/src/a.c:20 (discriminator 1)\\n"
                    "0x42001234\\n??\\n??:0\\n'\n")
    os.chmod(fake, 0o755)

    addrs, got_sha = backtrace.parse(LINE % sha)
    check(addrs == [0x42012345, 0x42001234] and got_sha == sha, "the up/log line gives its bt and ELF SHA")
    addrs, _ = backtrace.parse("Backtrace: 0x4200a1b2:0x3fc9a0b0 0x4200c3d4:0x3fc9a0d0 |<-CORRUPTED")
    check(addrs == [0x4200A1B2, 0x4200C3D4], "IDF's printed Backtrace: pairs give their PCs")
    check(backtrace.machine(elf) == 94, "the ELF header names Xtensa")

    out, err = run([str(elf), LINE % sha, "--addr2line", str(fake)])
    check(out.splitlines() == ["0x42012345 boom:/src/a.c:10", "           inlined into outer:/src/a.c:20",
                               "0x42001234 ??:??:0"], "each address prints function:file:line, inlines under it")
    _, err = run([str(elf), LINE % "0123456789abcdef", "--addr2line", str(fake)])
    check("decode against the image that crashed" in err, "a fault from another ELF is refused")
    out, _ = run([str(elf), LINE % "0123456789abcdef", "--addr2line", str(fake), "--force"])
    check("boom" in out, "--force decodes it anyway")
    _, err = run([str(elf), "nothing here"])
    check("no 0x" in err, "input without addresses is refused")

print(f"{len(FAILS)} failed" if FAILS else "all passed")
sys.exit(1 if FAILS else 0)
