# What runs

<!-- generated: version -->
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
<!-- end -->

## Built-in functions and types

<!-- generated: builtins -->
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
