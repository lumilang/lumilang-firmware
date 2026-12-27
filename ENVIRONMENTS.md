# Environments — what each one proves, and what it cannot

`CLAUDE.md`'s "tier ladder" states what each rung compiles, links and boots.
`TESTING.md` reads the same ladder for what *kind* of correctness claim a
check backs. This is neither: it is the environment itself — for each place
a change can be run, what is real there and what is a stand-in, what it
costs to reach, and which one to pick for a given change. Not restated:
`plugin/host/README.md`'s own tier matrix (the authoritative, line-by-line
account of the host harness), `panel/CLAUDE.md`, `android/README.md`,
`.claude/skills/lab/SKILL.md`, `.claude/skills/esp32-sim/SKILL.md`,
`.claude/skills/rapid-render/SKILL.md`, `.claude/skills/board-mqtt/SKILL.md`
and `.claude/skills/board-flash/SKILL.md` — this links to each rather than
repeating it.

Written after one session where three real bugs were caught, or only
finally confirmed, by the one tier below all the others: the real board.
Every tier short of it had been green. That is not a failure of those
tiers — it is what they were always honest about not covering, read here in
one place instead of scattered across the docs above.

## The matrix

| Environment | What it is | Real | Faked / absent | Cost to reach |
|---|---|---|---|---|
| **Host — tier 1** (`plugin/host/harness.py test`) | A plugin's own C, `cc`-compiled, ASan+UBSan by default (PLG-91) | `panel/components/plug/plug.c`, the real composer | LVGL, all capabilities (network, storage, WASM by default), no render, no event loop | tinylab, ~4 s; the build itself is ~0.2 s |
| **Host — tier 2** (`harness.py render`) | One document, one plugin, rendered | LVGL (host-built from the target's own `CONFIG_LV_*`), `lumilang.c` | Every capability still faked; no plugin lifecycle beyond `view()` | tinylab; ~2 s link, ~9 ms/geometry |
| **Host — tier 2b** (`harness.py os`) | The whole OS, booted on the build machine | `panel/main/*.c` unchanged, a real event loop, real task baton-passing | Capabilities still faked (`plugin/host/fakes/`); no scheduler (exactly one thing runs at a time — no race a device can hit is reachable here); no memory pressure (glibc `malloc`, not a 96 KB IDF heap) | tinylab; ~7 s cold, <1 s warm |
| **`lumilang/render_harness`** (rapid-render) | A LumiLang document to a PNG, no plugin compile at all | Real host LVGL, real layout | No plugin C, no capabilities, no event loop, no taps — a picture, not a running system | tinylab, ~4 s pod + ~45 s first build |
| **QEMU / espsim, headless** (tinylab) | The same image booted under the same emulator, with a display backend nobody can look at (`-display sdl`, SDL's dummy video driver) | Everything the full-lab row's "Real" column names except the picture: the boot, the UI loop, `plug_tick()`, the deferred control verbs (`@@MEM`/`@@INFO`/`@@HEALTH`), a widget tree, taps by widget name | Pixels. `espsim shot`, `desktop`, `frame` and the VNC bridge refuse here, so anything decided by *looking* needs the row below. Also no emulated NIC | `labctl tiny`, ~4 s, ~23 MB workspace; `labctl grow` converts it in place when a screenshot is needed. LAB-17 |
| **QEMU / espsim** (full lab) | A real ESP-IDF image, booted under emulation | Real IDF: espsim boots the **esp32c3**, `qemu-system-xtensa` an esp32s3 built with `PANEL_SIM=1` (skill `esp32-sim`), never a board's own S3 image; a real lwIP stack (DHCP/DNS/TCP/TLS) over an emulated NIC; real screenshots, real taps | No Wi-Fi (`esp_wifi_*` never runs — SLIRP sits above the netif); no multicast/broadcast (SSDP, mDNS unreachable — LAB-10/LAB-11 `next`); no second core; no real heap pressure on the shipping chip (it's c3, not s3) | `labctl new`, ~45–51 s, ~391 MB writable layer per start |
| **Real esp32/esp32s3 build** (CI `probe`/`panel`, or `plugc.py build`) | The pinned toolchain, cross-compiling and linking for the real target | The real compiler, the real link — proves the four IDF-v6.1 API breakages (2026-09-03) that a green tinylab never saw | Nothing runs; a linked `.bin` is never executed | tinylab carries both cross toolchains; a new set is ~4 min, a rebuild of the same `--name` ~20 s |
| **Glass** (`disp/admin`, one real test board) | The real esp32s3, the real display, the real radio | Real internal-DRAM pressure, real DMA/LCD timing, real Wi-Fi/multicast, real accelerometer/orientation, real OTA end to end, the `#if !PANEL_SIM` regions that compile nowhere else | Nothing — this is the only tier with no stand-in | `.claude/skills/board-mqtt`, `board-flash`; one board, can go offline, `--i-can-power-cycle-this-board` risk on a probationary image, **zero CI access** (below) |
| **Android — `--selftest`** | `panel_boot`/`panel_pump`/`panel_touch` linked and driven on the host, real ssdp substituted for its fake | The panel's own compiled functions, a scripted finger | No device, no emulator (no `/dev/kvm` anywhere in this cluster), no JNI/Java layer exercised, no real touch | tinylab |
| **Android — CI job** (`android app (POC)`) | A real NDK/SDK compile of the APK | JNI symbols resolve (`-Wl,--no-undefined`), a well-formed signed APK | Whether it runs on a phone — `android/README.md` states this as the honest, open gap | self-hosted `k3s` runner, cold-fetches ~3.7 GB of JDK/SDK/NDK once |
| **CI as a whole** (`.github/workflows/build.yml`) | Every job above except glass, gated by `tools/ci_changes.py` (CI-9) | Everything each job's row above says | **Never touches the real board.** Confirmed by reading the whole file: the `panel` job does hold a broker credential — `panel/CLAUDE.md`'s "PROD-BLOCKER" section has the DEV-14 mechanism — but only to compile it into the shipped image; no job itself opens a connection to the broker or drives a board with it, and no job calls `otaflash.py` against a real device. `test_otaflash.py` proves the wire protocol's bytes on a host with no board or broker at all. A green CI run is silent about glass by construction, not by oversight | — |

## The decision guide

| The change touches… | Minimum tier that can actually prove it | Why |
|---|---|---|
| Plugin parsing/decision logic, a `view()`'s JSON | Host tier 1 | It's a pure function of bytes in, bytes out — nothing below tier 1 exercises less of it for the same claim |
| Screen layout, touch-target sizing | Host tier 2/2b (`uicheck.py` against a `TREEDUMP.md` dump), or `render_harness` for a quick look | Real LVGL, real layout math; neither needs a device |
| ESP-IDF API surface, an IDF-version bump | A real `probe`/`panel` build (or `plugc.py build`) | The host harness is a different compiler on a different libc — see the "Real esp32/esp32s3 build" row above for what that difference actually caught |
| The boot sequence, the whole system wired together, DHCP/DNS/TCP/TLS against cluster services | QEMU (espsim) | The only automated tier that boots a real target end to end; nothing below it runs `app_main()` on real IDF |
| Protocol behaviour against a **specific real external device** — an exact response shape, a real device's current byte count | **Nothing short of the real device**, repeatedly | A host-tier fixture is a byte-for-byte capture frozen at the moment it was taken. `samsung_tv.c`'s `tv_info()` reads into a fixed `char body[1024]`; the mock fixture used in host tests was 727 bytes, comfortably inside it, because that is what the TV answered when it was captured. The real TV's answer grew to 1,276 bytes since — over the buffer — and no host-tier or QEMU run could ever have caught it, because the fixture cannot grow on its own. `requirements/PLG-19.md`'s own note says the same thing about the whole plugin: "never verified against a real set" |
| Real RAM/heap pressure, real fragmentation | Glass | Host tier 2b has gigabytes and no `MALLOC_CAP_INTERNAL`; QEMU is esp32c3, not the esp32s3 that ships — PLG-15's failure path is untestable below glass |
| Real Wi-Fi, real SSDP/multicast loss against a real responder | Glass | QEMU's SLIRP carries no multicast or broadcast at all (`esp32-sim/SKILL.md`); a host-tier fake records what the plugin *passed*, not what went on the wire |
| Orientation, DMA/LCD timing, anything in `panel_display.c` or an `#if !PANEL_SIM` region | Glass, exclusively | These regions link on no lab tier at all — not host, not QEMU. UI-18's rotation bug went through a PR, two source-level investigations and a shipped candidate fix, all host-tier or reasoned-from-source, before a real board's photo (2026-09-09) gave the first direct evidence the symptom was even real |
| End-to-end OTA/MQTT behaviour against the one real board's actual running state | Glass | `test_otaflash.py` proves the wire protocol; it proves nothing about what the device's own state machine does on receipt. The `plugin_manager.c` stale-catalogue bug was found once (2026-09-02) and left unfixed; a pod-side `curl` of the same manifest URL proved the *catalogue content* was fine — a different, insufficient claim from proving the *board's own fetch/render path* works. It was only actually re-confirmed and fixed by driving `disp/admin` live over MQTT and reading real `up/log` during a real fetch |
| Android runtime behaviour | **Nothing in this environment** | No NDK/SDK/emulator/device exists anywhere in this cluster short of CI's own cold JDK/SDK/NDK fetch for a link-only build. `--selftest` is the ceiling this project can prove without new infrastructure |

## What agreement across tiers looks like

Not every gap ends in a bug only glass caught. PLG-45's root cause — a
single-shot SSDP `M-SEARCH` over lossy UDP — was diagnosed as the same bug
behind discovery failing on **both** Android and the real board, because
Android's `panel_ssdp()` and the board both call the identical compiled
`cap_ssdp_search()`. The fix was built and regression-tested at host tier
(`test_ssdp_wire.c` forks a real, unfaked UDP responder on loopback),
proving the retry-and-dedupe logic against a real wire protocol, on a real
socket, with no board and no real RF loss involved. Where this matters
for tier selection is that the *bug*
needed a real board to be seen at all (row 7 of `plugin/host/README.md`'s
matrix: "protocol conformance against a real device… nothing, open"), while
the *fix*, once the mechanism was known, could be proven correct at the
tier below it. Read both halves before assuming a host-tier green run
either proves too much or too little.

## Reading a "done" entry against this table

`reqtrace show <ID>` prints the register's own `glass:` field — empty until
a board has actually run the change (`panel/CLAUDE.md`, "Traps" — "Real
hardware is still mostly unexercised"). This table is what to check *before*
that field is filled: whether the tier that produced a green run was ever
capable of seeing the thing the requirement claims.
