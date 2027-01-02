# What runs

<!-- generated: version -->
The panel runs MicroPython 1.29.0: Python 3 with f-strings, classes, generators and exceptions, and a small library.
<!-- end -->

| Board | Apps | Apps with the network |
|---|---|---|
| ESP32-S3 with PSRAM, ESP32-P4 | yes | yes |
| ESP32-S3 with 4 MB flash and quad PSRAM | yes | no |
| ESP32-C3, ESP32, any board without PSRAM | no | no |

An app asks for the network in its `plugin.json` with `"hardware": {"network": true}`. A person allows it on the panel when the app
opens for the first time. What is marked "network" below is there only then.

## Versions

Python on the panel has a version of its own. Firmware up to the release of 1 January 2027 has 1.0, newer firmware has 1.1. What this
guide marks "newer firmware" came with 1.1. The second number rises when something is added.

You don't have to write down which version your app needs. It is read from the script when the app is built for the store, and a panel
with an older version is not offered the app. An app that should run on both asks first:

```python new
import lumilang

NEW = getattr(lumilang, "version", (1, 0)) >= (1, 1)
if NEW:
    from datetime import date
    print(date(2027, 1, 4).isoformat())
else:
    print("no dates on this panel")
```
```text
2027-01-04
```

Only `async` and `await` can't be asked for: a panel with 1.0 can't read a script that holds them.

## Modules

<!-- generated: modules -->
| Module | What is in it |
|---|---|
| `asyncio` (network, newer firmware) | `CancelledError`, `create_task`, `current_task`, `Event`, `gather`, `get_event_loop`, `Lock`, `new_event_loop`, `run`, `sleep`, `sleep_ms`, `Task`, `TimeoutError`, `wait_for`, `wait_for_ms` |
| `calendar` (network, newer firmware) | `timegm` |
| `datetime` (network, newer firmware) | `date`, `timedelta` |
| `errno` | the numbers of an `OSError`, such as `ETIMEDOUT` |
| `json` | `dumps`, `loads` |
| `lumilang` | the screen, timers, the web, keys: the next pages |
| `math` | `acos`, `asin`, `atan`, `atan2`, `ceil`, `copysign`, `cos`, `degrees`, `e`, `exp`, `fabs`, `floor`, `fmod`, `hypot`, `inf`, `isfinite`, `isinf`, `isnan`, `log`, `log10`, `log2`, `modf`, `nan`, `pi`, `pow`, `radians`, `sin`, `sqrt`, `tan`, `tau`, `trunc` |
| `time` (network, newer firmware) | `gmtime`, `localtime`, `ticks_add`, `ticks_diff`, `ticks_ms` |
<!-- end -->

## Dates

On newer firmware an app with the network has `date` and `timedelta`, as on a computer but for whole days:

```python new
from datetime import date, timedelta

pickup = date.fromisoformat("2027-01-04")
print(pickup, pickup.weekday() == 0, pickup + timedelta(weeks=2))
print((date(2027, 3, 1) - pickup).days, "days")
print("MÜLL".casefold() == "müll".casefold())
```
```text
2027-01-04 True 2027-01-18
56 days
True
```

`date.today()` is the panel's day; until the panel knows the time it is in 1970. Dates compare and sort. There is no `strftime()`: build a
text from `.day`, `.month` and `.year`.

## Built-in functions and types

<!-- generated: builtins -->
`abs`, `all`, `any`, `bin`, `bool`, `bytes`, `callable`, `chr`, `classmethod`, `dict`, `dir`, `divmod`, `enumerate`, `float`, `getattr`, `hasattr`, `hash`, `hex`, `int`, `isinstance`, `issubclass`, `iter`, `len`, `list`, `map`, `max`, `min`, `next`, `object`, `oct`, `ord`, `pow`, `print`, `range`, `repr`, `reversed`, `round`, `setattr`, `slice`, `sorted`, `staticmethod`, `str`, `sum`, `super`, `tuple`, `type`, `zip`.

Not there: `bytearray`, `filter`, `format`, `frozenset`, `input`, `open`, `property`, `set`.
<!-- end -->

## Not here, and what to take instead

| You look for | Take |
|---|---|
| `time.sleep()` | `lumilang.every()`, or `await asyncio.sleep()`. An app never stands still: a tap would have to wait |
| `requests`, `urllib`, `socket` | `lumilang.http`: [the web](web.md) |
| `open()`, `os`, `pathlib` | there are no files: [what an app keeps](keeping.md) |
| `re` | `find()`, `split()`, `partition()`, `startswith()`; for JSON the filter in [the web](web.md) |
| a time of day in `datetime` | `time.localtime()` on newer firmware. `datetime` has whole days only: [dates](#dates) |
| `text.lower()` for letters such as `Ä` | `text.casefold()` on newer firmware with the network: `lower()` knows A to Z only |
| `struct` | `int.from_bytes(piece, "big")` |
| `threading` | tasks: [waiting without standing still](waiting.md) |
| `eval()`, `exec()` | nothing: all code comes with the app |
