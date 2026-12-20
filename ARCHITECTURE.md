# Architecture

A map for a reader arriving at this repo fresh: what runs, what it's built
from, and where each piece is actually governed. Describes `main` at commit
`88659bca` (2026-09-12) — treat any open PR referenced below as not yet part
of this architecture.

What this doesn't restate, and where that lives:
- `README.md` — the register, the project layout, working on it day to day.
- `CLAUDE.md` — orientation, standing rules, the tier ladder, the RAM budget.
- `DOCS.md` — how docs in this repo are written.
- `ENVIRONMENTS.md` — the tier ladder as a capability matrix.
- `plugin/CLAUDE.md` — the plugin architecture's own detail and traps.
- `panel/PARTITIONS.md` — the partition tables, byte-exact.

## One firmware, no UI compiled in

`panel/` is the one application a board runs in service — the product, and
the only firmware that ships (`requirements.yml`'s `projects:` block). It
carries no UI of its own; the server describes what's on screen. `plugin/`
is the plugin architecture: format, composer and capabilities that produce
the IDF components linked into `panel/`. There is no dynamic linker on an
ESP32, so `plugin/plugc.py` resolves a chosen plugin set into ordinary IDF
components at *build* time; a panel gains a *new plugin id* only through a
new OTA image. An already-linked WASM-hosted plugin's own module bytes are
the one exception — see WASM/WAMR below.

## Runtime shape

FreeRTOS tasks actually created in `panel/main/*.c` on `main`:

| task | file:line | stack (words) | priority | core |
|---|---|---|---|---|
| `lvgl` | `panel/main/main.c:655` | 12288 | 5 | pinned 0 |
| `touch` | `panel/main/panel_display.c:1081` | 3072 | 6 | pinned 1 |
| `mqttlog` | `panel/main/panel_mqtt_log.c:383` | 4096 | 3 | any |
| `ota_watch` | `panel/main/panel_ota.c:528` | 8192 | 3 | any |
| `ota` | `panel/main/panel_ota.c:552` | 8192 | 4 | any |
| `panel_setup` | `panel/main/panel_setup.c:566` | 6144 | 4 | any |
| `wifiscan` | `panel/main/panel_wifi.c:183` | 4096 | 4 | any |
| `sim_ctrl` | `panel/main/sim_control.c:179` | variable | 5 | any (QEMU/sim only) |

LVGL's own pool is `CONFIG_PANEL_LVGL_POOL_SIZE` (`panel/sdkconfig.defaults` and the class fragments) on
ESP-IDF's multi_heap: 40 KB from PSRAM (64 KB on the P4); a PSRAM-tier image whose PSRAM does not boot takes 20 KB
from the internal heap, and a silicon without PSRAM holds 20 KB as a static array, there the largest static
internal-RAM consumer in the image. See
`CLAUDE.md`'s "Internal RAM is scarce" section for the budget and its history.

## Plugin composition

`plugin/plugc.py` composes a chosen plugin set into ordinary IDF components
and links them into `panel/`; there is no dynamic linking on the device, so
a resolution failure is a build-time error, never something a board hits.
Each plugin declares a `plugin.json` (`plugin/plugin.schema.json`) whose
`kind` is `app` (has a screen, can be opened) or `library` (only publishes
capabilities to other plugins); `requires`/`provides` name capabilities by
id and semver range, and a provider is either a `cap_*` in `plugin/caps/`
or another plugin's `provides` — both resolve identically. Full detail and
traps: `plugin/CLAUDE.md`.

## Capabilities

A capability is a versioned piece of functionality compiled into the base
firmware (`plugin/caps/`), reachable by any plugin that `requires` it.
Current capabilities on `main`:

| capability | area |
|---|---|
| `cap_control` | the device's control channel (verbs in/out) |
| `cap_https` | HTTPS client requests |
| `cap_ident` | the panel's own P-256 key and certificate (SEC-10) |
| `cap_keep` | a plugin's own small key/value memory across reboots |
| `cap_ssdp` | SSDP discovery |
| `cap_store` | which manifest the panel follows |
| `cap_tcp` | raw TCP |
| `cap_time` | wall-clock/time source |
| `cap_tls` | TLS session setup |
| `cap_wasm` | the WAMR module host contract (below) |
| `cap_wol` | Wake-on-LAN |
| `cap_ws` | WebSocket client |

`cap_mqtt` is in review (PR #541, unmerged) — not part of the architecture
until it lands. See `plugin/CLAUDE.md` for how a capability is structured
and versioned.

## WASM / WAMR

`plugin/caps/cap_wasm` wraps WAMR to run a module the device did not
compile; `plugin/plugins/wasm-host/` is the generic, plugin-agnostic host
component wired against it — not specific to any one plugin.

A WASM app's linear memory exists only between `cap_wasm_open()` and
`cap_wasm_close()`, not continuously resident, so the plugin system's RAM
cost is bounded to one open app at a time, never N modules' worth.

A module exports exactly five agreed functions — the same contract native
plugins implement (`plug_api_t`): `plug_init`, `plug_view`, `plug_event`,
`plug_stop`, `plug_tick`.

The host→module import table is a module's *entire* reach: no raw pointer,
file descriptor or runtime handle is ever handed across. Every string or
buffer crosses as an `(offset, length)` pair into the module's own linear
memory, bounds-checked by WAMR before any host function runs. Five host-call
shapes cover every capability call today (`cap_wasm_host_*_fn` in
`plugin/caps/cap_wasm/include/cap_wasm.h`):

| shape | signature | use |
|---|---|---|
| `V` | `void f(void)` | fire-and-forget |
| `S` | `void f(const char *text)` | string in, no result |
| `I` | `int32 f(void)` | status / tri-state query |
| `SI` | `int32 f(const char *text)` | one-shot verb, reports success/handle/result |
| `BUF` | `int32 f(char *buf, uint32_t cap)` | named per-verb read-out; host never allocates into module memory, never holds a pointer into it past the call |

WASM-hosted plugins on `main` today: `calculator-wasm`, `clock-face-wasm`,
`wasm-add`, `wasm-bench`, `wasm-caps-probe`, `wasm-caps-resource`,
`asyncify-probe`, plus `wasm-host` itself as the generic host. Most of the
plugin set (`samsung-tv`, `sonos-remote`, `mqtt-link`, `upnp-av`, and others)
is still native as of this writing.

Direction: every plugin should eventually run hosted in WAMR rather than
natively; the dependency chain for that work is tracked in
[issue #484](https://github.com/OWNER/lumilang/issues/484).

`wasm-host` is also the one plugin that implements `plug_api_t.reload()`:
new module bytes pushed over MQTT into PluginFS can replace what it runs
without an OTA image (`panel/main/panel_plug_mqtt.c`, PLG-46–50) — a
narrower, separate mechanism from the OTA path above.

## Partitions / storage

| target | file | flash | app slots | plugin storage |
|---|---|---|---|---|
| `esp32s3` | `panel/partitions.csv` | 16 MB | `ota_0`/`ota_1`, 3,145,728 B each | `storage`, 1 MB spiffs, unmounted |
| `esp32p4` | `panel/partitions.esp32p4.csv` | 16 MB | `ota_0`/`ota_1`, 6,291,456 B each | `storage`, 1 MB spiffs, unmounted |
| `esp32` | `panel/partitions.esp32-4mb.csv` | 4 MB | `ota_0`/`ota_1`, 1,900,544 B each | `pluginstore`, 256 KiB, reserved for PluginFS's raw allocator |
| `esp32c3` (QEMU) | `panel/partitions.qemu.csv` | 4 MB | one `factory` partition, no OTA pair | `storage`, 256 KiB spiffs |

Byte-exact detail, the PLG-7/PLG-27 tension and the escape-valve design:
`panel/PARTITIONS.md`.

## Tier ladder

Work is proved on a ladder of tiers, not on hardware first: tinylab (host,
seconds) → full lab (QEMU, boots a real esp32c3 target) → glass (a real
board over the broker). `ENVIRONMENTS.md` is the capability matrix for which
tier proves what.

## Where to go next

- `README.md` — register, layout, day-to-day workflow.
- `CLAUDE.md` — standing rules, tier ladder, RAM budget.
- `DOCS.md` — documentation doctrine.
- `ENVIRONMENTS.md` — tier capability matrix.
- `plugin/CLAUDE.md` — plugin architecture detail and traps.
- `panel/PARTITIONS.md` — partition tables.
- `plugin/caps/cap_wasm/include/cap_wasm.h` — the WAMR import/host-shape
  contract.
- [Issue #484](https://github.com/OWNER/lumilang/issues/484) —
  the all-WAMR direction.
