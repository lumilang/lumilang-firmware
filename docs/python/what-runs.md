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

## Modules

<!-- generated: modules -->
| Module | What is in it |
|---|---|
| `asyncio` (network, newer firmware) | `CancelledError`, `create_task`, `current_task`, `Event`, `gather`, `get_event_loop`, `Lock`, `new_event_loop`, `run`, `sleep`, `sleep_ms`, `Task`, `TimeoutError`, `wait_for`, `wait_for_ms` |
| `calendar` (network, newer firmware) | `timegm` |
| `errno` | the numbers of an `OSError`, such as `ETIMEDOUT` |
| `json` | `dumps`, `loads` |
| `lumilang` | the screen, timers, the web, keys: the next pages |
| `math` | `acos`, `asin`, `atan`, `atan2`, `ceil`, `copysign`, `cos`, `degrees`, `e`, `exp`, `fabs`, `floor`, `fmod`, `hypot`, `inf`, `isfinite`, `isinf`, `isnan`, `log`, `log10`, `log2`, `modf`, `nan`, `pi`, `pow`, `radians`, `sin`, `sqrt`, `tan`, `tau`, `trunc` |
| `time` (network, newer firmware) | `gmtime`, `localtime`, `ticks_add`, `ticks_diff`, `ticks_ms` |
<!-- end -->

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
| `datetime` | `time.localtime()` on newer firmware |
| `struct` | `int.from_bytes(piece, "big")` |
| `threading` | tasks: [waiting without standing still](waiting.md) |
| `eval()`, `exec()` | nothing: all code comes with the app |
