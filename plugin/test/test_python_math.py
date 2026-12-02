#!/usr/bin/env python3
"""test_python_math - the panel's `math` (python_math.c over LumiLang's number functions) against CPython's double results.

    python3 plugin/test/test_python_math.py [--table]

Every function runs over the inputs below on the python capability and in CPython; a result passes within 1e-3, absolute below 1 and
relative above (LumiLang's sine table is 5.1e-5 absolute), a call CPython refuses must raise the same exception, and log10 is exact on
the powers of ten a unit converter floors. `--table` prints each function's worst error. @req PLG-176
"""
import argparse
import math
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_python_compatibility as compatibility  # noqa: E402

TOLERANCE = 1e-3
LOG_SPACED = [10.0 ** exponent / 3 for exponent in range(-6, 10)]
ANGLES = (0, 0.5, 1, 2, 3, -1, 10, 100)
WHOLE_INPUTS = (-2.5, -2.0, -0.5, 0, 0.5, 2.5, 5, 1234.9)
CASES = {
    "sqrt": [(value,) for value in (0, 0.25, 1, 2, 144, 1e6, 12345.678)],
    "exp": [(value,) for value in (-5, -1, 0, 0.5, 1, 2.5, 10, 80)],
    "log": [(value,) for value in (0.001, 0.5, 1, 2, 10, 12345.6)] + [(8, 2), (100, 10), (5, 3)],
    "log2": [(value,) for value in (0.001, 0.5, 1, 2, 3, 1000, 12345.6)],
    "log10": [(value,) for value in (1, 10, 100, 1000, 0.1, 0.5, 2, 3, 7, 12345.6, 0.00123, *LOG_SPACED)],
    "sin": [(value,) for value in ANGLES],
    "cos": [(value,) for value in ANGLES],
    "tan": [(value,) for value in (0, 0.5, 1, -1, 1.2, 3)],
    "asin": [(value,) for value in (-1, -0.5, 0, 0.3, 1)],
    "acos": [(value,) for value in (-1, -0.5, 0, 0.3, 1)],
    "atan": [(value,) for value in (-10, -1, 0, 0.5, 1, 100)],
    "atan2": [(1, 1), (-1, 1), (1, -1), (-1, -1), (0, 1), (1, 0), (3, 4)],
    "hypot": [(3, 4), (5, 12), (0.1, 0.2)],
    "pow": [(2, 10), (2, 0.5), (10, -2), (-2, 3), (0.5, 2), (9, 0.5), (2, -0.5), (7, 1.5), (0, 0), (0, 3)],
    "fabs": [(value,) for value in (-2.5, 0, 3)],
    "floor": [(value,) for value in WHOLE_INPUTS],
    "ceil": [(value,) for value in WHOLE_INPUTS],
    "trunc": [(value,) for value in WHOLE_INPUTS],
    "fmod": [(7, 3), (-7, 3), (7.5, 2), (1, 0.3)],
    "copysign": [(3, -1), (-3, 1), (2, 0.5)],
    "degrees": [(value,) for value in (0, 1, math.pi, -2)],
    "radians": [(value,) for value in (0, 90, 180, -45.5)],
}
REFUSED = ["sqrt(-1)", "log(0)", "log(-1)", "log2(0)", "log10(0)", "log10(-5)", "asin(2)", "acos(-2)", "pow(0, -1)", "pow(-8, 1 / 3)",
           "fmod(1, 0)", "exp(1000)", "log(2, 1)", "log(2, 0)"]
PREDICATES = ("isnan", "isinf", "isfinite")
SPECIAL = (("math.inf", math.inf), ("-math.inf", -math.inf), ("math.nan", math.nan), ("1.0", 1.0))


def script() -> str:
    lines = ["import math"]
    for name, cases in CASES.items():
        for index, case in enumerate(cases):
            lines.append(f"print('{name}', {index}, math.{name}({', '.join(map(repr, case))}), sep=';')")
    lines += [f"print('modf', {value!r}, *math.modf({value!r}), sep=';')" for value in (-2.5, 2.25, 0.0)]
    lines += [f"print('{name}', {', '.join(f'math.{name}({text})' for text, _ in SPECIAL)}, sep=';')" for name in PREDICATES]
    lines.append("print('constants', math.pi, math.e, math.tau, math.inf, math.nan != math.nan, sep=';')")
    for call in REFUSED:
        lines.append(f"try:\n    print('refused', {call!r}, math.{call}, sep=';')\nexcept Exception as error:\n    print('refused', {call!r}, type(error).__name__, sep=';')")
    lines.append("print('floors', *[math.floor(math.log10(10.0 ** exponent)) for exponent in range(-3, 10)], sep=';')")
    return "\n".join(lines) + "\n"


def error(got: float, want: float) -> float:
    return abs(got - want) / max(1.0, abs(want))


def reference_exception(call: str) -> str:
    try:
        eval(f"math.{call}", {"math": math})
    except Exception as exception:
        return type(exception).__name__
    return "returned"


def judge(row: list, worst: dict) -> list:
    """The failures one output line shows."""
    kind = row[0]
    if kind in CASES:
        case = CASES[kind][int(row[1])]
        want, got = float(getattr(math, kind)(*case)), float(row[2])
        worst[kind] = max(worst.get(kind, (0.0, ())), (error(got, want), case), key=lambda pair: pair[0])
        return [f"{kind}{case}: panel {row[2]}, CPython {want}"] if error(got, want) > TOLERANCE else []
    if kind == "refused":
        return [f"{row[1]}: panel {row[2]}, CPython {reference_exception(row[1])}"] if row[2] != reference_exception(row[1]) else []
    if kind == "floors":
        return [f"floor(log10(10.0 ** k)) for k in -3..9: {row[1:]}"] if list(map(int, row[1:])) != list(range(-3, 10)) else []
    if kind == "modf":
        return [f"modf({row[1]}): {row[2:]}"] if tuple(map(float, row[2:])) != math.modf(float(row[1])) else []
    if kind in PREDICATES:
        want = [str(getattr(math, kind)(value)) for _, value in SPECIAL]
        return [f"{kind}: {row[1:]}"] if row[1:] != want else []
    want = [math.pi, math.e, math.tau, math.inf]
    return [f"constants: {row[1:]}"] if row[-1] != "True" or any(error(float(got_text), want_value) > 1e-6 for got_text, want_value in zip(row[1:5], want)) else []


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--table", action="store_true", help="print each function's worst error against CPython's double")
    arguments = parser.parse_args()
    worst, failures = {}, []
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        binary = compatibility.build(work, 64)
        (work / "math_cases.py").write_text(script())
        run = subprocess.run([str(binary), str(work / "math_cases.py")], capture_output=True, text=True, timeout=60)
    if run.returncode:
        print(run.stdout + run.stderr)
        return 1
    for line in run.stdout.splitlines():
        failures += judge(line.split(";"), worst)
    if arguments.table:
        for name, (value, case) in worst.items():
            print(f"  {name:9} worst {value:.2e} at {case}")
    for failure in failures:
        print("  FAIL ", failure)
    print(f"test_python_math: {sum(map(len, CASES.values()))} calls over {len(CASES)} functions, {len(REFUSED)} refused calls, {len(failures)} failed")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
