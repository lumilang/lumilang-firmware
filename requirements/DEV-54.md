# DEV-54 — A task holds internal stack only while it has work, and every cut stack is watched

## need

Task stacks are the largest internal-RAM consumer after the draw buffers: 90,368 B over 17 resident tasks on the
esp32s3 ship image, and 102,656 B once the calculator has run (glass, 2026-11-26). Several hold a full stack for
work that runs once an hour, only while a person types on a console, or only while one app is open, and one is
sized for verbs its set may not carry.

## accepts

- **One console task, there only while somebody types.** The UART and the native-USB setup consoles are read by one task that the first byte on either starts and a quiet minute ends; a line typed on either is dispatched exactly as before, also while an update downloads or a server does not answer, and one that finds no room for the task waits in the driver for up to 2 s; after that each line is refused with `out of memory` and only `restart` works, both without taking memory; the rest of a line whose start was dropped, at that point or after the quiet minute, runs nothing (host: `panel/test/test_setup_door.c`; the dispatch path stays bounded by `tools/stackbound.py`'s `restore`)
- **The update check borrows the plugin worker.** No `ota_watch` task exists: a timer queues the manifest check on the plug worker's firmware slot at the same rhythm, and a person's check, a wake check and a channel change still run at once
- **The wasm worker ends with its last module.** Closing the last open module (or a failed open) ends the worker thread; the next open starts a new one (host and QEMU esp32c3: calculator opened, closed, opened)
- **The touch task's stack is in PSRAM on esp32s3**, proven flash-free by `tools/stackbound.py` (DEV-35), internal when PSRAM is absent
- **mqtt-link's stack follows its broker and its set.** 6,144 B on esp32s3 with a plaintext broker, 12,288 B on `mqtts://`, on a chip not measured, or when a composed plugin's verbs need it (`control_stack` in its plugin.json); plugc refuses a plugin registering control verbs without `control_stack`
- **IDF's timer and lwIP tasks are sized from their measured use on esp32s3:** 2,560 B each in `sdkconfig.defaults.esp32s3` (plus IDF's 512); other chips keep IDF's defaults until measured
- **Every changed stack is watched.** `up/input` carries `stk` with used and size per watched task; `tools/stackmargin.py check` fails above 75 % of a size (DEV-21's margin), run by `plugin/test/test_qemu.py`'s `shipwasm` case on QEMU (calculator open, then closed: the worker ends) and on glass after the heaviest measured path

## note

Measured 2026-11-26 on the dlc35010r: `a research note kept outside this repository`. Merging the log sink's MQTT client into mqtt-link's is a design only.
