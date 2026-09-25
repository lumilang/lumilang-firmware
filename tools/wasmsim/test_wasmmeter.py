#!/usr/bin/env python3
"""wasmmeter.py counts exactly: a hand-assembled loop charged per run.

    python3 tools/wasmsim/test_wasmmeter.py

f(n) loops n times over a 3-instruction exit check and a 9-instruction body,
then returns in one more, so it executes 12n + 4 counted instructions; the
scope around it reports its argument. Runs the metered module under node.

@req MEA-3
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wasmmeter  # noqa: E402
from wasmmeter import enc, section, vec  # noqa: E402

BODY = bytes([
    0x01, 0x01, 0x7F,                    # one i32 local: the sum
    0x02, 0x40, 0x03, 0x40,              # block, loop
    0x20, 0x00, 0x45, 0x0D, 0x01,        # n == 0 -> out        (3)
    0x20, 0x01, 0x20, 0x00, 0x6A, 0x21, 0x01,   # sum += n      (4)
    0x20, 0x00, 0x41, 0x01, 0x6B, 0x21, 0x00,   # n -= 1        (4)
    0x0C, 0x00,                          # again                (1)
    0x0B, 0x0B,
    0x20, 0x01, 0x0B])                   # sum                  (1)


def module(body=BODY):
    name = b"f"
    fnames = vec([enc(0) + enc(1) + name])
    names = enc(4) + b"name" + bytes([1]) + enc(len(fnames)) + fnames
    return (b"\0asm\1\0\0\0"
            + section(1, vec([bytes([0x60, 1, 0x7F, 1, 0x7F])]))
            + section(3, vec([enc(0)]))
            + section(7, vec([enc(1) + name + b"\x00" + enc(0)]))
            + section(10, vec([enc(len(body)) + body]))
            + section(0, names))


RUN = """
const mod = await WebAssembly.compile(require("fs").readFileSync(process.argv[2]));
const seen = [];
let inst;
const meter = { enter: (id, arg) => seen.push(["enter", id, arg, Number(inst.exports.meter_count.value)]),
                leave: (id) => seen.push(["leave", id, Number(inst.exports.meter_count.value)]) };
inst = await WebAssembly.instantiate(mod, { meter });
const out = [];
for (const n of [0, 1, 5, 100]) {
  const before = Number(inst.exports.meter_count.value);
  const r = inst.exports.f(n);
  out.push([n, r, Number(inst.exports.meter_count.value) - before]);
}
console.log(JSON.stringify({ out, seen: seen.slice(0, 2),
  scopes: new TextDecoder().decode(WebAssembly.Module.customSections(mod, "meter.scopes")[0]) }));
"""


def main():
    data, names = wasmmeter.meter(module(), ("f:0",))
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "m.wasm"
        path.write_bytes(data)
        script = Path(tmp) / "run.cjs"
        script.write_text("(async () => {" + RUN + "})();")
        r = subprocess.run(["node", str(script), str(path)], capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        return 1
    got = json.loads(r.stdout)
    fail = 0
    for n, result, count in got["out"]:
        ok = result == n * (n + 1) // 2 and count == 12 * n + 4
        fail += not ok
        print(f"{'ok  ' if ok else 'FAIL'} f({n}) = {result}, {count} instructions (want {12 * n + 4})")
    ok = got["seen"][0][:3] == ["enter", 0, 0] and got["scopes"] == "f" and names == ["f"]
    fail += not ok
    print(f"{'ok  ' if ok else 'FAIL'} scope f entered with its argument, named in meter.scopes")
    try:
        wasmmeter.meter(module(BODY.replace(bytes([0x6B]), bytes([0xFD]))), ("f:0",))
        refused = False
    except wasmmeter.Refused:
        refused = True
    fail += not refused
    print(f"{'ok  ' if refused else 'FAIL'} an opcode it cannot decode is refused")
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
