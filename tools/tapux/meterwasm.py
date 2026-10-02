#!/usr/bin/env python3
"""meterwasm.py IN.wasm OUT.wasm [extra scope names...]: wasmmeter twin of a render.wasm, plus named hit-test scopes if they exist."""
import sys
import pathlib; import os; R = pathlib.Path(os.environ.get("TAPUX_ROOT") or pathlib.Path(__file__).resolve().parents[2]); sys.path.insert(0, str(R / "tools" / "wasmsim")); sys.path.insert(0, str(R / "plugin"))
import wasmmeter
data = open(sys.argv[1], "rb").read()
extra = tuple(f"{n}:0" for n in sys.argv[3:])
good = ()
for e in extra:
    try:
        wasmmeter.meter(data, wasmmeter.DEFAULT_SCOPES + good + (e,)); good += (e,)
    except Exception as ex:
        print("scope refused:", e, ex, file=sys.stderr)
out, names = wasmmeter.meter(data, wasmmeter.DEFAULT_SCOPES + good)
open(sys.argv[2], "wb").write(out); print(names)
