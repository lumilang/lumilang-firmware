# RAM-MEASURING — how an internal-RAM figure actually gets taken

This is `MEASURING.md`'s doctrine (MEA-1) applied to one specific, recurring
question: what does a change cost in the internal RAM (`DIRAM` — ESP-IDF's
dual-mapped D/IRAM region) a real esp32/esp32s3 target links against.
`MEASURING.md` says what a number has to carry before a decision may rest on
it; this file is the part that was missing — the actual, runnable commands,
so the next person answers the question instead of re-deriving the technique.

**Why this file exists rather than staying implicit.** On 2026-09-03, three
independent investigation agents each rediscovered a different one of the
four methods below from scratch, at the cost of a real lab session and a
long report each: a per-archive `DIRAM` breakdown
(`~/research/mqtt-memory-fit.md`), a composed-vs-minimal build delta to
isolate one plugin's cost (same report), `heap_caps_get_free_size` bracketing
for dynamic allocation a static link table cannot see (same report, flagged
but not done), and `cJSON_InitHooks` + `heap_caps_get_allocated_size` for a
document's per-value heap cost (`~/research/json-ram-preprocessor.md`). None
of that work was wasted — it is real, worked, and cited below — but it is
exactly the kind of cost `PLG-1`'s per-archive *flash* table already exists to
avoid paying every time for *flash*. This file, and `plugin/plugc.py ram`
(method 2's composed-vs-baseline delta, automated), are the same move for
RAM.

**One number is never the whole picture, and every method below says what it
cannot see.** A static link-time table cannot see WiFi's dynamic buffers or a
task's `xTaskCreate` stack request; a heap-hooks reading of one document
cannot tell you whether the document is a transient parse or a screen's
retained state without reading the code around it. Treat "green" from one
method as a claim about that method's boundary, not about internal RAM as a
whole — the same discipline `MEASURING.md`'s `boundary` field asks of every
committed record.

## The four methods

| # | question it answers | tool | sees dynamic allocation? | needs a boot? |
|---|---|---|---|---|
| 1 | what does this *linked image* commit, statically, per component | `idf.py size-components` | no | no — link only |
| 2 | what does *this one addition* cost, isolated from everything else | `plugc.py ram` (method 1, differenced) | no | no |
| 3 | what does a runtime path actually allocate that method 1/2 cannot see | `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` bracketing | yes | yes (QEMU or glass) |
| 4 | what does one parsed JSON document cost, and is it freed or retained | `cJSON_InitHooks` + `heap_caps_get_allocated_size` | yes (parse-time) | yes (QEMU or glass) |

Reach for 1 or 2 first — they are minutes, not a boot, and they are exact for
what they measure. Reach for 3 or 4 only when the question is specifically
about a runtime allocation or a retained document, because both need a real
boot and a temporary probe.

---

## Method 1 — static per-archive breakdown (`idf.py size-components`)

What the linker committed to `DIRAM` (`.dram0.bss` + `.dram0.data`), per
archive, before a single task runs or a single byte is `malloc`'d. This is
exactly the pool `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` draws down
from at runtime.

```bash
python3 plugin/plugc.py --target esp32s3 build launcher --name launcher_only
source "$IDF_PATH/export.sh"
idf.py -C panel -B panel/sets/esp32s3/launcher_only/build \
    size-components --format json2
```

**`--format json2`, not `json`.** ESP-IDF v6.1's `idf_size` rejects bare
`json` outright (`Invalid value for '--format': 'json' is not one of
'default', 'text', 'csv', 'json2', 'tree', 'raw'`) — a toolchain-shaped
breakage in the same family as the four `CLAUDE.md` already names for
`panel_display.c`, just in a tool instead of firmware, and never exercised by
anything CI runs so nothing caught it. `json2` is the replacement and is
richer: each archive carries a `memory_types` breakdown (`DIRAM`, `IRAM`,
`Flash Code`, `Flash Data`, ...) rather than one flash total.

Read `["<archive path>"]["memory_types"]["DIRAM"]["size"]`. Verified, real,
esp32s3, IDF v6.1 (`idf6.1_py3.12_env`), built 2026-09-03 for this guide:

```json
"esp-idf/lvgl__lvgl/liblvgl__lvgl.a": {
  "memory_types": {"DIRAM": {"size": 131660, "sections": {
      ".dram0.bss": {"size": 131580}, ".dram0.data": {"size": 80}}}}},
"esp-idf/main/libmain.a": {
  "memory_types": {"DIRAM": {"size": 17094, ...}}}
```

Both figures match `~/research/mqtt-memory-fit.md`'s independently-taken
table exactly — a real cross-check, not a restatement, since that report
used the older `--format json` path by hand rather than this one.

**What this does and does not tell you.** It is exact for what the linker
committed statically. It tells you nothing about a task stack
(`xTaskCreate` allocates dynamically, at the moment a task starts, not at
link time), nothing about WiFi's dynamic RX/TX buffer pool, and nothing
about a document a plugin parses at runtime and keeps around — see methods
3 and 4.

**A boundary trap worth naming up front, because `MEASURING.md`'s WAMR case
is exactly this shape.** Summing every archive's `DIRAM` does **not** equal
`idf.py size`'s whole-image `DIRAM` total — there is an "overhead" of bytes
the link map does not attribute to any one archive (alignment, linker-script
padding, symbols with no owning `.a`). `plugc.py`'s existing flash-side
`predict()` already names and computes this same gap for flash
(`overhead = image_bytes - sum(archives.values())`); the RAM side has the
identical shape and the identical trap: quoting an archive-sum total as if it
were the whole-image total is comparing two different boundaries and will be
off by a few hundred to a few thousand bytes, silently. Say which one a
number is.

---

## Method 2 — composed-vs-baseline delta, in one command (`plugc.py ram`)

Method 1 answers "what does this whole image commit". The question that
actually comes up — "what does adding mqtt-link cost" — needs two links,
differenced, and holding the two builds comparable (same target, same
`sdkconfig`, nothing else different) is exactly the trap `plugc.py`'s
`build_signature()` already exists to catch on the flash side (`plugc
measure` failing at 1632 vs 14992 bytes for the same plugin, differenced
against builds that were not actually comparable). `plugc ram` reuses the
same `resolve()`/`build()` machinery `plugc measure`/`plugc build` do, so the
two builds it compares are guaranteed to agree on everything except the
plugin set:

```bash
python3 plugin/plugc.py --target esp32s3 ram launcher mqtt-link \
    --baseline launcher --name ram_composed --baseline-name ram_baseline
```

`ids` is the *whole* set to measure, baseline included — `launcher` has to
be named in both, or the two builds are not "baseline plus one addition",
they are two unrelated sets. `--baseline` is what to compare it against
(default: no plugins at all). Both are built (a few minutes each, same cost
as `plugc build`), then diffed archive by archive via method 1's
`component_diram()`, printing only the archives whose `DIRAM` differs and
the running total.

**What this does and does not tell you** is exactly method 1's caveat,
inherited: static, own-archive, link-time only. The command's own footer
repeats this every time it runs, on purpose — a doc caveat gets skipped, a
line printed with the answer does not.

**Worked example, run for real** (esp32s3, IDF v6.1, this guide's own
verification, 2026-09-04) — the exact command above, real output:

```
archive                                     baseline   composed    delta
esp-idf/mqtt_link/libmqtt_link.a                   0      22467   +22467
esp-idf/cap_control/libcap_control.a               0        312     +312
esp-idf/esp_libc/libesp_libc.a                   3231       3494     +263
esp-idf/main/libmain.a                          17094      17119      +25
esp-idf/cap_tcp/libcap_tcp.a                        0          6       +6
-------------------------------------------- ---------- ---------- --------
DIRAM total (own archives, not the whole image) 281744    304817   +23073
```

`cap_control` and `cap_tcp` were never named on the command line — mqtt-link
requires them, `resolve()` pulled them in, and they show up in the diff the
same as if they had been asked for explicitly; this is `plugc ram` doing
exactly what `plugc build` already does for a real composed image, not a
special case. `libmqtt_link.a`'s **+22,467** and `libcap_control.a`'s
**+312** are exact-to-the-byte matches to `~/research/mqtt-memory-fit.md`'s
independently hand-taken figures for a *different, larger* composed set
(`{calculator, clock-face, launcher, mqtt-link, plugin-manager}`) — real
evidence that a plugin's own `DIRAM` archive cost is a property of the
plugin, not of what else happens to be composed alongside it, which is the
whole premise a "what does X cost" delta depends on. That report's fuller
table (`libplugin_manager.a` +6,416, `libclock_face.a` +257,
`libcalculator.a` +76 on top of the above) is real and worth citing, but was
taken by hand against `--format json`, not reproduced by this tool in this
guide's own verification pass — this section only claims what was actually
re-run.

mqtt-link alone is the overwhelming majority of the delta, and 21,912 of its
own 22,467 bytes is one static line buffer (`MQTT_LINK_LINE_MAX`) sized from
a per-target constant (`agent_io_bytes`) rather than from what this composed
set actually sends over MQTT — see `~/research/mqtt-memory-fit.md` for the
full argument; this guide is about the method, not the conclusion.

**The archive-sum-vs-whole-image boundary, measured rather than asserted.**
`idf.py size` on the same two builds:

| | baseline (`launcher`) | composed (`launcher mqtt-link`) |
|---|---:|---:|
| whole-image DIRAM used | 283,266 | 306,330 |
| whole-image DIRAM free | 58,494 | 35,430 |

Whole-image delta: 306,330 − 283,266 = **23,064**. `plugc ram`'s archive-sum
delta above was **23,073** — a 9-byte gap, real and small for this pair,
which is the point: the gap is not a fixed constant (`MEASURING.md`'s WAMR
case shows a ~50 KB gap on a different pair of builds) and has to be
re-measured rather than assumed, even though for this composed set it is
negligible. Also note `283,266` here matches
`~/research/mqtt-memory-fit.md`'s `launcher`-alone figure exactly — the same
cross-check as above, one level up.

---

## Method 3 — dynamic bracketing (`heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`)

Methods 1 and 2 are exact and blind to anything allocated after `app_main`
starts. A task stack, WiFi's dynamic RX/TX buffer pool, and esp-mqtt's own
client buffers are all invisible to them — they are `xTaskCreate`/`malloc`
calls at runtime, drawing from the same internal pool the static tables
describe the *starting* size of.

**The panel already carries a standing hook for this — reach for it before
writing a new one.** `panel/main/ctrl_channel.c:562`'s `ctrl_health()`
reports `heap_int` (`heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`) in every
`HEALTH` reply and periodic publish (`DEV-12`/`DEV-13`, landed 2026-09-03).
Bracketing a suspect allocation is then two reads of a number the firmware
already exposes, not a new instrument:

```
# console (espsim, or a real board's UART), or the HEALTH MQTT topic if
# mqtt-link is composed — same JSON either way, same function underneath
HEALTH                      # before
<trigger the path under test — e.g. let WiFi associate, or start mqtt-link>
HEALTH                      # after — heap_int dropped by what that path cost
```

For a path `HEALTH`'s once-around sampling is too coarse for (an allocation
and its matching free both inside one tick), add a temporary bracketing pair
around the call under suspicion — the same shape `json-ram-preprocessor.md`
used via `cJSON_InitHooks` for method 4, just directly around the call
rather than through an allocator hook:

```c
size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
esp_wifi_init(&cfg);
size_t after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
ESP_LOGW(TAG, "wifi_init cost %u bytes of internal RAM", before - after);
```

Revert the temporary probe before committing, the same way
`json-ram-preprocessor.md`'s `JSONMEM` patch to `sim_control.c` was reverted
— a probe left in is a maintenance burden and a merge conflict waiting to
happen, not a feature.

**What this does and does not tell you.** It is a real, exact reading of
what is allocated *at the moment you sample* — the actual number a static
table cannot produce. It is not exhaustive: an allocation that peaks and is
freed between your two samples is invisible, and the reading is only as
representative as the moment it was taken (right after `esp_wifi_init()` is
not the same moment as "30 seconds into boot with a client connected" —
`mqtt-memory-fit.md`'s own open question about WiFi's dynamic buffer pool is
exactly this: flagged as the likely explanation for a 28,550-static-margin
vs 10,567-observed gap, but never actually bracketed, because that report
was research-only and did not touch `sim_control.c` beyond reverted probing).
This method needs a boot (QEMU or glass) — it cannot run at link time.

---

## Method 4 — per-value JSON heap cost (`cJSON_InitHooks` + `heap_caps_get_allocated_size`)

For "what does parsing and keeping this document cost", not a general
allocation. `~/research/json-ram-preprocessor.md`'s method, in full:

1. Install counting hooks through `cJSON_InitHooks()` that record, per
   allocation, both the size requested and
   `heap_caps_get_allocated_size(p)` — the block the heap actually handed
   over (the same technique `plugin/caps/cap_wasm/cap_wasm.c` already uses
   for the wasm runtime).
2. Sample `esp_get_free_heap_size()` before the parse, after the parse, and
   after `cJSON_Delete()`. The middle-minus-first delta is what the document
   costs while alive; the middle-minus-last (should be ≈0, and checking that
   it is is the negative control — see below) confirms nothing else leaked
   during the window.
3. On the host, cross-check with the same hooks around IDF's own vendored
   `cJSON.c` in a standalone program, plus a walk of the parsed tree
   counting values. `sizeof(cJSON)` — read out of an object file the target
   compiler actually produced, not assumed — was 40 bytes identically on
   `xtensa-esp32s3-elf`, `xtensa-esp32-elf` and `riscv32-esp-elf`; the host
   projection `nodes × 40 + string bytes` reproduced the device's figure
   exactly for all ten documents checked.

Verified, real, ESP32-C3 under QEMU, IDF 5.5, cJSON 1.7.19 (from the report):

| document | text (B) | values | heap consumed | B/value |
|---|---:|---:|---:|---:|
| `ui_clock.c` DOC | 1,138 | 104 | 7,116 | 68.4 |
| `navbar.c` PILL_DOC | 272 | 22 | 1,524 | 69.3 |

**What this does and does not tell you.** It gives an exact, per-document
heap cost at the moment of parse. It does **not** by itself say whether that
cost is a transient peak (parsed, used, freed within one function — sites 3
through 6 in the report's classification, an OTA manifest or a store
catalogue) or a retained cost held for the life of a screen (sites 1 and 2 —
`lumilang.c`'s `s_doc_owned`/`s_state_owned`, kept because widgets hold raw
pointers into the parsed tree). Telling those apart needs reading the code
around the parse site, not just the allocator reading — the report's whole
recommendation turns on `lumilang_render()`'s file-scope `cJSON_Delete(...);
... = doc;` pattern being retention, not a spike, and that fact is not
visible to `cJSON_InitHooks` alone.

---

## Every method needs its own negative control (`MEASURING.md`'s doctrine)

A harness nobody has seen fail is not evidence. Each method above has a
cheap one, already run for real by the reports it is drawn from:

- **Method 1/2**: build the set *without* the thing under test and confirm
  the archive disappears or its `DIRAM` figure changes — `plugc.py ram`'s
  own two-build design makes this automatic rather than a separate step.
- **Method 3**: feed the bracketed call something that allocates nothing (a
  malformed request, a call that returns early) and confirm the reading does
  not move; feed it something that allocates a known amount and confirm it
  does.
- **Method 4**: a malformed document should report `ok=0`, zero values, and
  an unmoved free-heap reading — if it instead reports a plausible-looking
  number, the probe is measuring something other than the parse.

## Stale-toolchain trap specific to this measurement (LAB-12)

Every method above needs a real target link, and the lab pod producing it
has to be the toolchain the register actually pins
(`tools/idfcheck.py check`) — a lab silently running the cached-first image
(LAB-12: every fresh tinylab observed 2026-09-03 came up on the old
`espressif/idf:v5.5.5` instead of the pinned `v6.1`) still produces a number,
just one for a different toolchain than the one the register and CI build
against. Run `python3 tools/idfcheck.py check` in the lab before trusting a
figure it produced badly enough to commit or decide on.

## Fitting a RAM figure into MEA-1's doctrine

None of the above is itself a `benchmarks/` record. It becomes one — with
`boundary` (own-archive sum vs whole-image total; static vs retained-heap;
peak vs steady-state), `baseline`, `where` (target, toolchain, `sdkconfig`,
which of those were asserted from the build's own output), `negative_control`
and `doubt`/`error_sources` — at the moment a decision starts leaning on the
number and will later have to be defended (`MEASURING.md`'s
`committed_because` trigger). `MEA-1`'s WAMR case is the cautionary example:
four flash figures for one runtime, none reconciled, because none stated its
own boundary. A RAM figure carrying no boundary is exactly as undefendable.

## See also

- `~/research/memory-optimization-reference.md` — **what has already been
  measured.** This file is the method; that one is the map: what has shipped,
  what is open in a draft PR, what is measured and unactioned, what turned out
  to be a measured *zero*, and every trap the 2026-09-03/04 investigation hit.
  Read it before taking a figure, so you find out whether somebody already
  has. `.claude/agents/memory-analysis.md` is the role that works from both.
- `MEASURING.md` / `MEA-1` — the doctrine every one of these figures has to
  fit into once a decision leans on it.
- `~/research/mqtt-memory-fit.md` — the full worked static method (1 and 2)
  and the case for what 3 would need to confirm.
- `~/research/json-ram-preprocessor.md` — the full worked method 4, and the
  three-option recommendation it feeds.
- `plugin/plugc.py`'s `component_diram()`/`cmd_ram()` — method 1/2,
  automated (`plugc ram -h`).
- `panel/main/ctrl_channel.c`'s `ctrl_health()` — the standing `heap_int`
  hook method 3 should reach for before writing a new probe.
