# Board fingerprints: the record, the matcher, the library, setup questions, the identify service and the QR proof

Status: **draft, experimental; record version 2.** This is the contract the probe firmware,
the panel firmware, the flashing page, the detection server and Home
Assistant build against. The fingerprinting is **experimental and needs data
to work**: with five scanned boards in the library it will call most boards
"new". Every user-facing text and the API docs say so.

Requirements: HW-34 (record), HW-35 (matcher), HW-36 (library), HW-37 (panel
collector), HW-38 (setup questions), HW-39 (QR proof on the glass), WEB-25
(page detection), WEB-26 (the identify choice), SRV-28
(the identify service and its setup records), SRV-29 (proof page and promotion), SRV-30 (contributions), HA-54
(Home Assistant), CLD-75 (purpose limit). The implementation of record,
matcher, questions, library and setup-record body is one package with two
implementations that pass one set of vectors:

| what | where | consumed by |
|---|---|---|
| `@lumilang/board-fingerprint` (ESM JavaScript, JSDoc types, `tsc` emits `.d.ts`; lumilang-tools convention) | `lumilang-tools/packages/board-fingerprint/` | the flashing page (inlined by `tools/mksite.py`), the HA frontend (vendored), lumilang-fleet-api (vendored, like `vendor/lumilangcheck`) |
| Python twin, pure stdlib | `lumilang-tools/packages/board-fingerprint/python/board_fingerprint.py` | lumilang-ha, vendored into `custom_components/lumilang/board_fingerprint/` and held to a lumilang-tools commit by `scripts/board_fingerprint.py --check` (the `scripts/lumilang_theme.py` precedent) |
| conformance vectors | `lumilang-tools/packages/board-fingerprint/vectors/*.json` | both implementations' tests; HA re-runs them on its vendored copy |
| the library | `lumilang-tools/packages/board-fingerprint/library/` (`samples/*.json` → `library.json`) | every matcher |

Numbers are tagged **measured** (real scans, `reports/board-fingerprint`
2026-10-08, five boards A–E), **simulated** (the 100-board library model,
noise calibrated on those scans) or **estimate**.

---

## 0. The flow a person sees

One path for the page and for Home Assistant. Nothing in it blocks setup.

1. **Two ways in** (the owner decided, 2026-10-08: identification is a normal operation
   of the API, not telemetry).
   - **Pick my board**: the list of well-defined boards (WEB-24), which also
     ends in **Detect my board: use the probe**. Nothing goes to the
     identify service. Like every path, it ends with the glass keeping or
     reverting the configuration, and that verdict is reported (step 7).
   - **Identify my board** (behind the detect entry): uses the identify service, which records the
     identify session (§5). Beside the button there is one line, a link
     **"What identification records →"** to the explanation (§5.2). There is
     no disclaimer and no checkbox. The terms of service carry the usage
     sentence (§5.2).
   "Delete this setup's record" is on every later stage. It deletes, by the
   session key, what this browser (or this HA) sent.
2. **Identify searches.** Connect, read silicon and pins, and send the
   record. The service searches the library with the matcher the page also
   carries (§2). If the service cannot be reached, the page searches locally
   and records nothing. Results:
   - *"This looks like **X**"* (`match`), with **Use X** and **It's not this
     board**;
   - *"It's one of these"* (`ambiguous`), as a short list;
   - *"We don't know this board yet"* (`new` or `insufficient`).
   Every result says identification is experimental.
3. **Narrow, then probe.** For "We don't know this board yet" and for
   "one of these", the page asks at most three questions, chosen by
   information gain over the corpus catalogue (§4). Each has **Don't know**,
   and the block has **Skip**. If that still doesn't name the board, the
   probe runs its usual funnel (PROBING.md §7). "It's not this board" is
   always one tap away. It offers the ranked candidates, the full picker,
   the import form and "run the probe".
4. **Link on apparent success.** When the probe or the chosen config
   reaches a working screen (the person confirms the pattern, or the probe's
   own checks pass), the identify session links the fingerprint to that board
   configuration (`POST /v1/identify/{id}/outcome`). The link is a **soft
   confirmation**: on its own it is never trusted (§5.5).
5. **Scan to add your display.** The panel shows the QR code, two check
   digits and a this-way-up arrow (§5.6). The page says: *"Scan this code
   with your phone to add this display to the database."* The scan raises the
   confirmation's score. Without a phone, the person types the two digits,
   which score lower, or skips. *"I can't see anything"* records a failure at
   the `screen` stage. On the pick-from-the-list path there is no QR code:
   the digits are checked on the page, and nothing goes to the identify
   service.
6. **Contribute (optional, after confirmation)** (§5.7): maker, model, a
   photo of the test pattern with the QR code, and a shop link. This step,
   and only this step, carries the disclaimer and a required tick box.
   **Skip** leaves the record as it is.
7. **The glass decides, and the verdict is shared** (HW-73, HW-72, WEB-30,
   SRV-33; decided 2026-10-13). Every change to a board's settings restarts
   into a pattern on the glass: four corners touched (a key, or two digits
   typed on the page, on a board without touch) keep it within 30 s; anything
   else puts the last confirmed configuration back. The verdict, the
   configuration as a setup line and the fingerprint go to
   `POST /v1/screen-reports` unless the person ticked the opt-out box shown
   with the board choice. A report holds no MAC, address, Wi-Fi or account.

### 0.1 Where this deviates from the request, and why

| request | spec | reason |
|---|---|---|
| an opt-in checkbox with the text "Allow this tool to collect telemetry of the setup procedure, this is vital to improve the board detection." | **replaced** (the owner, 2026-10-08) by the choice between the board list and the identify service. Beside the button there is one line linking to "What identification records", and the terms of service carry the usage sentence (§5.2) | using the service is what records. The list is the way to use the tool without sending anything |
| deletion | "Delete this setup's record" removes, by the setup's key, the photos, free text and key link this client sent; the scan stays (SRV-43) | the person can always take back what identifies them, without an account |
| library promotion from confirmations | scored soft confirmations: kept on the glass 1.0, QR 1.0, digits 0.5, skipped 0.25, a failure −1.0. A fingerprint → config pair is promoted at a score ≥ 3.0 from ≥ 3 sessions on ≥ 2 days with at least one glass or QR confirmation, **or** with one such confirmation plus a maintainer's approval. Never from one confirmation alone, and every release is a reviewed PR (§5.5) | one person can repeat a setup. Days and sessions make a single source slower to count as several, and the release review catches the rest |
| questions: shape and type always | asked only when the information gain is ≥ 0.2 bits, at most three, never after a confident match | each question costs attention; on a confident match it adds nothing |
| contribution (maker, model, photo, shop link) | optional, after confirmation, behind a required tick box. The **text** is released under CC0 1.0, a dedication with no named licensee (the owner, 2026-10-08). The **photo** is used only to verify the settings, seen only by maintainers, and deleted once verified or after 30 days at most. It is never published and never kept with a library sample. It is re-encoded without metadata. Links are moderated before anything is public | a photo is evidence for a maintainer, not content. A photo can carry GPS and serials in its metadata |
| path names | `/v1/identify`, `/s/{TOKEN}` | generic blocklists match `telemetry`, `fingerprint` and `analytics` (§6) |
| PSRAM "vendor/ID" | `psram.vid` from the mode register only | the S3 eFuse vendor field names the package's PSRAM, which `psram.src` already covers |
| eFuse "batch" | `blk`, the eFuse block revision | the only batch-like field that is not a per-unit identifier. The optional unique id is per unit, so it is left out with the MAC |

### 0.2 Versions

| what | version | changes when |
|---|---|---|
| record | `v: 4` from the probe, `v: 3` from the panel (whose record has no decay); readers take 2, 3 and 4 | a field is added, removed or redefined. Parsers refuse any other version. The numbering is 2, not a reset to 1: version 1 lacked the CPU speed and the raw decay times, the owner decided (2026-10-13) it holds no measurements worth keeping, and nothing reads or writes it. The library samples and vectors were re-encoded once offline |
| question set | `qs: 2` in the package and in every request (qs 1 read as is) | a question, an answer id or an attribute mapping changes. Old answers are mapped or dropped, never reinterpreted |
| matcher model | the package version (`0.x`, 0.2.0 = likelihood ratios), echoed as `matcher` in every result | a weight or threshold in `model/model.json` changes (minimum-data rule, §2.4) |
| library | `version: YYYY.MM.DD.n` and `sha256` | any sample or catalogue entry changes |
| contribution tick box | `contribution-licence-2`, recorded with each contribution | any word of the tick box (§5.7) changes |
| library promotion rule | `promote: 1` in the package (`PROMOTE` constants) | a weight or threshold in §5.5 changes |
| setup payload | `schema: "setup/1"` | the shape in §5.3 changes |

### 0.3 Open questions for the owner

1. ~~Retention~~ decided 2026-10-15 (SRV-43): setup records, confirmations
   and learned entries are kept without expiry; proof links last 30 days.
2. ~~Photo retention~~ decided (the owner): the photo is used only for
   verification and deleted once verified, or after 30 days at most.
3. [lawyer] The exact tick-box wording in §5.7 and the terms-of-service
   sentence in §5.2.
4. Should the shop link have a domain allowlist from the start, or only
   moderation (proposed: moderation only, allowlist optional)?
5. Should the service have its own host name? It needs one without
   blocklist words either way.
6. Licence for library samples: the same as the boards corpus?

---

## 1. The fingerprint record v4

One JSON object. On the console it is one line, `{"t":"fp", ...}`, emitted
by the probe's `fingerprint` command and by the panel at boot; over MQTT the
panel publishes the same object retained on `disp/<id>/up/fingerprint`.
**Budget: ≤ 3584 bytes serialised for every chip family**, all sections
included (the probe's `probe_emitf` buffer is 1024 bytes, so the collector
emits from its own buffer). The worst case the probe test builds (four-digit millivolts and spread on every ADC pin, every pin's longest decay entry, the longest calibration names, no I2C pair) is 2733 bytes on the S3 and 2952 on the P4, before the race (§1.6), which is shed first when a record would not fit.

```json
{"t":"fp","v":4,"src":"probe","fw":"a2c4173",
 "chip":"ESP32-S3","rev":2,"cores":2,"cpu_mhz":160,"pkg":0,"blk":104,"strap":24,"rst":1,
 "flash":{"mb":16,"mfr":"68","dev":"4018"},
 "psram":{"mb":8,"mode":"oct","vid":"0d","src":"mr"},
 "con":{"u0":true,"usj":false},
 "usb":{"vid":6790,"pid":29987},
 "pins":"0=H11:3139,2934,-~9 1=F10:3139,128,1650~6 2=F10:3141,126,1652~4 11=A10:2402,1210,1790~12 38=X11 ...",
 "adc":{"path":1,"scheme":["curve_fitting","curve_fitting"],"atten":12,"settle_us":500,"n":16,"pull_held":true,
  "ref":{"pin":1,"up":3139,"dn":128,"both":1650}},
 "temp_dc":243,
 "decay":{"sweep":"quick","cap_us":1000,"pull_cap_us":1000,"watch_us":0,"trials":1,"order":"up","scan":1,
  "method":"reg","input":"dedic","polls":64,"poll_cyc":150,"floor_cyc":38,
  "pins":"1=u41d44a0b0i1 11=u43d45f27a0b2i1 ..."},
 "race":{"n":8,"pins":[1,2,11],"rise":[[8,[1],[11]]],"fall":[[6,[1,11]],[2,[11],[1]]]},
 "i2c":[{"sda":19,"scl":45,"a":["14","5d"],"id":{"5d":"911"}}]}
```

### 1.1 Fields

| field | type | meaning | how it is read | step class |
|---|---|---|---|---|
| `t` | `"fp"` | console event tag; optional elsewhere | – | – |
| `v` | `4` (`3` from the panel) | record version | – | – |
| `src` | `"probe"` \| `"panel"` | which firmware collected it | – | – |
| `fw` | string ≤ 40 | firmware version as the boot banner prints it | build | – |
| `chip` | `ESP32` `ESP32-S2` `ESP32-S3` `ESP32-C3` `ESP32-C5` `ESP32-C6` `ESP32-H2` `ESP32-P4` | chip family, the hard gate | `esp_chip_info()` | passive |
| `rev` | int | chip revision, major×100+minor (v0.2 → 2, v1.1 → 101) | `efuse_hal_chip_revision()` | passive |
| `cores` | int | cores | `esp_chip_info()` | passive |
| `cpu_mhz` | int, optional | CPU clock when the record was taken; the pulled times in `decay` are CPU cycles and divide by it to give µs. Required when `decay` is present, absent only on an inventory taken without the sweep | `esp_clk_cpu_freq()` | passive |
| `pkg` | int | package version | `esp_efuse_get_pkg_ver()` | passive |
| `blk` | int \| null | eFuse block revision major×100+minor (v1.4 → 104); the batch indicator. No unique id, no MAC | `efuse_hal_blk_version()` | passive |
| `strap` | int \| null | strap word latched at reset | `GPIO_STRAP_REG` | passive |
| `rst` | int \| null | ROM reset reason of core 0 (0x1 POWERON, 0x15 USB_UART_CHIP_RESET …) | `esp_rom_get_reset_reason(0)` | passive |
| `flash.mb` | number | **physical** flash size, MB | `esp_flash_get_physical_size()`, never the image header | passive |
| `flash.mfr` | 2 hex \| null | JEDEC manufacturer byte (68 Boya, c8 GD, 20 XMC, ef Winbond, 9d ISSI) | `esp_flash_read_id()` | passive |
| `flash.dev` | 4 hex \| null | JEDEC memory type + capacity bytes | same | passive |
| `psram.mb` | number \| null | PSRAM size from the eFuse capacity field or the mode-register density, **never** `esp_psram_get_size()` from a fixed-mode build (board E: a quad build read 0 on 8 MB octal, measured) | eFuse `PSRAM_CAP`; PSRAM MR density | passive |
| `psram.mode` | `oct` `quad` `hex` `none` \| null | bus mode the part answers in | eFuse / MR / the mode that answered | passive |
| `psram.vid` | 2 hex \| null | PSRAM vendor id from the mode register (0d = AP Memory) | MR1 | passive |
| `psram.src` | `efuse` \| `mr` \| `none` | where `mb` came from; `none` = nothing answered and the eFuse says nothing (not "absent") | – | – |
| `con.u0` | bool | a typed line arrived on UART0 this boot (the probe's `looks_typed()` rule) — a UART bridge exists | console reader | passive |
| `con.usj` | bool | a line arrived on USB-Serial-JTAG this boot | console reader | passive |
| `usb.vid`, `usb.pid` | int | **added by the page** from Web Serial `port.getInfo()`; firmware never writes it | page | passive |
| `pins` | string | passive pin inventory (§1.2) | pulls + ADC | **pulls-only** |
| `adc` | object, with `pins` | how the inventory's millivolts were read (§1.2) | – | passive |
| `temp_dc` | int \| null | die temperature in tenths of a degree when the sweep began; `null` on a chip with no sensor. Present exactly when `decay` is | temperature sensor | passive |
| `decay` | object, optional | the decay sweep that ran: its settings and every crossing it measured (§1.3). Present when the sweep ran; a record whose `decay` lacks `cpu_mhz`, `temp_dc` or a setting is refused | timed pulls | **pulls-only**, quick ~0.3 s, full ~7 s |
| `race` | object, optional, probe only | the pin race: the order the quick sweep's pins flip in, ranks and tallies only (§1.6) | one pull reversed on all of them | **pulls-only**, ~0.2 s |
| `i2c` | array, optional | gated I2C scan (§1.4) | open-drain clocking | **light-driving**, probe only |
| `user` | object, optional | `{qs, shape?, diagonal?, touch?, tech?}`: a person's answers (§4), written by the page or HA, never firmware | – | – |

The ROM prints `rst:0x.. (…)`, `boot:0x..` and its ROM build on every reset, whatever firmware is installed
(the ESP32-2424S012 with its vendor firmware, 2026-10-08: `rst:0x15 (USB_UART_CHIP_RESET),boot:0xc`). The page
may read `strap` and `rst` from that banner at connect, before anything is flashed. This is a ROM output, not the
old firmware's app header, which stays out (§3.3).

Absent optional section = not collected. `null` field = could not be read.
**Compatibility:** the probe writes `v: 4` and the panel `v: 3`. v4 redefined `decay.pins` (§1.3): only crossings, by letter,
with no class and no code (decided 2026-10-14); stored v3 records and library samples are read as they are, not
re-encoded. v3 redefined two things v2 had: the pulled cycles (`rpu`, `fpd`)
time a single register flip instead of the `gpio_config()` call they used to contain, and every millivolt comes from
the one read path with the pull held (HW-12) instead of a floating pad. A stored v2 record is re-encoded offline by
`probe/test/fingerprint_reencode.py`: its pulled cycles become `-`, its millivolts are dropped, an `A` class is re-derived from
the digital reads, `adc.path` is 0 and `decay.method` is `cfg`. Within v3 fields are only added, and a new one is
optional. A reader ignores a field it does not know and reports it as a warning, and `knownRecord()` strips it before
storing. Removing, renaming or redefining a field is a new version. The JSON Schemas are published in the package
(`schema/record.v3.schema.json`, `schema/record.v4.schema.json`).

### 1.2 `pins`: the passive inventory

Space-separated entries `<gpio>=<class><up><dn>[:<mv_up>,<mv_dn>,<mv_both>[~<spread>]]`, ascending
GPIO, every GPIO of the chip's universe that exists on the package.

- `class`: `F` free, `H` held_high, `L` held_low, `A` analog, `X` active
  (moved under a held pull), `U` unstable, and four **not measured** classes:
  `O` owned (the panel's own board config or a running capability uses it),
  `R` reserved (flash/PSRAM, console, not bonded, native USB 19/20 on S2/S3
  unless UART0 input relaxed it — `pl_native_usb_relaxed()`), `B` busy (a
  panel is driven), `N` no reading. The six measured classes are exactly
  `probe_pin_observe_ex()`'s verdicts.
- `up`, `dn`: the digital read under the internal pull-up / pull-down,
  `0`/`1`, `-` when not read.
- `mv_up`, `mv_dn`, `mv_both`: millivolts under the pull-up, the pull-down and both pulls, through the one read
  path: channel configured, the pull put back, a 0.5 ms settle, 16 conversions averaged, calibrated where the part
  allows. Only on pins with an ADC channel that returned a reading; `-` for a missing one. A strap is read like any
  pin: each chip latches straps only at a reset that clears every pull first (HW-12). `spread`: the largest disagreement in
  mV between two repeats of the same point.

`adc` (with `pins`): `path` the read path's version (1), `scheme` each unit's calibration (`curve_fitting`,
`line_fitting/efuse_tp`, … `none`, `null` when that unit was not read), `atten` dB, `settle_us`, `n` conversions
averaged, `ref` the first free pin with both readings (`pin`, `up`, `dn`, `both`) or `null`, and `pull_held`, whether
that pin's pull-up reading is above 2475 mV and its pull-down reading below 825 mV (`null` without `ref`). `ref.up` is
the `top` of the external-pull formula (HW-12, `probe/test/vectors/external_pull.json`). The record carries readings;
a resistance or a component is never written into it.

Safety, from `probe/PROBING.md` §8: reading is input mode with a 45 kΩ pull
(≤ 73 µA, cannot contend with anything) — but it reconfigures the pin, so it
is **refused while a panel is driven** (`B`), and it never touches a
reserved pin (`R`). The pin is released as a plain input afterwards.

### 1.3 `decay`: the sweep and its raw values

```json
"temp_dc":318,
"decay":{"sweep":"full","cap_us":20000,"pull_cap_us":1000,"watch_us":3000,"trials":3,"order":"up","scan":1,
 "method":"reg","input":"dedic","polls":64,"poll_cyc":150,"floor_cyc":3843,"pins":"4=u3843d3849f16740a0b5s3i1 ..."}
```

Settings, all ints except the two enums: `sweep` `quick` \| `full`; `cap_us` the floating phase ceiling;
`pull_cap_us` the pulled phase ceiling; `watch_us` how long a crossing is watched after (0: stop at the first);
`trials`; `order` `up` \| `down`; `scan`, optional, the id of the `fpscan` lines of the same boot; `method` `reg`
(the pulled phases start with one store to the pad's pull register and poll the input with interrupts off from
IRAM); `input` `dedic` (a dedicated-GPIO input, S3, C3, P4) or `gpio_in` (the classic ESP32); `polls` 64 and
`poll_cyc` the cycles those polls took with nothing flipped, `null` unread; `floor_cyc` the least `rpu` of the
sweep, `null` when none rose. The CPU clock (`cpu_mhz`) and `temp_dc` are the record's own, beside `decay`.

`pins` (v4): space-separated entries `<gpio>=<fields>[!]`, ascending GPIO. Each field is a letter and a number, in
this order, written only when it was measured: `u` pulled rise and `d` pulled fall (CPU cycles from the flipping store
to the first poll past the threshold, ÷ `cpu_mhz` = µs, the least over the trials), `r` and `f` the floating first rise
and fall (µs, under `cap_us`), `a` and `b` the edges counted after them, `s` the floating spread between trials (%),
`i` the idle level with no pull (0 or 1); a trailing `!` marks the pin unstable. A phase that did not cross is
absent, a pin none of whose four phases crossed is absent, and no number is negative: the probe signals no error
and no timeout (HW-96). Which pins the sweep took is one rule, the package's `decayEligible(record)` (the inventory's
GPIO 0-48, not `O` `R` `B`, and for the quick sweep not `H` `L`); a pin it names that `pins` leaves out crossed nowhere.
In a record taken while a panel is driven the session's decay stands for the pins it lists and a busy pin left out is
not known. `decayClass(record)` derives the classes below from the fields over `decayEligible`, absent read as no
crossing.

`pins` (v3, stored records): every pin the sweep measured, `<gpio>=dnn` for one it declined, else
`<gpio>=<pull><fall><rise><idle>:<rpu>,<fpd>,<rf>,<ff>,<er>,<ef>,<sp>[!]`:

| part | meaning |
|---|---|
| `pull` `fall` `rise` | the classes, derived from the values after the colon (below) |
| `idle` | the level read with no pull applied: `0`, `1`, `-` not read |
| `rpu`, `fpd` | pulled rise and pulled fall, CPU cycles from the flipping store to the first poll past the threshold (÷ `cpu_mhz` = µs), the least over the trials |
| `rf`, `ff` | floating first rise and first fall crossing, µs, the least over the trials |
| `er`, `ef` | edges counted after the rise and fall crossings; `-` not recorded |
| `sp` | the largest spread of the floating times between trials, %; `-` none comparable; a trailing `!` marks the pin unstable (two trials disagreed past 10 %, or one crossed and another did not) |

In a v2 record re-encoded offline (`method` `cfg`) a pulled time is `-` and so is the `pull` class; the codes stay.
A value that is a number is a measurement. A negative one is a code, never a time: `-1` no crossing, `-2` could not
start (the pin was already at the target level), `-3` declined. A cell with a number in some trials and a code in
others holds the number. When every trial gave a code the cell holds it (the first trial's), which is how the
**held direction** survives: a pin held low has `rpu` -1 and `fpd` -2, held high `rpu` -2 and `fpd` -1. The package
exposes the direction as `held` (`H`, `L`, `-`) from those two codes; it is not stored twice. `idle` and the held
direction are the two fields research/scan-overlay-2026-10-13 found stable on repeats (0 flips in 93 and 244
readings) and different between boards (61 % and 40 %). The record keeps raw values only; the matcher decides weights.

Classes, per pin `<pull><fall><rise>`, from the values and the sweep's own settings, exactly as the probe
(`bfp_decay_classes`) and the package (`deriveDecay`) compute them. A v3 record's written classes are checked against
the derived ones and a mismatch is refused; a v4 record writes none:

- `pull`: `rpu` against the median `rpu` of the sweep (declined pins and pins that never rose are out of the median;
  v2 split the S3 into pad groups, which timed the driver's RTC path, not the pad): `b` < 1.05×, `s` < 3×, `v` ≥ 3×,
  `h` held (`rpu` < 0), `d` declined.
- `fall`, `rise` (from `ff`, `rf`): `u` a crossing under 1 ms, `n` none (a negative value, or at or past `cap_us`),
  `m` a crossing of 1 ms or more, only in a `full` sweep. The **full** sweep (3 trials, 20 ms ceiling, ~7 s) writes
  `u`, `m`, `n`. The **quick** sweep (the identify scan: one trial, 1 ms ceiling, no post-crossing watch, the pins the
  inventory found held left out, at least 8 pins measured or no `decay`; about 0.3 s for 23 pins) writes `u` and `n`.

The 1 ms ceiling sits in the gap of the first-crossing times measured on 3
boards: 80 at ≤ 35 µs, 95 at 10–19 ms, three between (1.4, 3.7, 6.3 ms). A
crossing time scales roughly 1/leakage and leakage doubles per 10 °C, so a
±20 °C shift moves the clusters 4× either way. At 1 ms the margin is 28× to
the lower cluster but only 1.4× to the 1.4 ms outlier, the one pin a warmer
die could move; a ceiling of 300 µs (8× and 12×) gives identical classes on
the 5 recorded sweeps, as does 1 ms.
`temp_dc` records the die temperature so a reader can see the shift.

**Time budget.** The whole electrical fingerprint, the pins step plus the quick decay, takes at most 2 s on a
first boot of a panel with nothing stored. Modelled from the 5 recorded sweeps (a host test, `test_fingerprint.py`;
QEMU has no pad capacitance, so any wall time taken there is a fiction for the float phases): pins 1.34-1.49 s (24 ms
per pull, two pulls per pin, 28-31 pins) plus six ADC readings of about 1.3 ms on each ADC pin, quick decay
0.25-0.29 s, total at most 1.93 s. The quick form keeps one
yield per pin, not one per phase, because a yield after each of the four phases would put the decay at about 1.2 s
and the total at about 2.7 s; its phases last at most 1 ms each, so the idle task and the task watchdog are still served
once per pin. The pins step dominates; a 1.3 s total would need a shorter pull watch there.

**What is stored and what is compared.** A record holds one sweep, with its raw values; its classes are
derived from them, never trusted as written. Only the matcher folds `m` into `n`, at compare time on both sides
(the quick form cannot produce `m`), so a full record and a quick one compare. `fingerprint collect` runs the full
sweep for the record and the quick one beside it for the `fpscan` lines, so the library can still check the quick
form against the full one: on the 5 recorded full sweeps they agree, `m` read as `n`, on 114 of 117 pins (97.4 %).

**Raw scan.** `fingerprint collect` also prints `fpscan` lines with every trial (library sample `scan`, schema
`scan.v1`): a `begin` line (sweep, ceiling, trials, pull ceiling, watch, order, cpu MHz, die temperature), one line
per pin (`seq`, inventory word, per trial `[pulled rise cycles, pulled fall cycles, first rise crossing µs, first
fall crossing µs]`, negative numbers are codes) and a `done` line (pins, ms, die temperature). A pin line is about
100 bytes (full) or 60 (quick); a 30-pin collect is about 3.5 kB on the console, outside the record and never on
the retained topic. The record's `decay.pins` is the per-pin least over those trials plus idle level, edges and spread.

Measured: the class differs on 0–1 of 30 pins between runs of one board,
and on 20–27 of 28–31 between boards (3 boards, one bench). Whether decay is
a property of the PCB design or of the unit is **unmeasured**; until a
second unit of a model is scanned it is a tie-breaker (§2.4).

### 1.4 `i2c`: optional gated scan with ID registers

`[{"sda":S,"scl":C,"a":[addresses, 2 hex, ascending],"id":{addr:"string"}}]`,
one entry per pair scanned, `"a":[]` when nothing answered, at most four addresses. The pairs are the ones
`fingerprint i2c pairs=S/C,...` names (the API's), else those a board file or the corpus names whose inventory
classes are free or held high. Every pair goes through `i2cscan`'s scan (HW-80): lines measured, open-drain on the
internal pull-ups, never on an `O`/`R`/`B` pin; a pair it refuses is left out of the record and its `i2cscan` line
says why. ID registers read where a known device answered (GT911 0x8140 → `"911"`, FT6x36 0xA8, CST816 0xA7,
AXP2101/AXP192 0x03, ES8311 0xFD): `id` holds the printable string or 2-hex byte. **Light-driving: probe only.**

### 1.5 Collection steps and safety classes

| step | sections | class | probe | panel |
|---|---|---|---|---|
| 1 silicon | chip … `psram`, `con` | passive | always | always |
| 1 page | `usb` | passive (host side) | page adds | page adds when it flashed the panel |
| 2 inventory | `pins` | pulls-only | on request, refused while a panel is driven | **once at boot, only on pins neither the board config nor any capability in the composed set claims**; those are `O`; never while a display is up on them |
| 3 decay | `decay` | pulls-only | quick (~0.3 s) on request (stop rule); `collect` records the full sweep (~7 s) and prints the raw scan, once, with the person's consent | **never** (pin activity on a running panel) |
| 4 I2C | `i2c` | light-driving | on request, gated | **never scans**; may list devices its own drivers already talk to, with `"src":"driver"` on the entry |

**The panel firmware never drives, pulls or reconfigures a pin its own board
config uses** (HW-37). Its record therefore compares on fewer pins; the
matcher only ever compares pins measured on both sides.

### 1.6 `race`: which pins flip first (HW-96)

`{"n":8,"pins":[...],"rise":[outcome,...],"fall":[outcome,...]}`. `pins` are the raced GPIOs, ascending: the quick
sweep's (`decayEligible` with the quick rule). Each race parks them all under one internal pull, then reverses the
pull of every pin with one store per pull register, back to back with interrupts off (no register holds a group's
pulls; the classic ESP32's 32 and 33 share one, so they flip in one store), the store order swapped on alternate
repeats, and polls the input registers for a fixed budget. An outcome is `[repeats, [pins of rank 1], [pins of rank
2], ...]`: pins whose first flip lands in the same sample share a rank, a pin that did not flip is not listed, and each
distinct outcome appears once with how many of the `n` repeats gave it, so every pair's win tally follows. It runs
after the decay in `fingerprint decay`, `all` and `collect`, alone in `fingerprint race` where the decay may not run (WEB-40),
also on a QEMU image, and stays in the session's later records. Only pins and tallies are written: no cycle count, poll
count or time, per pin or per race. Nothing ranks or matches on it yet.

---

## 2. The matcher (v2, package 0.2.0: likelihood ratios)

### 2.1 Evidence: each attribute as a likelihood ratio

Every compared attribute contributes `log2 P(x | board b) / P(x | a board not in the library)`, in integer
**centibits** (1/100 bit). Integer sums make JavaScript and Python agree exactly. The weights are in the package's
generated `MODEL` (from `model/model.json`), each with its basis and counts:

| attribute | compared when | P(x \| b) from | P(x \| unseen) from |
|---|---|---|---|
| pin class, per GPIO measured on both | always | rescan flip rate per class (**measured** on same-unit pairs: F 0.45%, H 0.07%, L 2.1%, A 2.4%, X 21%) + unit-to-unit 2% (**estimate**) + 5% contamination (**measured** worst cross-build change) | how often the corpus loads that GPIO (λ, per chip and GPIO) × the class mix of loaded pins (φ, **measured**) |
| mV on equal A/X pins | `mv_up` on both | 1.2% disagreement (**measured**) | 19% |
| decay class, per pin (m read as n) | ≥ 6 shared, not held on both | 0.65% rescan + 15% unit (estimate) | 20% (**measured**) |
| I2C set, per shared pair | both answered | 10% (estimate) | 34% (**corpus**) |
| USB VID | both | 5% (estimate) | bridge shares (estimate) |
| strap word | both | 2.6% (**measured**) | 25% (estimate) |
| each answer and each `user` attribute (§4) | answered, attribute known | the answer's reliability ρ (estimate until 30 proven setups) | the answer's corpus share, through the same channel |

Missing values contribute 0: a field absent on either side, an `O R B N` pin, an I2C pair one side did not hear, a
`dont_know`, or a board whose attribute is unknown. Correlated groups are discounted (weighted naive Bayes, α):
pins and mV 0.5, decay 0.35, the rest 1.0. Flash and PSRAM never enter the evidence; they give `variant`
(same/other/unknown) as before. Chip family is the hard gate.

The v1 **distance** `d(a, b)` (pins, decay, i2c and board terms, capacity excluded) stays in the package. The result
still carries it as `d`. It decides `unit: "seen"` (`d < T_UNIT` = 0.15) and the clustering in §5.5.

### 2.2 Decision

A board's score is `L_b = log2 prior_b + evidence of its best sample + answer evidence`. An unseen board's score is
`L_new = log2 P(new)`. P(new) is the Good-Turing missing mass of the chip's library: the share of boards seen with
only one unit, clipped to [0.1, 0.9]; it is 0.9 today. A board's prior is ∝ its units + 1. Each board's posterior `p`
and `p_new` are reported.

In order:

1. no `pins` → `insufficient` (`next: pins`);
2. no sample of this chip → `new` (`chip`);
3. the best board compares fewer than `MIN_LOADED` = 4 loaded pins → `insufficient`;
4. `L_best − L_new < T_MATCH` = 3 bits (the board is less than 8× likelier than an unseen one) → `new`, with
   `next: decay` only while the best board still leads (`T_NEW` = 0);
5. another board within `T_MARGIN` = 2 bits → `ambiguous` (`group`);
6. otherwise `match`, with `p`, `unit` and `variant`.

One wrong answer costs the right board 1–5.6 bits. That demotes a weak match but not a typical one (bench margins
12–46 bits); only several consistent contradictions overturn the pins.

### 2.3 The stop rule: cheapest first, stop when unique

As before: silicon → pins → decay (probe, only when step 4 or 5 asks) → I2C (probe, gated) → questions → the
probe's driven trials and the person. In simulation, v2 asks for the decay sweep in **3%** of setups (v1: 57%); the
asked sweep is the quick one (~0.3 s). The panel never goes past `pins`.

Identify is quick; the database is not grown by escalating on ambiguity. Contributing a board is `fingerprint collect`
(full + quick, one boot, die temperature at both, ~8 s), run once with the person's consent at flashing time or on the
probe, so the library gains 2-3 units per model, repeats (`order=down` as a second pass) and a second day.

### 2.4 Rules that bind every implementation

- The PCB is decided by evidence; capacity only names the module variant (a test holds it).
- Only pins measured on both sides are compared; `O` pins are never penalised.
- `active`/`unstable` are soft: high rescan flip rates, mostly to and from `A`.
- The weights are re-estimated only by `estimate_model.py` under its **minimum-data rule**. Rescan rates and
  backgrounds update smoothly from the library. Unit-to-unit rates move once ≥ 5 boards have samples from ≥ 2 units.
  An answer's ρ moves after ≥ 30 proven setups answered it. α and the thresholds change only by a person, once
  ≥ 200 proven setups over ≥ 30 boards exist. Only `bench` and `confirmed` samples and proven setups are inputs.

### 2.5 Measured performance

`model_eval.py` (reports/board-fingerprint) runs v1's and v2's own Python matchers on identical scans in
`probe/test/fingerprint_sim.py`'s world (removed 2026-10-14 with the probe's corpus; the results stand): 5 libraries of 100 boards, and in each, 100 new units, 100 rescans and
300 unseen models.

**Bench (measured):** 13/13 scans match their own board; no board that is left out is matched to another. Margins:
own board +12 to +46 bits; the best other board −9.7 bits or lower.

**Simulated (v1 → v2):**

| scenario | recall, new unit | recall, rescan | false match, known | unseen called new | false match, unseen | decay run |
|---|---|---|---|---|---|---|
| optimistic | 93.4 → 94.6% | 92.6 → 93.6% | 0.0 → 0.0% | 99.4 → 99.9% | 0.0 → 0.1% | 49 → 3% |
| realistic | 95.2 → 93.8% | 98.0 → 96.8% | 0.0 → 0.0% | 99.7 → 99.9% | 0.2 → 0.1% | 57 → 2% |
| pessimistic | 78.6 → 84.4% | 98.2 → 97.4% | 0.0 → 0.0% | 99.9 → 100% | 0.0 → 0.0% | 58 → 3% |
| stress: one layout per vendor | 94.2 → 95.4% | 98.8 → 98.4% | 0.0 → 0.0% | 95.5 → 98.0% | 2.6 → 1.8% | 57 → 4% |

α and the thresholds were fitted by a sweep in this simulated world. The missing recall is mostly sparse boards
(`insufficient`). Unit-to-unit variation is still unmeasured, and HW-35 stays provisional on it.

---

## 3. The board library

### 3.1 Format

`library/samples/<board>--<sample>.json`, one sample per file:

```json
{"board":"esp32-4848s040c","sample":"b-2026-09-18a","unit":"u1",
 "prov":{"origin":"bench","date":"2026-09-18","confidence":"high",
         "evidence":"GT911 on 19/45, ST7701 480x480 drew"},
 "fp":{ ...record v3... }}
```

- `board`: a `boards/*.yml` `id` when a board file exists, else
  `corpus:<id>` from `boards/reference/esp32-display-pinmaps.yaml`.
  display-fleet's `tools/test_boards.py` (pin-bump PR) checks every id
  resolves.
- `unit`: an opaque per-board label (`u1`, `u2` …) so rescans of one unit
  are known as such. **No MAC, no hash of a MAC, no serial.**
- `prov.origin`: `bench` (our scans) or `confirmed` (a cluster of soft
  confirmations that passed the promotion rule, §5.5, with its score,
  sessions and days). Nothing else enters the library.

`library/catalogue.json`: every board on file **without** a requirement for
samples — `{id, chip, vendor, name, sku, attrs: {shape, tech, diag_in,
touch, res}}` — from
`boards/*.yml` and the corpus, so questions (§4) can narrow boards that
nobody has scanned yet. Unknown attributes are `null`.

`library.json` (built, committed, deterministic, sorted):
`{"format":"board-fingerprint-library","v":1,"version":"2026.10.08.1",
"sha256":"…","boards":{id:{"samples":[…]}},"catalogue":[…]}`.

### 3.2 Build and versions

`python3 python/build_library.py [--boards <display-fleet>/boards]
[--promoted <export.json>]` writes `library.json` from `samples/` (refreshes
`catalogue.json` when `--boards` is given, and writes one sample per
promoted cluster of the service's export after re-checking the rule, §5.5 —
data passed in by path, like
`ha-catalog`'s `extract.py`; the package never reaches into LumiLang or
the network). The test
fails when `library.json` is not what the build writes. `version` is
`YYYY.MM.DD.n`; the record version `v` and the library `v` are separate.
A change to a constant in §2.2 is a package minor version and a note in
the changelog.

### 3.3 Seed

The five boards on the bench: A `corpus:esp32_4827s043c` (2 inventories, 1
decay), B `esp32-4848s040c` (3 inventories, 3 decay, 1 silicon), C
`nm-epd-420` (3 inventories, 1 decay), D `corpus:ttgo_t4_display` (1
inventory), E `dlc35010r` (silicon only, so it can name the module but
never the PCB). Old-firmware app headers are **not** a signal (the owner,
2026-10-08: fresh boards only, unreliable, no samples). Legacy fields the
old probe did not report (`strap` and `rst` from the boot log only, flash
`dev`) are `null`.

---

## 4. Setup questions (question set `qs: 2`)

A generic mechanism that the library or the server can drive. One question set, with the same ids in JavaScript and
Python:

| id | asks | answers (`dont_know` always offered) | ρ, p(don't know) (estimates) | kept in `user` |
|---|---|---|---|---|
| `shape` | "What shape is the screen?" | `rect` `square` `round` | 0.97, 0.02 | yes |
| `diagonal` | "How big is the screen, corner to corner?" | `lt2` `2to3` `3to4` `4to5` `5to6` `6to8` `gt8` (inches) | 0.75, 0.3 (80% of errors go to the next bucket) | yes |
| `touch` | "Does the screen react to touch?" | `yes` `no` | 0.85, 0.1 | yes |
| `tech` | "What kind of screen is it?" | `colour` (a lit colour screen), `epaper` (keeps its picture without power), `mono` (a lit screen in one colour; new in qs 2) | 0.95, 0.05 | yes |
| `resolution` | "What resolution is the screen?" | the distinct `W×H` of the pool, only when there are ≤ 8 | 0.7, 0.9 | no (follow-up only) |

qs 1 answers are a subset of qs 2's and mean the same, so a qs 1 client is read as is.

**Choosing.** The pool is the `ambiguous` group or, for `new` and `insufficient`, the chip's catalogue entries,
weighted by posterior. A question's gain is the **mutual information** between the board and a *fallible*
answer (ρ, with the diagonal's adjacency), times (1 − p(don't know)). The highest is asked if it is worth ≥ 0.2 bits;
at most three per setup; never after a confident `match`. Over the corpus the order this gives is **shape → diagonal
→ touch → technology** (0.68, 0.54, 0.11, 0.08 bits after the chip; model report §3). On top of the automatic
signals the questions add little, except the diagonal, which alone splits the glass-size groups no
signal separates (5 of the 12 groups in DETECTION-STRATEGY §4).

**Answering.** Every answer is evidence with its reliability (§2.1). It is never a filter. `dont_know` adds nothing.

**Answers that stay with the fingerprint.** The page and HA write the answers to shape, diagonal, touch and tech
into the record's optional `user` section, `{"qs": 2, "shape": …}`. This is additive within v3 and written by
software that asked a person, never by firmware. The matcher reads them as answers, and explicit answers override
them. They travel with a confirmed sample into the library, which teaches the catalogue (it knows touch for 252 and
the size for 208 of 262 boards; `library/attributes.json` holds the product sizes) and measures ρ.

---

## 5. The identify service and its setup records

### 5.1 Where it runs

lumilang-fleet-api is the service: it is the cloud app's server (display-fleet-app
is a client of it), it already renders public pages with the shared
i18n catalogues and runs Postgres with migrations. It vendors the package
(`vendor/board-fingerprint`, the `vendor/lumilangcheck` precedent), so the
server's detection is the same code as the page's.

**Same service, same database, own schema** (the owner decided, 2026-10-08: no
separate telemetry service). The routes live in lumilang-fleet-api beside the
store and auth routes, use its config, deployment, backups and Postgres,
and its forward-only migrations (`store/migrations/NNNN_*.sql`, applied by
`store/src/migrate.ts`, each table and column commented with its data class,
which `test/schema.test.ts` enforces). The records sit in their **own
Postgres schema, `setups`**, so retention, deletion and the purpose limit
(CLD-75) are enforced and audited apart from account data:

- no column in `setups` references `users`, `identities`, `auth.*` or
  `store.*`, and no query joins them (a test reads the schema's foreign keys
  and the source for joins). A setup is never linked to an account; the
  spec would have to say otherwise first;
- the retention sweep and the deletion route touch `setups.*` only;
- rate limits use the platform's existing limiter (`rate_limits`, a
  sha256 of rule and client address that expires within a day, SEC-17).
  The `setups` schema stores no address of any kind.

**The identify service is a normal API operation.** Calling it records the
identify session as one setup record. Choosing a board from the list calls
nothing. The page and HA also carry the library and the matcher, so
identification still works when the service cannot be reached; that local
run records nothing.

### 5.2 "What identification records" and the terms of service

The identify button carries no disclaimer, only a one-line link: **"What
identification records →"**. It opens a short explanation built from
§5.3–§5.5: what the session records (the fingerprint, the answers, the
linked board configuration, the outcome and the screen check, and nothing
about the person), that records are kept without expiry, how to delete the photos, free text and key link, and
that identification is experimental.

The data is designed to be non-personal, and has to stay that way:

- no stored IP address;
- the shared rate-limit table is swept (lumilang-fleet-api issue #26);
- no HA instance id in stored records (it is used only to count rate limits);
- brand and model are stored normalised, and raw only when non-empty and
  capped at 128 characters.

The terms of service get one usage sentence, marked **[lawyer]**:

> Submitted fingerprints and board configurations may be stored, used to
> improve detection and published as part of the board library.

### 5.3 What is sent, and what never is

Recorded on the identify path. The body is built by `buildSetupPayload()`
in the package, by **allowlist**: a field it does not know is dropped,
never passed through. It holds:

- the fingerprint record v3;
- the detection: decision, candidates `[{board, d, variant}]` (top 5), the
  steps run, the questions asked and the answers;
- the outcome: the board the user confirmed or picked, how (`accepted`
  the detection, `picked` another, `imported`, `none`), the board
  configuration id and variant, whether setup succeeded and at which stage
  it failed;
- for an imported board configuration (the page's import form: input text →
  `{board, unmapped, warnings}`): the source format (`esphome`, `openhasp`,
  `tft_espi`, `platformio`, `tasmota`), the importer version, the mapped
  `board` configuration with secret-like keys removed (any key matching
  `wifi|ssid|pass|password|secret|token|key|api|ota|mqtt|broker|host|ip|mac|user`
  at any depth), and the **counts** of unmapped entries and warnings —
  never the imported text, which can hold credentials;
- later, optionally, the contribution: maker, model and a shop link (released under CC0), and a photo used
  only to verify the settings and then deleted (§5.7);
- page version, firmware versions, library version;
- timing in ms per stage.

Never sent, and the builder strips these even when a caller passes them:
Wi-Fi SSID and password, broker host/user/password, NVS or any stored
configuration blob, the MAC (clear or hashed), IP addresses, host names,
panel ids, device certificates and keys, account ids, names, room names,
free text. The server never stores the client IP in a setup row or a
log line of these routes; the shared rate limiter holds only a day-long
hash of it (§5.1).

### 5.4 API (lumilang-fleet-api)

Paths avoid `telemetry`, `analytics`, `track`, `collect`, `fingerprint`,
`metrics` and `beacon`, which generic blocklists match (§6). JSON bodies ≤
16 KB; responses carry `experimental: true`.

| method, path | body | answer | stores |
|---|---|---|---|
| `POST /v1/identify` | `{record, answers?, asked?, client:{kind:"page"\|"ha", version, instance?}}` | `{experimental, library, decision, candidates, next, question, session:{id, key}}` | starts the identify session: the setup record (`instance` only counts rate limits, never stored) |
| `POST /v1/identify/{id}/answers` | `{answers}`, `Authorization: Bearer <key>` | refined identification | the answers |
| `POST /v1/identify/{id}/outcome` | `{confirmed:{board, variant, how}, import?, success, failed_stage?, proof?: "digits"\|"skipped", digits?, timing, versions}`, Bearer. `proof` says how the screen was confirmed without a QR scan: typed digits (the service checks `digits` against the token's) or skipped; a QR scan arrives later through `/s/{TOKEN}/check` and supersedes it | `{state, proof:{url, expires, check:{digits, colours?}}}` | the outcome |
| `POST /v1/identify/{id}/contribution` | multipart: `meta` = `{maker?, model?, shop_url?, licence:{version:"contribution-licence-2", accepted:true}}`, `photo?` (JPEG/PNG/WebP), Bearer | `{status:"pending", maker, model, shop_url, photo:{w, h}?}` | the contribution, pending moderation |
| `DELETE /v1/identify/{id}/contribution` | Bearer | 204 | deletes the contribution and its photo at once |
| `GET /v1/contributions?status=pending`, `POST /v1/contributions/{cid}/approve\|reject` | maintainer bearer | the moderation queue | the decision |
| `DELETE /v1/identify/{id}` | Bearer | 204 | removes the free text, photos, key link and proof link; the scan stays (SRV-43) |
| `GET /v1/boards/promotable` | – (maintainer bearer) | pairs the promotion rule passes, or that wait for a maintainer: `[{board, variant, fp, score, sessions, days, qr, approved, answers}]` | – |
| `GET /v1/boards/proven-setups` | – (maintainer bearer) | `[{state: "proven", board, answers}]` for `estimate_model.py --setups` (answer reliability) | – |
| `POST /v1/boards/pending/{pid}/approve` | maintainer bearer | 204 | a maintainer's approval of one pending pair |
| `GET /v1/health` | – | `{ok: true, version}`, public through the Funnel, no data | – |
| `GET /s/{TOKEN}` | – | the proof page (§5.6) | the first scan time |
| `POST /s/{TOKEN}/check` | `{digits, readable, colours?}` | 204 | the check |

There is no stateless detect route. Identification without a record is the
page's and HA's own local matcher.

- `key`: 128 random bits, base64url, shown to the client once, stored as
  SHA-256. The page keeps `{id, key}` in `localStorage` so "Delete my setup
  data" works; HA keeps them in its config entry store.
- Rate limits (the platform's `PgLimiter`, §5.1): identify sessions 10 an
  hour; contributions 5 an hour and one photo per session (a new one
  replaces it); other writes 30 an hour per setup. Over the
  limit: 429 with a `code`, and identification falls back to local (nothing recorded). HA relays count
  per HA instance (`client.instance`, a random id HA generates once), not
  per address, so a household behind one address is not throttled.
- Garbage: every body is validated by the package's validator (strict:
  unknown keys refused) before anything is stored; 413 over 16 KB; 422 with
  the validator's codes; at most 10 answers, 1 import of ≤ 8 KB, labels ≤
  128 characters raw.
- Deletion: "Delete this setup's record" sends `DELETE /v1/identify/{id}`
  with the key the page keeps in `localStorage` (HA: in its store). It
  removes photos, free text and the key's link at once; the scan stays (SRV-43).
- Retention (decided 2026-10-15, SRV-43): setup records are kept without
  expiry, a test moves the clock 10 years on; proof links last 30 days.
- CORS: `Access-Control-Allow-Origin: *` without credentials on
  `/v1/identify*` (no cookies are used; the bearer
  key is the only credential), preflight answered for `content-type` and
  `authorization`. The proof page is same-origin.
- Purpose limit (CLD-75): running and improving board identification only — the matcher,
  the library, the questions and the setup flow. No export, sale, sharing,
  advertising or model training; aggregate counts may be published.

### 5.5 Record states, confirmations and promotion to the library

Every setup record is in exactly one state:

| state | set when |
|---|---|
| `detected` | created; the board came from the identification (`how: accepted`) |
| `imported` | the linked board came from the import form (`how: imported`) |
| `user_picked` | the person picked another board or the probe found it (`how: picked`) |
| `confirmed` | setup reached a working screen and the fingerprint is linked to that configuration: a **soft confirmation** |
| `failed` | the outcome says setup failed |

`state` is computed by the service, never sent by a client.

**Scoring a soft confirmation** (`PROMOTE` in the package, both languages,
in the vectors):

| proof | weight | condition |
|---|---|---|
| kept on the glass | 1.0 | the session holds a kept attempt from the panel's own check (HW-73: its corner targets touched, a key, or its code typed), whose `{"t":"confirm"}` lines the flash tool received; ≥ `MIN_LOADED` loaded pins were compared, and the board's chip is the record's |
| QR scanned | 1.0 | the plausibility check passes: the scan came ≤ 24 h after the outcome, the check digits are right, the colour order is right on colour panels, ≥ `MIN_LOADED` loaded pins were compared, and the board's chip is the record's |
| digits typed | 0.5 | the digits are right |
| proof skipped | 0.25 | success was reported without a proof |
| failed | −1.0 | a session with the same fingerprint and board that ended `failed` |
| a QR scan that fails plausibility | 0 | kept for review |

**Promotion** of a fingerprint → board configuration pair. Confirmations of
one board are clustered: a confirmation joins a cluster when its fingerprint
is within the v1 distance `K.T_PINS` (0.4) of the cluster's representative, which is its first
glass or QR fingerprint (else its first). A cluster is **promotable** when
either

- its score is ≥ 3.0, from ≥ 3 distinct sessions on ≥ 2 distinct UTC days,
  with at least one glass or QR confirmation; or
- it holds at least one glass or QR confirmation **and** a maintainer approved
  it (`POST /v1/boards/pending/{pid}/approve`).

A single confirmation alone is never promoted. At most 20 promotions per
board enter one library build, and one sample per cluster. If the board
already has library samples, a cluster further than `2 × T_DECAY` from all
of them needs the maintainer's approval whatever its score (flagged
`outlier`). A board with no samples is flagged `first`.

**Pending confirmations** outlive their raw records as anonymous entries:
board, variant, fingerprint, weight, UTC day. They carry no session id, no
label, no photo and no link back. They are kept until promoted or for 12
months (§0.3), so the score can accumulate over time.

**Release.** `GET /v1/boards/promotable` exports the promotable clusters,
and `build_library.py --promoted <export>` writes one sample each
(`prov.origin: "confirmed"`, with its score, sessions and days). A person
opens the library release PR, whose body lists per board the samples added,
the `first` and `outlier` flags and the nearest-neighbour distances that
moved. Adding an imported configuration to `boards/*.yml` stays a person's
PR (HW-1).

### 5.6 Proof of a working screen: the QR code

A panel built since 2026-11-14 draws no QR code (HW-39): its glass check stands in for the scan (§5.5). This
section is what a panel built before draws and what the service still serves.

After an identify session's outcome, the service returns a proof URL; the
panel draws it as a QR code; the page asks the person to *"scan this code
with your phone to add this display to the database"*. Fetching the page is
evidence that the screen draws geometry and contrast well enough to decode,
and it gives the confirmation its highest weight (§5.5). It is still a soft
confirmation. The asymmetric check below the code proves orientation
and mirroring, which QR readers tolerate.

**Token.** 26 characters of Crockford base32 (128 random bits), stored as
SHA-256. The URL is written in upper case, `HTTPS://<API HOST>/S/<TOKEN>`,
so the QR uses alphanumeric mode (≈ 70 characters → version 4, 33 modules,
ECC level M); the service routes `/s/` and `/S/` alike and decodes the
token case-insensitively. Read-only, no cookie, expires 30 days after
creation (410 afterwards), deleted with the record.

**The page shows**: "This screen works", the detected board and the
confirmed board, the module variant, the questions answered, whether setup
succeeded, the step timings, the time of the first scan, and the
orientation check: "Which number is under the code, and does it read the
right way round?" (four numbers, one correct; plus "it is mirrored or
upside down"). On a colour panel, also "which colours are in the three
squares, left to right?" (three server-chosen orders of red, green, blue).
The page says the detection is experimental and links to deleting the
record. No IP, no user agent stored on a scan: only the first-scan time
and the check answers.

**Drawing it (HW-39), on every display class:**

- black modules on white, always (no inverted code on a dark theme), pure
  black and white only: no grey, no anti-aliasing, no dithering — on 1-bit
  e-paper too (the no-grey rule);
- module size a whole number of pixels, ≥ 2 px, aligned to the pixel grid;
  quiet zone 4 modules of white on every side;
- the largest whole module size whose code plus quiet zone fits the
  drawable area; on a round panel, the inscribed square;
- e-paper: a full refresh to white first, then the code in one full
  refresh, never a partial refresh over it;
- below the code, the two **check digits** (from the token: the service
  returns them) in the panel's largest legible font, and a `▲ this way up`
  arrow: text is asymmetric, so a rotated or mirrored panel shows it
  rotated or mirrored;
- colour panels add three solid squares in the service's colour order;
- if the module size would be < 2 px, no code is drawn: the panel shows
  the digits and the short URL as text.

**On the pick-from-the-list path** nothing is recorded, so there is no
token and **no QR is shown**. The panel shows the same check digits (chosen
by the page) and arrow, and the page asks the same orientation question
locally. Nothing is sent. After four corners were touched on the glass the
page sends no proof at all: the touch test already proved this screen.

### 5.7 Contribute (optional, after confirmation)

Offered after the screen is confirmed, never blocking anything, with
**Skip**: *"Help others with this board (optional)"*. It has four fields:

- **Maker** and **model**: free text with suggestions from
  `suggestLabels(candidates, library)`, from the vendors, names and SKUs
  that `boards/*.yml` and the corpus record. `normaliseLabel()` trims the
  text, removes control characters and angle brackets, collapses
  whitespace, cuts it to 64 characters and drops URL- or e-mail-like
  values. The server stores the normalised form, and the raw text only when
  it is non-empty, cut to 128 characters.
- **Photo** of the test pattern with the QR code, **for verification only**:
  JPEG, PNG or WebP, ≤ 10 MB and ≤ 8000 px a side. The server **re-encodes**
  it (WebP or JPEG, ≤ 2048 px a side), which drops every metadata block (EXIF,
  XMP, IPTC, ICC, GPS, device serial). A test uploads a JPEG with GPS and a
  serial and finds none in the stored bytes. It is stored in the platform's
  object storage and shown only to maintainers, in the private network-only
  moderation queue. It is **deleted automatically** when the contribution is
  verified (approved or rejected), after **30 days** at most if nobody
  reviews it, at once by `DELETE …/contribution`, and with the record. What
  stays is a flag that a photo was verified and the verification's outcome.
  It is never published, never kept with a library sample, and never part of
  a library release. A test shows a verified contribution has no photo bytes
  left in storage.
- **Shop link**: https only, ≤ 300 characters, no credentials in the URL.
  It is shown as plain text, not a link, until a maintainer approves it.
  A shop-domain allowlist is optional (`SHOP_DOMAINS`).

The step carries the only disclaimer, and a **required tick box** before
any field is sent. Wording (`contribution-licence-2`) **[lawyer]**:

> No personal data is in the photo or the text. The photo is only used to
> verify the settings and is deleted afterwards. The text is released under
> CC0 1.0.

CC0 1.0 is a dedication with no named licensee, so the text names no
operator. The photo is not licensed for publication: it is used only for
verification, and needs no wider grant. The record keeps the tick box's
version and the time it was accepted. **Moderation**: no text from a
contribution is public until a maintainer approves it (`pending` →
`approved` / `rejected`), and shop links stay plain text until then.
Contributions are rate limited (§5.4).

---

## 6. Home Assistant (HA-54)

HA uses the package twice. The frontend (vendored ESM) renders
identification, questions, the "What identification records" link and the
contribution step in its setup. The backend
(vendored Python twin) matches a panel's retained `up/fingerprint` against
its configured board, which is local and records nothing, and raises a
repair issue when they disagree beyond `T_DECAY`. The backend also
**relays** the identify session to the service server-side. Same model as
the page: choosing a board from HA's list records nothing, and choosing
**Identify** records the setup through the relay.

**HA without internet access.** If the backend cannot reach the service
(a probe request fails, or HA has no route out), HA does not offer
Identify. It offers the board list and points the person to the web
installer (the flashing page) to identify the board from a computer that is
online. A panel that HA set up stays local either way.

**Route: the HA backend relays; the browser and the panel never call the
cloud.** The backend calls the service with HA's shared client session
over https. The frontend reaches only HA's websocket API, and the panel
reaches only HA and its broker. Nothing in HA would block a direct browser
call either, but the relay also removes the user's browser (ad-blockers) and
the panel's network (IoT VLANs) from the path.

| question | finding | source |
|---|---|---|
| HA response headers | only `Referrer-Policy: no-referrer`, `X-Content-Type-Options: nosniff`, `X-Frame-Options: SAMEORIGIN` (switchable by `use_x_frame_options`) and an empty `Server` | core `homeassistant/components/http/headers.py:22-47`, `http/__init__.py:99,198` |
| CSP | none set by core and none in the frontend's `src/html/*.html.template`. The only CSP strings are in the `cast/` and `demo/` Cloudflare `_headers`, which an HA instance does not serve. A browser `fetch()` from HA's frontend or a custom panel to our origin is not blocked by HA. A user's reverse proxy may add one | core grep of `components/http`, `frontend` and `hassio`; frontend `cast/public/_headers:3` |
| CORS | HA's `cors_allowed_origins` governs requests *to* HA only. Our service answers the preflight with `Access-Control-Allow-Origin: *`, POST/DELETE and `content-type, authorization`, with no credentials | core `http/cors.py:35-79`; Fetch standard, CORS protocol |
| mixed content | an https HA (Nabu Casa, own cert) cannot `fetch()` http, so the service is https only. Private Network Access concerns public→LAN calls, not LAN→cloud | MDN *Mixed content*; Chrome *Private Network Access preflight* |
| ad-blockers | EasyPrivacy path rules hit `analytics`, `collect`, `track`, `metrics`, `beacon`, `telemetry` and `fingerprint` variants (e.g. `/api/collect\|$ping,xmlhttprequest` l.347, `/fingerprint/iife.min.js` l.966, `/rum-telemetry/*` l.2065). Pi-hole lists are domain-based. Hence §5.4's neutral paths, and no such word in the host name | `easylist/easyprivacy/easyprivacy_general.txt` (2026-10-08) |
| HA OS outbound | no egress firewall in the OS rootfs. The supervisor's only rule drops traffic to the docker gateway from outside the bridge | operating-system `buildroot-external/rootfs-overlay` (grep), supervisor `supervisor/host/firewall.py:27-68` |
| HA's client session | no host allowlist. The SSRF middleware only refuses redirects to loopback or unspecified addresses | core `homeassistant/helpers/aiohttp_client.py:54-100,217-236,289` |
| panels on an IoT VLAN | the panel never needs the internet: its record reaches HA over MQTT, and HA (which bridges both networks) relays it | design |

Commits read: core `19d25b3e9d85`, frontend `e47a7c3a45bc`, operating-system
`ece5bb5d791c`, supervisor `9ce1060ba7cf` (2026-10-08).

The standalone flashing page is the one client that calls the service from a
browser, from our own https origin. An ad-blocker is its only real risk, so
it fails soft: identification runs locally (nothing recorded) and a
refused request is shown once ("the identification service could not be
reached; identification continues on this computer, and nothing is
recorded").

---

## 7. Acceptance criteria for the other work

### 7.1 Firmware collector (probe and panel), HW-34 / HW-37

1. `fingerprint [silicon|pins|decay|race|i2c|all|collect]` on the probe prints one
   `{"t":"fp",...}` line that the package's `parseRecord()` accepts, ≤ 3584
   bytes, for esp32 and esp32s3 builds (a host test feeds a captured line
   to both implementations).
2. `rev`, `pkg`, `blk`, `strap`, `rst`, `flash.mfr/dev`, `psram.*` come
   from eFuse, registers, the flash ID and the PSRAM mode register; a
   quad build on an octal part (board E) still reports `psram.mb: 8`.
3. `pins` classes are `probe_pin_observe_ex()`'s, with `R` for every pin
   `probe_pin_is_dangerous()` refuses and `B` while a panel is driven.
4. Rescanning a bench board 3× in one session gives `d ≤ 0.15` between the
   records (measured target from the 0/304 rescans).
5. The panel emits the record once per boot on the console and retained on
   `disp/<id>/up/fingerprint`; a host test over its board table shows every
   pin the board config uses is `O`, and the collector never calls a pull,
   direction or ADC function on one; it never scans I2C or runs decay.
6. No MAC, unique id or NVS byte appears in the record (a test greps the
   line for the board's MAC).
7. HW-39: the panel takes the proof from the channel its setup came by: the
   console line `proof <URL|-> <digits> [<colours>]` from the page, or the
   MQTT message `disp/<id>/dn/setup/proof` `{"url","digits","colours"}`
   from HA (`url` absent on the pick-from-the-list path: digits and arrow only). It draws
   §5.6 on an RGB LCD, an SPI LCD, a round panel and 1-bit e-paper; a host
   test renders each into a framebuffer, checks only two values appear,
   whole-pixel modules and the 4-module quiet zone, and decodes it back with
   a reference decoder. The proof stays until the next touch or 10 minutes,
   then the normal screen returns.

### 7.2 Flashing page, WEB-25 / WEB-26

1. The page inlines the package unchanged (`tools/mksite.py` reads it from
   `node_modules/@lumilang/board-fingerprint`), and
   `tools/test_page.js` drives a recorded probe session: the page adds
   `usb` from `getInfo()`, runs `match()` after each section, follows
   `next`, and shows the decision with its candidates and distances.
2. Questions from `chooseQuestion()` are shown with `dont_know`; at most
   three; an answer re-runs the match.
3. The first stage is the WEB-24 list of boards. Detection is a helper, not
   the way in: under the list, and in a search that matches nothing, **Can't
   find your board? Detect it** opens the detect panel (WEB-35). Beside its one
   **Start detection** button there is only the one-line link
   "What identification records →" to the explanation of §5.2: no
   disclaimer and no checkbox. On the pick path a test sees **no request**
   to the service at all, and the flow completes offline.
4. On the identify path, the page posts `POST /v1/identify`, then
   `/answers` and `/outcome`, all built by `buildSetupPayload()`. A test
   passes a payload with an SSID, a password, a MAC and NVS bytes and finds
   none of them in any request. If the service is unreachable, the page
   searches locally, records nothing, and says so once.
5. "Delete this setup's record" is on every stage after identifying. It
   sends `DELETE /v1/identify/{id}` with the stored key and confirms on
   screen.
6. The result wording follows §0: "We don't know this board yet" leads to
   the questions (narrowing the corpus), then the probe. "It's not this
   board" offers the ranked candidates, the full picker (WEB-24), the
   import form and "run the probe". An imported board is sent as
   `import:{format, importer, board, unmapped, warnings}`, never the input
   text.
7. On apparent success the page posts the outcome, which links the
   fingerprint to the board configuration. It then sends the `proof` line
   and says "Scan this code with your phone to add this display to the
   database". The person scans, types the two digits (no phone), skips, or
   says "I can't see anything" (`success:false, failed_stage:"screen"`).
   On the pick path the page chooses the digits and checks them locally.
8. Contribution comes last, optional, with **Skip**: maker and model (with
   suggestions from `suggestLabels()`), a photo of the test pattern with the
   QR code, and a shop link. The submit button stays disabled until the
   tick box with the §5.7 wording is ticked. The request is built by
   `buildContribution()` and uploaded as multipart to
   `POST /v1/identify/{id}/contribution`.
9. A refused or unreachable service is shown once and never stops the flow.

### 7.3 Service, SRV-28 / SRV-29

1. The routes in §5.4 with zod schemas generated from the package's
   validator vocabulary; contract in `contract/setups.md` saying
   identification is experimental and recorded when used.
2. `POST /v1/identify` returns the same decision and candidates as the
   package's `match()` on the vectors, starts the setup record and returns
   the session `{id, key}`. There is no route that identifies without
   recording, and no notice field: the service requires none.
3. Stored records hold no IP, no HA instance id, and brand and model
   normalised, with the raw text only when non-empty and ≤ 128 characters.
   The shared rate-limit table is swept (issue #26).
4. A test posts forbidden fields and finds none stored; the request log for
   these routes holds no client address.
5. Retention (none, proof links 30 days) tested with a moved clock;
   `DELETE` removes the free text, the photos, the key link and the proof token.
6. The proof page records the first scan time only, shows §5.6's content,
   in the i18n catalogues, and answers 410 after expiry.
7. CORS preflight from an arbitrary origin succeeds without credentials.
8. The tables are in the `setups` schema; a test finds no foreign key or
   join to `users`, `auth.*` or `store.*`.
9. States (§5.5) are computed by the server. Confirmations are scored and
   clustered with the package's `promote()`. `GET /v1/boards/promotable`
   exports only clusters that pass the rule (≥ 3.0 from ≥ 3 sessions on
   ≥ 2 days with a glass or QR confirmation, or one plus a maintainer's approval), and
   a test shows that a single confirmation is never exported. Pending
   confirmations live on as anonymous entries for up to 12 months.
10. Contributions (SRV-30): a required tick-box version (`contribution-licence-2`)
    with `accepted:true`. Photos are re-encoded, with every metadata block
    dropped (a test uploads a JPEG with GPS and a serial and finds neither in
    the stored bytes), and held to type, size and dimension limits. They are
    stored in the platform's object storage and shown only to maintainers on
    the private network listener. A photo is deleted on verification (approved or
    rejected), after 30 days unreviewed, by key and with the record; only a
    verified flag and its outcome remain. A test shows a verified
    contribution has no photo bytes left. No text is public before a
    maintainer approves it, and shop links are plain text until then. Rate
    limited.

### 7.4 Home Assistant, HA-54

1. The vendored copies are byte-identical to lumilang-tools at the pinned
   commit (`scripts/board_fingerprint.py --check` in CI) and the vectors
   pass on the vendored Python twin.
2. A panel's retained `up/fingerprint` is matched against its configured
   board; a mismatch raises a repair issue that names both boards.
3. Identify sessions go from HA's backend to the service (one client
   session, a 10 s timeout, failures logged once and never blocking setup).
   The frontend makes no request to the service. Matching a panel's own
   fingerprint against its configured board is local and records nothing.
4. HA's setup (adding a panel) offers choosing a board from HA's list, which
   records nothing, or **Identify**, with the one-line "What identification
   records →" link beside it, which records through the relay. **Without
   internet access** (the backend cannot reach the service), HA hides
   Identify and points the person to the web installer instead. "Delete this setup's record" uses the stored
   key. It shows the same results, "It's not this board", questions (at most
   three, `dont_know`, Skip), the QR request "Scan this code with your phone
   to add this display to the database" and the optional contribution step
   with its required tick box, all through HA's websocket API. Photos are
   relayed by the backend.
5. HA sends the screen proof to the panel by `disp/<id>/dn/setup/proof`;
   the person scans or types the digits in HA's dialog.
6. Relays carry `client:{kind:"ha", version, instance}` where `instance` is
   a random id generated once per HA install, never HA's own uuid.
