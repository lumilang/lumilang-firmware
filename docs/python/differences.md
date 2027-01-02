# Python here and Python on a computer

The panel runs [MicroPython](https://micropython.org): the same language with a small library. Most code runs as it is. These lists
are made by running each line on both.

<!-- generated: differences -->
| Code | Here | On a computer | Write here |
|---|---|---|---|
| `print(len({1, 1, 2}))` | `SyntaxError` | `2` | a dict: `len({1: 1, 2: 1})` |
| `print("a-b".replace("-", " ").title())` | `AttributeError` | `A B` | `upper()` of the first letter |
| `print("7".zfill(3))` | `AttributeError` | `007` | `"%03d" % 7` |
| `print("ab".ljust(4, "."))` | `AttributeError` | `ab..` | `"%-4s" % "ab"`, with spaces |
| `print(list(filter(None, [0, 1])))` | `NameError` | `[1]` | `[x for x in items if x]` |
| `match 1: case 1: print(1)` | `SyntaxError` | `1` | `if` and `elif` |
| `print((n := 2) + n)` | `SyntaxError` | `4` | an assignment on its own line |
| `import random; print(random.choice([1]))` | `ImportError` | `1` | `lumilang.uptime()` as a start |
| `from datetime import date; print(date(2027, 1, 2))` | `ImportError` | `2027-01-02` | text such as `2027-01-02`, which also sorts |

The same on both:

- `print("{:*>5}".format("ab"))`
- `print(f"{21.5:.1f}")`
- `print([1, 2, 3, 4][::2])`
- `print(list(map(abs, [-1, 2])))`
- `print(round(21.456, 1))`
- `print("ü".encode())`
- `def f(a: int) -> str: return str(a) print(f(1))`
- `print(sorted([3, 1], reverse=True))`
- `import json; print(json.loads("[1, null]"))`
<!-- end -->

Different as well:

- A whole number above 1,073,741,823 raises `OverflowError`; on newer firmware an app with the network can go far beyond that.
- Numbers with a fraction have about seven digits. Count money in cents.
- There is no `pip`. An app is one script of its own.
- An error's text can differ. Compare its type, not its words.
