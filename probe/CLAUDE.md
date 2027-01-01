# probe/ — board identification firmware

The display and touch start code in `main/display.c` changes only when a task asks for it: read `components/board_io/CLAUDE.md` first.

Measures an unknown display board and runs, safely, the steps the setup service orders (Detect my board, WEB-34):
fingerprint, I2C scans, rail and expander steps, a lamp search, test pictures through a map the service sends. It holds
no board table and ranks nothing (SRV-36). A separate project from `panel/` on purpose: the probe drives pins it knows
nothing about; the panel drives one known board.

The probe carries every driver `components/board_io` has, on every chip it builds for: the board data is incomplete and
this firmware exists for the boards we do not know. Only a real hardware limit of a chip (no RGB peripheral on the
ESP32-C3) may leave a driver out; "only ESP32 boards carry X" is a gap in our data. Write "the boards we know", never
"only X has Y".

The electrical fingerprint identifies a board during setup and serves board maturity (enabling new ports); it never
tracks a device or a person (2026-10-10). It is not joined to accounts, the key-derived id or analytics; the MAC only
groups records; a new use needs a register change. Emulator, host and synthetic scans stay out of real-scan statistics.

The browser flashing page belongs to the probe: `tools/mksite.py` and
`tools/boardgen.py`, with board data in `boards/` (the boards the firmware builds for) and
`boards/reference/` (harvested pin maps, indexed by the committed `INDEX.md` beside them). `tools/boardgen.py --help`
writes the panel's board headers. `tools/mksite.py --debug` adds the console and pin grid to a local build only (WEB-35).
The page's specification (flows, states, constants, API, storage) is `tools/PAGE-SPEC.md`.
`PROBING.md` explains each mechanism; `DETECTION-STRATEGY.md` is the record of the on-device ranking this probe no
longer does.

## Before changing the flashing page or the probe: what they must be

Read the requirements first, then change code: `probe/CAPABILITIES.md` (WEB-99, numbered assertions with their test),
and the register entries for the flow you touch: WEB-24 (list install tests the board before the panel starts), WEB-35
(detection, one card at a time), WEB-39 (one combined first flash), WEB-102/103 (evidence), WEB-104 (no broker),
WEB-105 (one setup path after the probe), WEB-106 (orientation and colour repair), WEB-107 (labelled fingerprints).
`python3 tools/probecoverage.py check` and `node tools/test_page.js` say which are enforced. A behaviour no requirement
names is recorded before it is built; a fix names the requirement it serves.

The rules for this flow (2026-11-26):
- Simple. Every sentence and button makes the page harder to use: one short question per card, one primary and one
  secondary action, the secondary a visible button, never a text link.
- One write. Probe, panel and settings (Wi-Fi included) go on the chip in one flash wherever the layout allows; after the
  probe every path runs the same setup.
- No broker. A first install has no MQTT; everything the page needs, including the evidence it collects, goes through
  the page and its service.
- Ask only what a person can judge and what matters to them. Mirroring is asked with one F; rotation is not asked,
  because a person holding the screen upside down answers "upright" and turning it fixes it for them. Answers that make
  no difference to the person may be wrong. Touch is measured from taps, not asked.
- After a flash with a chosen firmware, the display and touch tests run by default, each skippable.
- A fix for something a user hit replays their real path in the page harness (red before, green after); a test that
  injects the decisive step proves nothing about their path.
- Host first: the page harness and the host backtest answer almost everything; QEMU only for the probe's ESP-IDF flow.

## Verifying without hardware (seconds, tinylab-friendly)

- `main/logic.c` is pure logic, plain `cc`: `probe/test/test_logic.c`.
- `make -C probe/test/host backtest`: every console step against a simulated board (`probe/test/host/truths.c`); `golden` diffs each
  profile's records against lumilang-tools' `fixtures/golden/` (`golden-write` rewrites them); `build/backtest serve PROFILE` is a live console.
- `python3 components/board_io/test/test_board_io.py`: which driver family each board file's
  controller names (`components/board_io/`, HW-64, shared with `panel/`). It also runs board_io's setup-line parser over lumilang-tools' `setup_line.json`, the capability report of both firmwares' switches, `board_io_line_check` and the tolerant board-id lookup (HW-157, HW-158; `test_board_io_line.py`).
- `python3 tools/lcdgolden.py check` (HW-97; `write` after a deliberate change): the esp_lcd calls the probe (`backtest lcdtrace`, `simhw.c`)
  and the panel (`components/board_io/test/test_board_io_golden.c`) make, each with board_io's driver table under its own switches (`lcdgolden.py switches probe|panel`), for each board in
  `components/board_io/test/golden/cases.tsv`, against `probe.trace` and `panel.trace` there, and `differences.txt`, the meant differences between the two
  (clock, queue, order after create, i80 options, ...; each kind explained in the tool). Init bytes are the fake's stand-in rows (`lcd_trace.c`), so a
  trace holds which driver is built, its bus figures and the call order, not the vendors' tables. A refactor of the driver list shows here as no
  change per side, or as one named difference. The e-paper bytes are `golden/epd.trace` (`epd_panel.c` on fakes, run by `test_board_io.py`) and `panel/test/test_epd_frame.c`. Seconds; nothing here ran on glass.
- `probe/CAPABILITIES.md` (WEB-99): what the identify, test and flash path must do, as numbered assertions with their test, tier and status; `python3 tools/probecoverage.py check` fails when a corpus board's touch family or display bus has no probe test and `probe/coverage_gaps.yml` does not name it with an issue.
- `python3 tools/test_boards.py` keeps board files and the panel's generated headers in
  agreement; `node tools/test_page.js` drives the flashing page against a
  board that is not there (no npm — `tools/pageharness.js`).
- `python3 tools/journeys.py run` (WEB-101, `--help`; a lab and headless Chromium): every journey a person can take from plugging a board
  in to a working panel, each driven against the firmware's own console (`tools/journeys/panelserve` is `panel/main/panel_setup.c` built as a
  Linux process) and judged by one property on every state it passes through: it reaches a working panel, or it ends somewhere true of the board
  that names a next action, and whose own record agrees with the serial log. `journeys.py fields` is the static half, seconds and no browser:
  every field the page reads off a board line, and every field a stand-in prints, has a firmware that prints it, and a line the firmware repeats
  (its period read from the firmware, not restated) is repeated by every stand-in. `journeys.py mutants` plants past faults back in the page and
  requires each to be caught; `journeys.py selftest` proves every check can fail. A stored real install replays as a journey
  (`tools/journeys/runs/`). A journey whose failure nobody has attributed is held and named, never left red; `--no-held` judges it as if it were not.
- `python3 tools/owner_flows.py run` (WEB-101, `--help`; a lab, headless Chromium and QEMU): the install flows on the built page, each named for what the person installing does and sees (detect with and without touch, pick from the list, Development and Production, Wi-Fi, every failure, a retry, a publishable site); `tools/journeys/held.json` holds the flows still red, each with its issue and date, and a flow leaves it only by passing. A page, probe or install change merges only with these green, and the decisive step (a typed tap, a hand-laid NVS, a stand-in that says the board kept its setup) is never injected: the real bootloader, panel and probe decide.
- `python3 tools/firstflash.py --help`: the page's first flash, probe in ota_1 beside the panel, per flash size (WEB-39); `panel/test/qemu_first_flash.py` (lab) boots it.
- `python3 tools/sitecheck.py site` (or `--url` for the published site): every page, manifest, part, chip image and asset the site should hold is there (WEB-36); `--help`.
- `python3 tools/tidtally.py tally|replay --help` (HW-113): what each identification technique earned from saved session exports, and the ranker with the `tid` lines kept and removed. A new technique states its expected gain and its keep-or-remove criterion before it is built, and is replayed before and after (2026-10-16).
- `python3 tools/emitcheck.py check` measures every `probe_emitf` format
  literal in `main/` against `probe_emitf`'s own buffer, so a report line too
  long to print fails here rather than vanishing from a transcript.
- `python3 probe/test/test_fingerprint.py`: the `fingerprint` record (`FINGERPRINT.md` §1,
  `components/board_fp/`, shared with `panel/`) and its budget;
  `BOARD_FINGERPRINT_PY=<the package's python/ dir>` adds the package's
  `parse_record`. `qemu_fp.py esp32s3|esp32c3|esp32` (lab; HW-71 boots the C3 probe) captures `test/fp_runs/` from a `PROBE_QEMU=1` image: ADC stubbed
  (a release image never boots there: the S3 hangs in esp_adc's boot calibration, the C3 reboot-loops on an interrupt-watchdog at its first ADC read), no decay sweep and no panel (QEMU never finishes either); `--build-only` just builds.
- `python3 probe/test/qemu_strap.py [--no-build]` (lab; `--help`, HW-79): a QEMU s3 probe takes `step` and `lamp` on GPIO 0 and refuses flash, PSRAM and console pins; no pad model, so the level after release is the host backtest's.
- `python3 tools/e2e_identify.py --dev <API URL>` (lab): the page's setup loop (WEB-34) against a deployed fleet API, its serial port a QEMU probe per chip;
  `--host all` makes it the host build per golden profile, against the pinned lumilang-fleet-api in process (CI) or `--dev`; `--replay`
  a recorded real-board console. `python3 tools/linecheck.py check`: every line type the page or the API reads has an emitter.
- `python3 tools/chain_mutants.py run [--set fast|slow]` (`--help`): each real past mistake of the chain put back into a copy of the tree; a gate above must go red or it fails (WEB-41). `fast` ~25 s runs on a chain PR, `slow` in its own job on each main push that publishes.
- `BOARD_FINGERPRINT_DIR=<package dir> python3 probe/test/test_fp_console.py [--regen]`: `fingerprint.c` and `panel_fp.c` unchanged on the host
  (`test/fp_host/`), their consoles through the package's JS parser and Python twin; decay values and race loads
  are synthetic, the line format and fields are the firmware's; the race must rank the loads, and a pin that crossed
  nowhere must be absent from `decay.pins` and derived through the package's `decayEligible`. `test/fp_host/captures/` is `--regen`'s output.
- `python3 probe/test/fingerprint_reencode.py [IN [OUT]]` re-encodes stored v2 fingerprint records as v3 (JSON lines, files only;
  `--help`, `--selftest`).
- `python3 probe/test/pin_decay_replay.py <transcript>` is the analysis for a
  `decay` run; `--selftest` checks its arithmetic against synthetic records.
  `PROBING.md` §4.1 documents the command and its controls.
- `draw` colour checks (HW-111, HW-136): `probe/test/host/draw_cases.sh` runs every answer's `obs`, the corners' follow-up card and `again` (`SIM_ANSWERS=id=value,...` scripts the simulated owner, each entry once, in order); `make draw-mutants` plants each slip of `draw_mutants.tsv` into `lamp.c` (`mutants.sh`) and the cases must go red (~4 s); `python3 probe/test/ask_size.py` keeps each draw question under the 704-byte ask line. `SIM_FRAME_PPM=PATH` makes the backtest write each panel's frame, as the probe drew it, to PATH (WEB-106).
- What a picture is driven at (HW-8, PROBING 0.7.1): `probe/test/host/drive_cases.sh` runs gentle, slow and the panel's own settings, the yes in between, a held pin and the way back to the reset strengths (`pins_ever_strong=` and `pads_off_default=` in the transcript; `clock_bits_over=` counts the clock edges a panel with no select hears before the bus opens); `make drive-mutants` plants the slips of `drive_<file>_mutants.tsv`. `python3 probe/test/qemu_drive.py esp32s3|esp32c3|esp32` reads the pads' registers in QEMU while each bus is open. Only a board shows whether 5 mA carries a picture.
- `draw` on an SSD1683 or UC8179 map (HW-98): `probe/test/host/epd_cases.sh` runs the frame, the three-refresh budget, a stuck BUSY, no memory and the pins a question finds held (`SIM_EPD_STUCK`, `SIM_EPD_SILENT`, `SIM_HEAP_MAX`; `epd_frames=` and `asked_state=` in the transcript); `epd-mutants` plants `epd_mutants.tsv` into `display.c`. Nothing here ran on glass.
- `display_id` (HW-112): `probe/test/host/display_id_cases.sh` reads a simulated controller (`SIM_LCD_ID=miso|sda|rd[:FAMILY]`, `lcdread.c`) for confirm, reject and no_read,
  and refuses an e-paper map; `make display-id-mutants` plants each slip of `display_id_mutants.tsv` into `display.c`; `backtest idrows` fails on a row without its datasheet page. Nothing here ran on glass.
- `listen pins=auto|G,G,... [ms=500-60000]` (console, HW-117): the person presses every button or turns the knob once; the weak pull-up on free pins, one `press` line per change held 20 ms, then `listen` (pressed, encoder pairs; pin 0 is BOOT, flagged `strap`) and the `tid` trace of technique B; nothing is driven. `probe/test/host/listen_cases.sh` scripts the fingers (`SIM_PRESS=G@MS+HOLD[~BOUNCE],...`, `SIM_RESET_AT=MS`; a transcript also ends `pulls_left=N`), `make listen-mutants` plants each slip of `listen_mutants.tsv` into `listen.c`.
- `probe/test/host/expander_cases.sh` (HW-152; `make expander-mutants` plants each slip of `expander_mutants.tsv` into `display.c`, the cases must go red): a `lamp map` with `exp=`, `expio=` and the rest brings the IO expander's reset, power and backlight up through board_io's sequence, and down, and an ST7701 with `expio` init pins is sent its init over them; the transcript's `expander_ops=` is what the lines asked of the simulated chips, in order. `SIM_EXPANDER_ABSENT=1`: no chip answers. `layout_cases.sh` is the `expander` step's switch on each chip (HW-84); the chips' registers are board_io's `board_io_expander_map.c`, and `make layout-mutants` plants each slip of `layout_mutants.tsv` into them.
- `probe/test/host/touch_cases.sh` (HW-123): each I2C touch family passes four marks against its simulated part and is silent against another's, the GT911's two addresses and reset; `make touch-mutants` plants each slip of `touch_mutants.tsv` (touch.c) and `touch_io_mutants.tsv` (board_io's I2C open) and `touch_spi_mutants.tsv` (board_io's SPI open and the XPT2046's commands), the cases must go red. The SPI parts: `touch spi cs=G ctrl=STMPE610` and the XPT2046's marks run there too.
- `lamp map ... borrow=1` (HW-164): a named controller board_io calls a fallthrough is sent the ILI9341 init and the `driver` line says `init borrowed: ILI9341 for <controller>`; without the word nothing is driven (cases in `probe/test/host/Makefile`). Only the page sets it, for a board whose card shows the borrowed callout.
- `hello` (HW-153) carries `"draws":[...]`, the buses `pl_bus_probe_draws` allows on this chip (`pl_bus_draws_list`); the service believes it over its table, and a probe without the key is judged by the table. A bus added to the gate shows in the hello with no second edit.
- `probe/test/host/dsi_cases.sh` (HW-154; `make dsi-cases` builds the P4 host binary `build/esp32p4/backtest` and runs it, then `make dsi-mutants` plants each slip of `dsi_mutants.tsv` into `display.c`): a `lamp map` with `bus=dsi dsi=lanes,Mbps,ldo,mV rgb=...` opens the panel through `board_io_dsi_open` after the expander lines, picks the board's revision on their bus (`SIM_REVISION=ADDRESS[:BYTE]`), refuses less PSRAM than two frames (`SIM_PSRAM_FREE=BYTES`) and a failed open (`SIM_DSI_FAIL=1`), and closes it first on the way down; the `dsi:` words in `expander_ops=` are what board_io was asked.
- `rail [gpio]`, `rail hold <gpio>`, `rail release`, `step pins=...`, `i2cscan <sda> <scl> [addrs=HEX,..|full=1]` (HW-148: a 16-address list first; ranked from `boards/board-data.json` into `main/i2c_ranked.h`, which the image build and the host Makefile write with `tools/i2c_priors.py header`; `tools/i2c_priors.py report` grades it), `expander ...` and
  `touchrst ...`, `xpt2046 ...`, `touch spi|i2c ...` (HW-107, HW-123: four marks, one `{t:touch}` line; i2c takes `rst=G addr=0xNN`, drives FT5x06 and CST816 families through board_io, says `absent` when nothing ACKs and `identified` when the CST816 id byte agrees with `ctrl`; `SIM_CST816=<hex id>|none` scripts a CST816 and the transcript's `touch_i2c=` lists its register traffic; `SIM_XPT_CS=G` puts a simulated XPT2046 on that CS, `SIM_XPT_FIXED=1` a finger that always touches one corner, `SIM_TOUCH_MARK=1` a finger (`SIM_TOUCH_TAPS=m;X,Y;...` where each tap lands, `SIM_TOUCH_OFFSET=DX,DY` every finger moved, `SIM_XPT_SLIP=PX` the XPT2046's top-left tap, `SIM_XPT_SLIP_ONCE=PX` only its first press (HW-280); `SIM_TOUCH_WIRING=SWAP,MX,MY,W,H` a controller wired to that triple instead of the picture's; a hit is within 24 px + 6 mm of the mark, `lamp map wmm=` or `dmm=` gives the millimetres, and `make touch-mutants` plants slips in that rule), `SIM_TOUCH_GLASS=W,H` (the map's) that finger as the glass sees it, read in the glass's own frame (HW-194: `touch_cases.sh` and `dsi_cases.sh` tap the eight swap and mirror triples; `make touch-frame-mutants` and `make dsi-mutants` plant each slip), `SIM_TOUCH_PART=NAME[@0x14,0x5d]` the one family that answers, a GT911 only at the I2C addresses listed (`SIM_GT911_ID=9271` its product id), an STMPE610 only at the chip select after `@`) (console): the server's measure-and-execute primitives (HW-79, HW-80, HW-84, HW-85, HW-87, HW-107; contract in `test/vectors/primitives.json`); `probe/test/host/build/backtest console TRUTH NEEDLES CMD...` runs console commands against a truth; its transcript ends `hal_drives=N`, the simulated pin, bus and panel calls the run made (`hal_drives=0` proves nothing was driven), then `pins_left_driven=`, the pins still in an output mode. It then lists `pin_edges=` for each pin driven and released four times or more (`38:H@0,38:F@550`: H/L driven and read back, F floating, ms from its first edge), the lamp blink's timing; `SIM_AGAIN=N` answers the first N `lamp.lit` questions `again`.

CI builds one image per silicon family (esp32, esp32s3, esp32c3, esp32p4), not per board;
the page picks the build by the chip and flash it reads (WEB-39). Exact commands:
`.github/workflows/build.yml`.
