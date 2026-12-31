# Probing an unknown display board

How the probe works out what a board is, why each step is in the order it is,
and what every measurement does and does not prove. Requirements `HW-2`,
`HW-3` and `HW-4` state the obligations; this explains the reasoning behind
them.

The short version: **eliminate, rank, then let the panel be the judge.**
Nothing here identifies a board on its own. Measurement narrows the field to
something a person can settle in a couple of questions, and the questions are
only the ones with no instrument on the other side.

Since 2026-10-14 the probe runs no guided stages and ranks nothing: the setup service orders each step (SRV-36,
WEB-34) and the probe executes it. The mechanisms below are what those steps measure; `DETECTION-STRATEGY.md` is the
record of the on-device ranking that came before.

---

## 0. Methods today

One short description per method the probe runs now; each ends with its WHY and ids. Every method measures or
executes what the server orders and decides nothing (SRV-36). Replies are one JSON object per line.

### 0.1 Decay scan

`decay` times every usable pin (GPIO 0-48, not reserved) in two phases. Floating: an internal pull brings the pad to a
start level, the pull is released and the time until the pad crosses the logic threshold is taken, up to a ceiling
(default 20 ms, three trials). Pulled: the opposite pull is applied and the crossing time taken (ceiling 1 ms). A pin
that never crossed reports -1, one that never started -2, a declined pin -3; die temperature is recorded. The scan
collects, the server interprets.

WHY: a powered high-impedance input has no DC path, so only timing reaches it. HW-12, HW-34.

### 0.2 Pin test

Observe reads a pin under the internal pull-up and pull-down, plus the ADC where one exists, and names it free,
held_high, held_low, analog, reserved or busy. Drive (`probe_drive_checked`) latches the level, enables the output at
the weakest strength (about 5 mA), and waits up to 8 ms for the pad to follow. A pad arriving after 0.5 ms is reported
as slow; one that never arrives is released and never driven again this run. Reserved pins and
a measured driver are refused, a strap is not; nothing retries harder. The strength is set before the output is enabled, and a
released pin gets its reset strength back; so does every pin before `boot panel` restarts, because the setting outlives that reset.

The read-back finds a short and a strong driver. An output of 100 to 300 ohm stops between the levels and can read as either, so a pass is not
proof that nothing drives the pin.

WHY: winning a contest is the one outcome that damages hardware. HW-8, HW-79.

### 0.3 I2C port detection

Each line is read under the internal pull-up (level and millivolts), released from low, and its rise timed (cap 1 ms).
A line low at idle gets nine clocks and a stop, once. The pair is refused as `stuck_low`, `clamped` (below 2.3 V) or
`no_rise`. A pair touching GPIO 19/20 is skipped when the console is the chip's own USB. Pull-ups are internal only.

WHY: a divider reads as a bus and acknowledges everything (PROBING section 5). HW-80.

### 0.4 I2C address detection

Open-drain, no line is driven high. The half period is five rise times, 50-500 us (10 kHz down to 1 kHz). Addresses
0x08-0x77 are each addressed three times; one missed acknowledge drops the address. More than eight answers, or four in
a row, mark the whole bus `implausible`; a released one reading low is `contention`. Only address bytes are written.
An `implausible` bus lists up to 16 kept addresses as `seen` (never confirmed, no identity read); more than 16 lists none.

WHY: a real device answers every time; a fault answers for nobody, and a board with many parts answers a lot: the list is weak evidence for the server. HW-80.

### 0.5 I2C identification (do not implement)

Do not read identity registers. An unidentified part at 0x20-0x27 or 0x38-0x3F may be a PCF8574, which drives its port
from any byte written, or a CH422G, which takes the byte as its mode. A pointer or command byte there changes outputs.
Read only after a board is selected with confidence, and never from memory of a datasheet.

WHY: DEC-142, HW-80. Today the code still reads ids at addresses outside those ranges (GT911, CST816, AXP, ES8311, AW9523, PI4IOE5V6408)
and, after `expander.go`, expander defaults; removal is an open question (section 0.14).

### 0.6 Lamp (backlight) step

`lamp pins=G:L,... [white=0|1] [hold=1000-60000] [blink=400-4000]` drives a group of at most eight distinct pins with the
checked drive, optionally brings the staged map up (`lamp map KEY=VALUE`, power enables first, 50 ms soft start) and fills
white, asks `lamp.lit` for `hold` ms (default 20 s), then releases everything. The record names what was asked, driven and
failed. The server picks the groups and the level (1, then 0 for an active-low lamp); the probe never searches.

`blink=MS` is the period. The group is driven at its level for half of it and released floating for the other half
(5 mA, read back on every on edge); with white and no pins the frame alternates white and black instead; the nothing-driven
check stays steady. A change is judged better than a remembered level, and a faint IPS glow shows only as one. The
options are lit (blinking, or lit), dark, steady (lit and not changing) and again, then the escape every question gets.
Again is not an answer: the question is put afresh while the blink runs on, eight times in all, then the record's answer
is null. `blink_ms` and `shown` are in the record.

A `ctrl` joined with `+` keeps its first part: an RGB map stays ready (the Elecrow 7-inch, `EK9716BD3+EK73002ACGB`), any
other bus is unready, and the `lamp_map` record's `why` (ctrl, bus, sig, else null) says which key is missing.

WHY: the person is the only instrument for light. HW-86, HW-108, HW-76, HW-25.

### 0.7 Display draw test

`draw bars|stripes|blue|red|green|white|corner|corners|letter [hold=ms] [at=...]` (`at` in 0.7.1) brings the staged map up and draws one picture in 20-row strips: four RGBW
bars (kept for a service that still orders them), colour ramps (`stripes`, WEB-106), a pure blue, red, green or white fill, or 48 px
white squares on black. One question follows, every list ending in "I do not know" and then the escape every question gets; `corners` adds a
millimetre question; `letter` (HW-163) draws one white F, 10 units of a thirteenth of the short side tall, centred on black inside the inscribed circle, and asks which of seven turns and mirrors of it the glass shows (`image.shape`; hello carries `"letter":true`). The next question waits two frames (at least 250 ms) after a draw. A controller with no driver (every e-paper)
drives nothing and reports `none`, meaning cannot test.

The colour test (HW-111, HW-136) is the stripes, then the four fills in the order blue, red, green, white. A fill asks one question, which
of black, white, grey, red, green, blue, cyan, magenta, yellow, another colour the person sees; the probe settles nothing from it (`obs` is
empty). The server reads the four answers together: a swapped colour order, an inversion, swapped bytes or one dead channel each give a
different row of four colours (SRV-80). `stripes` draws red, green and blue ramps, each from black to the full colour, labelled R, G
and B in white at the black end with a 0 above it, all inside the inscribed circle (`pl_ramps_pixel`), so a round glass shows it whole and
the page's preview is the same picture: an inverted glass starts the ramps white, a red/blue swap shows the R ramp blue, a mirror shows
the labels mirrored, and a stuck or swapped data line breaks a ramp into steps or bands. It offers ok, garbled, dark, again and unknown;
which data line is at fault is no longer named (the sixteen bit-stripes did that, and nothing read it). Each ask line stays under the
704-byte buffer (`probe/test/ask_size.py`). `again` is a request, not an answer (HW-100): the picture is drawn and asked afresh, eight
pictures in all, then the answer is null. The `draw` record carries `shown` and `obs`, the facts the answer settles, named for the
service; a name the answer leaves open is absent:

| name | values | settled by |
|---|---|---|
| `colour.order` | `rgb`, `bgr`, `unknown` | bars |
| `colour.inverted` | `true`, `false`, `"unknown"` | bars |
| `image.garbled` | `true`, `false` | bars or stripes that are noise or wrong |

The probe only names; ranking on them is the service's. `rgb.scan` is not ported (parked).

NECESSARY: the probe does not confirm a board without a passed display test. Passed: the `draw` record has `drawn` true
and the owner's answer names no fault (the page asks the stripes, the four fills and `corner` tl); a fault a flag mends is repaired once,
redrawn and asked again, and anything else is failed. `drawn` "failed" is failed; `drawn` "none" is untestable, so an
e-paper board is checked by the owner on the panel after install (no-touch verification, PENDING). `lamp white=1` follows
the same rule for the backlight: lit passes, dark fails, white "none" is untestable. One consent per board (DEC-134, DEC-140).

WHY: a wrong answer must name a fault, and an unlit or untested panel must not read as failed. HW-92, HW-86, HW-26, HW-25, HW-4, WEB-24.

`display_id` reads the staged map's controller id before any picture, with its power enables held and under the board's
draw consent (DEC-172). SPI is clocked by hand: the command with DC low, one dummy clock, four bytes with DC high, sampled
on the rising edge; on MISO when the map states one, else on SDA (released before the last command bit falls) only for a
controller whose datasheet makes SDA bidirectional. i80 reads D0-D7 with RD after a dummy read. A row that documents SWRESET
gets 0x01 and 5 ms first. RDDID 0x04 and RDID4 0xD3 are both read; the id may sit behind one dummy byte. One line:
`{"t":"tid","tech":"display_id","map","controller","fired","path":"miso|sda|rd|none","found","result":"confirm|reject|no_read","read":{"04","d3"},"why","ms"}`.
`reject` needs an id naming another family; all 0x00 or 0xFF, or bytes no row names, is `no_read`, never a rejection. A `no_read`
with `why` "contention" clocked nothing: a pin of the map failed the pin test (0.2), and a `contention` line before it names the pin.
RGB, QSPI, e-paper (0x04 is a UC8179's power-on), ILI9488 (its SDO does not release) and ILI9342 (no sourced row) are not read.

| family | read | id | SDA read | source |
|---|---|---|---|---|
| ST7789 | 0x04 | 85 85 52 | yes | ST7789V V1.3 9.1.3 p.165, SDA p.32 ([pdf](https://www.newhavendisplay.com/appnotes/datasheets/LCDs/ST7789V.pdf)) |
| ILI9341 | 0xD3 | 00 93 41 | yes | ILI9341 V1.11 8.3.23 p.187, SDA p.11 ([pdf](https://cdn-shop.adafruit.com/datasheets/ILI9341.pdf)) |
| ST7796 | 0xD3 | 00 77 96 | yes | ST7796S V1.0 9.3.17 p.233, SDA p.43 ([pdf](https://files.waveshare.com/wiki/common/ST7796S_Datasheet.pdf)) |
| GC9A01 | 0x04 | 00 9A 01 | yes | GC9A01A V1.0 6.2.1 p.97, SDA p.11 ([pdf](https://files.waveshare.com/wiki/common/GC9A01A.pdf)) |
| GC9107 | 0x04 | 00 91 07 | yes | GC9107 V1.2 6.2.1 p.65, SDA p.10 ([pdf](https://github.com/Xinyuan-LilyGO/T-QT/blob/230f0c0ea7677fdde29ca7a49a419dbf597e6b3e/doc/GC9107%20DataSheet%20V1.2.pdf)) |

The rows live in `display.c` with their citations; `backtest idrows` fails on one without a datasheet, version and page.
WHY: pin twins measure alike; an id read on a candidate's pins confirms or rejects it before the owner judges a picture.
HW-112, DEC-171.

### 0.7.1 Two strengths: gentle until the yes, then the panel firmware's

`draw <picture> at=gentle|slow|firmware` (gentle when unsaid). `lamp white=1` is gentle; the touch test runs at the setting the
colours were confirmed at.

| `at` | drive | SPI, QSPI, i80 clock | RGB clock | when |
|---|---|---|---|---|
| `gentle` | 5 mA | at most 10 MHz | at most 16 MHz | every picture before the person confirmed the screen |
| `slow` | 5 mA | at most 5 MHz | 8 MHz, or what 30 frames a second need | the same picture again when `gentle` was broken up |
| `firmware` | each pad's reset strength | 40, 40, 20 MHz | the map's `rgb=` | after the confirmation, on pins that just passed the read-back |

5 mA is the datasheets' nominal figure, and so are the numbers in `driving`: the ESP32's flash-supply pads (GPIO 6-11, 16, 17) give about half
of it. RGB has no memory of its own to hold a picture, so `slow` keeps 30 frames a second (800x480: 14.6 MHz; 1024x600 stays at 16 MHz); a
controller's rated minimum clock may lie above either setting, which is unproven, so a dark or torn RGB picture at `slow` counts for nothing.
An e-paper keeps its vendor's clock where that is lower. The panel firmware's clocks are `board_io_flush_cost.h`'s, its strengths
`board_io_pad.h`'s, so both sides change together.

I2C is apart from the pictures: every probe use (the search, a chip's identity, the expander's and the touch part's bus) pulls low at 10 mA, also
after the confirmation. A line keeps that strength until a picture or a pin test sets its own, or `boot panel` puts it back. Unproven on hardware.

- Before a peripheral gets the bus pins, each output of the map is driven low and high through the pin test (0.2), chip select first
  and high, the clock and then the reset last. A pin that fails is in `failed`, the map is released and not drawn. A pin the chip
  reserves cannot be tested: it is in the `driving` line's `untested`, and the map is never drawn at `firmware`. The second select of a colour
  e-paper with two controllers is one of the outputs; a touch part's reset or select gets the same test and is let go after its test.
- A panel with no chip select hears every clock edge, so the test of its clock is whole bytes and the clock stays low until the bus has it.
- Confirmed means `stripes` ok and `blue`, `red`, `green`, `white` each answered with their own colour, at `gentle` or `slow` in any mix, this
  boot, on the same pins, controller, size and timing. A colour flag may change in between; a wrong answer takes that picture back.
- `at=firmware` without it, on an RGB map with no `rgb=`, or on an e-paper (its three refreshes a session cannot carry the confirmation)
  answers a `refused` line and a record with `drawn` "none"; no pin moves. A pin that moves by itself while the probe lets go of it is
  another chip's output: `refused` names it, and `drawn` is "failed".
- A refused `at=firmware` is no failure of the board: the service then asks the letter and the corners at `gentle` and reports the board as
  found, not confirmed at full speed.
- The letter and the corners then carry the second look, so no question is added: at `firmware` they also offer `garbled` ("The
  picture is broken up"), which settles `image.garbled`, and the letter has a band of fine stripes under it that switches every data line at every clock (on an 18-bit SPI controller nearly so).
- `garbled` at `firmware` after a yes at `gentle` is a drive or clock finding, never a wrong board: the service keeps both records.
- Dark or `garbled` at `gentle` and at `slow` rules no board out either: the 5 mA may be the reason. It is reported undecided, with both settings.

Each bring-up prints what the pads hold, read back from the chip:
`{"t":"driving","map","at","bus","pclk_hz","pads":{"5":[..],"20":[..]},"untested":[..]}` (mA). The `draw` record repeats `at` and `pclk_hz`.
It carries a record name the page and the service already know: a name they do not (their lists: lumilang-installer `tools/evidence.js`,
private-server `probelines.ts`) reads as another firmware's, and a page in the field then holds back everything after it.

WHY: 5 mA makes a wrong map survivable, and proves nothing about 40 MHz at full strength. HW-8.

### 0.8 Touch tests

`i2cscan ... touch=1` asks for a finger (60 s) and counts INT edges for 500 ms. `findint [1-60 s]` watches pulled-up
inputs under a held finger and names pins that moved. `touchrst` pulses a reset with a GT911 INT strap (INT low
selects 0x5D, high 0x14; 10 ms before the rise, 200 ms after), then scans. `xpt2046` reads pressure, X and Y at rest,
held and released (verdict present, silent, not_pressed, not_released) and may fit four corner taps, each on the cross in its square. What counts as pressed is
`xpt2046_press.h`'s, the panel's own rule (HW-277). The two-minute
measurement on a real panel is the touch line the install page used plus `press=1` (`touch spi cs=G ... press=1`): hands off for 8 s,
then a light and a normal press on each corner and in the middle, 5 s each after 3 s to read. Save the lines and read them with
`panel/test/test_xpt2046_press LOG`, which says how light each press was, whether the rule takes it and which figures would. FT and CST parts
are labelled by address only.

Identification is by the board file's declared part, never by a read in 0x20-0x27 or 0x38-0x3F (0.5): GT911 by `touchrst`
and its id register reading `911`, FT (0x38) and CST (0x15; id bytes unseen on a board) by address, XPT2046 by `xpt2046`.
The bus and pins are the declared touch pins or the ones the server orders.

`touch spi cs=G[,G] [int=G,...] [sck=G mosi=G miso=G] [ctrl=STMPE610]` and `touch i2c sda=G scl=G [ctrl=NAME]` (HW-107) are the necessary test: the staged map up, the four corner
squares one at a time (20 s each), one `{"t":"touch","bus","outcome","cause","cs","hits":[{"id","hit","x","y","raw_x","raw_y"}]}` line. SPI with `ctrl=STMPE610` opens that part through board_io's esp_lcd driver (every chip the probe builds for) and taps as I2C does; otherwise it uses the
XPT2046 that answers at rest on the display's own bus, or with `sck= mosi= miso=` on those three pins under any display bus, and maps its counts through the fit of the four taps (`xpt2046_apply`, the panel's own chain), made in the panel's frame (the map's flips, touch-only keys and `rotm`); a corner over 2.5 mm off what the four share is asked again first (`{"t":"xpt2046","phase":"again"}`, at most two), and a passed line carries the fit as `"tcal"`, the setup line's value (HW-280); I2C opens any family board_io names (GT911, GT1151, CST816, CST328, CHSC6x, FT5x06, AXS15231B, TT21100, ST7123) through `board_io_touch_open_kind`, the code the panel runs, and says `no_driver` for a controller it has no I2C reader for (an unnamed part, XPT2046 and STMPE610, which are SPI). A GT911 is opened at the scan's `addr` (else 0x5D) and, when silent there, at the other of 0x14/0x5D with no reset and no INT; the record's `chip_id` is 911 and `identified` true when its product id reads `911`. A hit is a tap within the mark's reach: at most the
square's half (24 px) plus 6 mm from its centre, the millimetres from the map's `wmm`, else `dmm` over the frame's diagonal, else 150 dpi; a tap
elsewhere is a miss, drawn as a `{"t":"tap","id","hit","x","y","w","h","dx","dy"}` line, and the square stays until a hit or its 20 s are out. Each `hits` entry
gives the last tap's `dx`, `dy` (the tap less the mark's centre) and the `misses` before it, the line the `reach` in px. An XPT2046 is judged by the same distance after its
fit, once four taps are made; the fit absorbs an offset or scale the four taps share, so only a tap's residual from its mark counts there. When no tap hit but exactly one of the eight touch-only flips (`tswap_xy`, `tmirror_x`, `tmirror_y`) puts every tap, misses included, within its mark's reach, the line says `"corrected":{...}` and the test passes (INS-6); the page puts those keys in the setup line. Passed is all four hits or one correction; failed is any other; untestable has a cause (no_driver, map_unready, ctrl_refused, no_answer, other).

NECESSARY where the board has touch: no confirmation without a passed touch test. Passed: the declared part answers and a
held finger moves its signal (`int_edges` above 0, `xpt2046` verdict present, or `touch` outcome passed; with `taps=1` the four-corner fit also
holds). A silent part is failed. An I2C part's coordinates are read by `touch i2c` (HW-123); only the host simulates any family, none has passed on glass.

WHY: a finger changes only a real touch signal. HW-85, HW-87, HW-4, HW-73.

### 0.9 RGB discovery

An RGB map (`bus=rgb`) is driven only after `rgb.go` (once per boot, 120 s; a timeout is a no). It is refused on any die
but the S3 and P4, with a reserved pin, with no resolution, or with less PSRAM than width x height x 2. Timing comes from the
map's `rgb=` or a per-resolution seed (else 55 Hz, clamped 4-20 MHz), one frame buffer. An ST7701 gets its three-wire init first.

WHY: about 20 pins at a pixel clock is the largest commitment the probe makes. HW-31, HW-8.

### 0.10 Pin race

`fingerprint` ranks candidate pins (not dangerous, GPIO 0-48) by one internal pull reversed on the whole group at once.
The probe polls the input banks up to 2048 times with interrupts off, and keeps only the order in which pins flip
(rank 0: never). It runs eight repeats, rising and falling, alternating store order. Ranks only, no times.

WHY: a pull is not a drive and cannot contend; order survives what absolute timing does not. HW-96, HW-34.

### 0.11 Rail and step

`rail [gpio]` drives each candidate (or one pin) weakly, re-reads every other pin under both pulls, releases, re-reads
after 200 ms and reports changed and came-back pins; `rail hold` keeps an enable driven until `rail release`. `step`
does the same for a group of at most eight (hold at least 50 ms, optional control pin and I2C pairs to scan).
Measured drivers are refused, straps are driven like any pin and named in a `caution` record; nothing runs with a panel up or in safe mode.

WHY: which pin is a supply enable is the server's call. HW-79, HW-83.

**The power search before a board is chosen (approved by the owner 2026-12-29).** When the service recognises no board and a bus
reads clamped, the page may run the service's `step` commands to find the pin that powers it. Before the first one it names every
pin the search may drive, says about 5 mA and about a second for each try and that a speaker amplifier or a relay may switch on,
and drives nothing unless the person says yes; a pin that was not named asks again. Only `step` with a 1000 ms hold runs this
way, never `touchrst`, `expander`, `lamp` or `rail hold`. No limit of section 8 changes: the checked drive at about 5 mA, the
refusal of reserved, held and driven pins, and release after the hold are the probe's own. A pin found this way says that the
lines of a pair rose while it was held, which a 5 mA drive back-feeding an unpowered part through its clamp could also do; it is
not proof of a supply switch. Not tried on a board.

### 0.12 Expander step

`expander` asks `expander.go` (120 s), confirms the chip by what it reads, reads the pin twice, refuses one something else
drives, records the switch in NVS, switches one pin for 50-1000 ms (default 200) and puts it back. A switch found
unfinished at the next boot blacklists its pin until `expander clear`; the 64-byte list is not cleared by a power cycle.

WHY: a pin that cuts the board's own power resets it. HW-84, DEC-142.

### 0.13 Console, hello and records

`hello` answers `{"t":"hello","fwk":"probe","fw":<version>,"build":<16 hex of the ELF hash>}` only on request, not at boot. `"touch_own_bus":true` says it takes `sck=`, `mosi=` and `miso=` in `touch spi`; a page or service sends those words only to a probe that says so.
Lines end at LF (CR ignored), at most 95 characters, from UART0 and, where the chip has it, USB-Serial-JTAG. A reply
over 1023 bytes becomes an `err` line. A question is an `ask` line; an answer may be `@seq value`; `!sync` repeats state
and is never an answer. Boot prints silicon, efuse and an I2C sweep, then `state` (about 1.5 s after reset). The
fingerprint record is in FINGERPRINT.md.

WHY: a cut JSON line is unparseable, a stale answer looks like progress. HW-3, HW-34, HW-52.

### 0.14 Open for the owner

1. Should the identity reads of 0.5 that exist today be removed from `i2cscan`, or kept outside the 0x20-0x27 and 0x38-0x3F ranges?
2. `expander` blacklist is called a session list but lives in NVS and survives power cycles; which is meant?
3. `lamp` with no pins and `white=0` asks `lamp.lit` with nothing driven; intended?
4. The `@@` reply framing and the flash layout (factory/ota_1 slots, 983,040 B) are not in the probe sources read here; not described.
5. The `rgb.scan` four-pin phase in sections 6.1-6.2 has no code in the probe today (the server orders steps); those sections are history.

### 0.15 Test results

The probe prints records and judges nothing (SRV-36); the page turns them into one word per test: `passed`; `failed` (answered
wrongly or not at all); `untestable` (no driver, e-paper, a bus the probe does not drive; the probe says `none`);
`skipped` (the owner declined, stopped or answered "I don't know"). A board is confirmed by the probe only when its display
test, and its touch test where it has touch, are `passed`; any other word leaves it unverified. A board without touch has
no touch result. Recorded: the probe lines go to the session, the verdict as the attempt's `verdict` and obs/1
observations (`ok`, `touch.none`, `touch.answering`), `untestable` as `unknown`. The four words are not a field in code (UNSPECIFIED).

WHY: an untested panel must not read as failed or as passed. WEB-34, WEB-24, SRV-29, HW-4.

---

## 1. Why this exists

The normal way to set up one of these panels is to read the marking on the
PCB, find a matching entry in a table, and flash it. Every library does this
at build time — TFT_eSPI, Arduino_GFX, esp-bsp, esp32-smartdisplay, ESPHome.
Only LovyanGFX detects at runtime, and it does so by walking a fixed list of
about 35 fully-specified boards.

Two things break that.

**The marking does not identify the hardware.** Of 17 model codes in our
reference corpus, **7 map to more than one distinct wiring** — decoding the
silkscreen lands you on a family averaging 1.47 wirings. The worst case is
the common one: `ESP32-2432S028` v1/v2 is an ILI9341 with MISO on GPIO12,
while **v3 is an ST7789 with MISO not routed at all**, on identical MOSI,
SCLK, CS and DC, under the same silkscreen.

**The usual fallbacks fail too.** Panel IDs drift between production lots — a
board that read `0x7c` started reading `0x00` and the upstream fix was to
delete the check. ESP32-S3-BOX and BOX-V3 have identical pins *and* identical
panel IDs, separated only by which appears first in a list. And on cheap
boards MISO is frequently unrouted, so there is nothing to read.

When the table is wrong the failure is silent: a white screen, or wrong
colours. That silence is the actual problem this probe attacks.

---

## 2. Why a corpus is necessary

Choosing an ordered 16-pin data bus from the ~30 usable GPIOs on an ESP32-S3:

| | |
|---|---|
| ordered `data[16]` alone | 3.0 × 10²¹ |
| plus WR / RD / DC | 6.6 × 10²⁴ |

That is not slow, it is impossible — at one attempt per millisecond it
exceeds the age of the universe. **Blind search is not on the table**, and any
design that implies otherwise is wrong.

What makes it finite is that real designs cluster. Across 62 parallel boards
in the corpus there are only **30 distinct data-pin sets** and **35 distinct
orders**, and only **3 sets appear in more than one order** — so knowing which
pins are the bus very nearly determines what order they are in.

The problem also decomposes, and each part is a different kind of problem:

| what | blind | how it is actually solved |
|---|---|---|
| the **set** of data pins | 1.5 × 10⁸ | ranked by measurement, decided by the panel |
| **WR / DC / RD / CS** | 93,024 | small enough to try; wrong DC means no init |
| data **order** | 2 × 10¹³ | 16 single-bit writes, not a search |

Order genuinely varies — only 5 of 62 boards have a sorted `data[]`, and the
median board has 12 contiguous runs, i.e. heavily scrambled. But you never
search for it. Write a pixel with one bit set and see which channel lights.

There is also a useful hierarchy of "working", which decides how many
questions a person has to answer:

- **Lights up** — needs the correct pin *set* plus WR and DC. Order is
  irrelevant; you get a picture in scrambled colours.
- **Recognisable** — needs the three channel groups right. About three
  questions.
- **Correct** — needs full order within each channel. Getting this wrong
  gives wrong shades of the right colour: cosmetic, not broken.

---

## 3. The elimination ladder

Rules are sorted by how much they are trusted, and the distinction matters
more than the list.

### 3.1 Hard exclusions — a candidate needing one of these is impossible

| what | pins | why |
|---|---|---|
| SPI flash / PSRAM | 6–11 (classic), 26–37 (S2/S3) | code executes from here; drive one and the CPU starves |
| console UART | 1/3, 43/44 | losing the console is the one failure that cannot report itself |
| not bonded out | 20, 24, 28–31, 22–25, >48 | not pins |
| **package flash** | **16, 17 on D2WD and PICO-D4** | see §3.2 |
| a **live I²C bus** | whichever answered | a device is on those pins; no panel signal shares them |
| `held_low` **data** lines only | measured | a data line must swing. CS and RST are legitimately strapped low — this project's 3.5" board ties CS to GND through a zero-ohm link — so they are *not* covered by this rule |

### 3.2 The elimination only an efuse can make

On a **D2WD** or **PICO-D4** the flash is inside the package and reaches it
through **GPIO 16 and 17** — ESP-IDF says so in `soc/spi_pins.h`, under the
comment *"For D2WD and PICO-D4 chip"*, `CS=16 MISO=17`. On a D0WD those two
are ordinary GPIOs that boards use freely.

This is worth calling out because **it is the only rule that no measurement
could find**. The pads are inside the package, so they read exactly like a
free pin: nothing holds them, the ADC sees nothing unusual, and driving them
looks entirely safe right up until the chip stops executing.

`pkg_ver` is reported on every chip regardless. It costs one efuse read and is
the strongest single discriminator available — LovyanGFX uses it to choose
which candidate list to walk at all, since a PICO-D4 board can never be a
WROVER board.

**What efuses cannot do:** free the S3's 33–37. Those serve octal flash or
PSRAM, and a bare chip with discrete parts records nothing — this project's
3.5" board reads `flash_cap: "none"` while running from 16 MB of external GD
flash. **Efuse describes the package, not the module.** It can confirm a
reservation; it can never lift one. Five conservatively-reserved pins are
cheaper than one board that stops booting.

### 3.3 Cautions — named, not excluded (except native USB, which is blocked)

Refusing to drive a strapping pin would refuse real designs: this project's
7" board drives the **pixel clock from GPIO0**, the BOOT strap. So straps
(GPIO 0/45/46 on S3; 0/2/5/12/15 on classic) are reported with their
consequence rather than blocked, by every primitive: `step`, `rail`, `touchrst`, `xpt2046`
and `lamp` drive them (DEC-159, DEC-161). **The caution belongs in the report, not in
the gate** — for straps. Each driven strap is named in a `caution` record before it moves, listed as
`straps` in the record that begins the drive and released with the rest; the probe resets the chip only
after `rail hold` is released, so no strap is held across a reset. Flash, PSRAM, console and native USB stay refused.

Native USB D-/D+ (GPIO 19/20 on S2/S3) is the one exception, and it is a real
exception, not a relaxation of the rule above: `CONFIG_ESP_CONSOLE_SECONDARY_
USB_SERIAL_JTAG=y` is baked into every S2/S3 probe build, so this link is
live on every board this firmware runs on, and on a board with no separate
UART bridge (NM-EPD-420, TRMNL-OG-75 — USB-C wired straight to these two
pins) it is the operator's *only* channel. Driving either pin during
discovery drops that link out from under whoever is running the probe —
found live, on NM-EPD-420, as a self-inflicted, deterministic USB dropout on
every reset. A board-file lookup cannot gate this: the probe cannot know
which board it is on until it has already been running, and on first contact
with an unidentified board the file naming it does not exist yet — that is
the whole reason probe exists. So `pl_pin_reserved()` blocks 19/20 outright
on S2/S3, unconditionally, the same conservative-when-uncertain call already
made for 33-37 (octal PSRAM/flash) two paragraphs up. This costs the 7"
board's GT911-on-19/20 touch auto-identification (`dis08070h.yml`, currently
INERT, not live in the active corpus) — a human can still record that pin
map by hand, same as any other unconfirmed lead, per §3.4 below.

Blocking the pins was only half of what a board like NM-EPD-420 needed:
`console.c` read operator input from real UART0 alone (`uart_read_bytes
(UART_NUM_0, ...)`), never from `usb_serial_jtag` - so a board with no
UART bridge could see the probe's output over its one cable but never
send it anything back, not even `!sync`. `console.c` now runs a second
reader task on `usb_serial_jtag_read_bytes()` alongside the UART0 one,
both feeding the same command queue. That also makes the 19/20
reservation liftable for real, not just in theory: the first line ever
read off UART0 this boot (`looks_typed()` - printable characters only,
so noise on a floating, unconnected UART0 pin cannot pass for one) is
hard, current-session proof a UART bridge genuinely exists, and
`pl_native_usb_relaxed()` (`logic.h`) lets `probe_pin_is_dangerous()`
stop refusing 19/20 for the rest of that session from that point on.
Input over native USB instead proves the opposite and changes nothing -
the chip-wide default holds. Real UART0 evidence never expires mid-
session and is never presumed before it is observed: every reset starts
back at reserved, because nothing survives a reset to say otherwise.

GPIO 43/44 (UART0 on an S2/S3) are the mirror case (HW-116): `pl_pin_reserved()` keeps them, and `probe_pin_is_dangerous()` frees them once console input
has come over native USB and none over UART0 (`pl_console_uart_pin_free()`). That is no proof that no bridge is on them: a bridge's output on 44 fails the
5 mA read-back (`contention`, struck off for the run), one behind a series resistor reads as a held pin; a later line on UART0 reserves them again, and a
release still lets go (UART0 is not routed back to them: a bridge user resets the board). A pin the probe measured is class F, L or H in the record, a reserved one `R`; unverified on glass.

**What is proven here and what is not.** `pl_native_usb_relaxed()`'s
decision logic is host-tested (`test_logic.c`); the driver install and
both reader tasks build clean for the targets with USB-Serial-JTAG. Neither of those
proves the read side works on real silicon - QEMU boots the probe on the
S3 and C3 (`qemu_fp.py`) but emulates no USB-Serial-JTAG,
so whether `usb_serial_jtag_driver_install()` coexists cleanly with the
existing secondary-console output path, and whether an operator's
keystrokes actually arrive, is unverified until it runs on a real
NM-EPD-420 or TRMNL-OG-75.

### 3.4 A finger is an instrument

Any pin whose level changes while the panel is held is wired to the touch
subsystem, and therefore is not a display pin. That makes touch an
*elimination*, not only an identification — and a free one, because the
operator is already present.

The limits matter more than the trick:

- A capacitive panel behind its own controller moves only its INT line, so at
  best this claims one pin.
- **If INT is not routed, nothing moves, and that is not a failure.** This
  project's 3.5" board reaches GPIO0 only through a resistor that is not
  populated.
- A **resistive** panel wired straight to GPIOs is the rich case: touching it
  shorts two layers through 300–500 Ω of sheet resistance, detectable between
  pins with no controller involved. That is what MCUFRIEND's
  `diagnose_Touchpins` does, and it is the only other real pin discovery on a
  display board found anywhere. Not implemented here — it needs a
  drive-one-read-the-rest sweep, a different shape from the passive watch.

### 3.5 The silkscreen — and why only half of it eliminates

A person can read the board. The markings split into two kinds and the
distinction decides what may be done with each.

**Names — `UART0`, `I2C`, `SPK`, `TF`, `BAT`.** These identify a *peripheral*.
They establish that something is there, and therefore that some pins are
legitimately loaded — but not which pins. So a name adjusts what loading
*means* and excludes nothing. Treating "this board has an SD slot" as
grounds to exclude four pins would be inventing the four.

**Numbers — `IO40`, `IO19` printed beside a header.** These are the board
stating that a specific pin is broken out for a user, and **a panel's data bus
is not routed to a user header**. That is a certain match, so it eliminates.

The rule generalises: eliminate on what the board *states*, score on what it
*implies*.

### 3.6 Scored — evidence, never proof

Everything else is a ranking input. See §4.

---

## 4. What a measurement actually proves

Each pin is read twice — once against an internal pull-up, once against an
internal pull-down — plus the ADC where the chip has one on that pin.

| result | meaning |
|---|---|
| `free` | followed the internal pull both ways; nothing external holds it |
| `held_high` | external pull-up, or driven high |
| `held_low` | grounded, or driven low |
| `analog` | sits at mid-rail; a divider, which reads as a clean logic level and is not one |
| `reserved` | §3.1 |
| `busy` | a panel is being driven; measuring would corrupt it |

**Why two readings and not one.** A 10 kΩ bus pull-up measured against our
~45 kΩ internal pull-down sits near 2700 mV. A resistor divider measures
2683 mV. Those genuinely overlap and no single reading separates them. Two do:
a line held up by a pull-up returns to the rail when we also pull up, and
something tied to *both* rails cannot.

**Why the ADC matters.** A divider parks a pin at mid-rail, which reads as a
perfectly clean logic level. This is not hypothetical — it is the cause of the
false-ACK story in §5. The only prior art found for this technique in an
embedded board-ID context is PX4 on STM32; no ESP32 project surveyed does it.

**What loading does not prove.** A panel's data inputs are high-impedance, so
a wired data pin need not look any different from a floating one. On the
boards measured so far it does — on the 3.5" board GPIO 13, 14, 15 and 16 are
all real data lines and all read loaded — so loading is **scored as evidence
and never treated as proof**.

**Limits.** The S3's ADC covers GPIO 1–20 only; pins outside that range return
no voltage and fall back to the digital result. Readings are uncalibrated and
saturate near 3100 mV, so any pull-up stronger than about 2 kΩ is
indistinguishable from a driven pin.

### 4.1 `decay` — timing a pin, and the controls a run needs

`decay` times every usable pin charging through an internal pull and then
decaying through none. It collects and interprets nothing;
`python3 probe/test/pin_decay_replay.py <transcript>` is the analysis.

    decay [cap_us] [trials] [pin=N] [order=up|down] [pullcap=US]

The two positional arguments are unchanged — `decay 5` still means a 5 µs
floating ceiling. Everything after them is `key=value`, which can never be
mistaken for a positional integer and appears by name in the `begin` header,
so a pasted transcript says what it was run with.

| control | default | what it is for |
|---|---|---|
| `cap_us` | 20000 | the floating ceiling. Leakage spans orders of magnitude and doubles per 10 °C, so a board whose pins all time out wants a larger one |
| `trials` | 3 | repeats per pin, 1–9 |
| `pin=N` | every pin | one pin, so "one pin after a fresh reset, repeated" is one line. 0–48 |
| `order=up\|down` | `up` | sweep 48→0 instead of 0→48 |
| `pullcap=US` | 1000 | the pulled ceiling, 1–1000000. A pin near it reads `no_cross` and becomes indistinguishable from one an external pull holds |

A value that is not a number in range is refused, with the offending token
named — a control that silently does nothing is a run whose conditions are
not what the operator thinks.

Each ceiling is then clamped to a quarter of the watchdog its own phase can
reach, because a phase polls without yielding. A floating phase runs with the
scheduler up and starves the idle task, so the **task** watchdog bounds it —
5 s here, so 1.25 s. A pulled phase runs with interrupts off, where the idle
task never gets the chance and the **interrupt** watchdog fires first — 300 ms
without PSRAM and 800 ms with it, so 75 ms or 200 ms. Both come from the
build's own config, and the `begin` header states the ceilings the run
actually used.

A pulled phase parks the pin under the opposite pull, reads the pad's pull
register once, and starts with one store that clears that pull bit and sets
the other; the input is then polled from IRAM (a dedicated-GPIO input on the
S3, C3 and P4, `GPIO_IN` on the classic ESP32). Until 2026-10-14 the phase
began with a whole `gpio_config()`, 3300-5100 cycles that every pin's reading
contained. The `begin` header states `input` and `poll_cyc`, the cycles 64
polls take with nothing flipped (HW-12).

**Why `order` exists.** The sweep runs in pin order, so pin number and
measurement position are the same axis and a result that follows one cannot
be told from a result that follows the other. Reversing the order separates
them in a single run, and every record carries `seq`, its own 0-based place
in this sweep, so the question can also be asked of a transcript already
taken. The pin capacitance study (HW-12) has the two confounds
this is aimed at.

**The outcome codes, which are measurements and not missing values.** Which
column a code lands in is what keeps "never rose" and "never fell" apart, so
they are never collapsed.

| code | meaning |
|---|---|
| −1 `no_cross` | still at the starting level when this line's ceiling expired. An observation: an external 4.7–10 kΩ pull parks a pin short of the threshold, which is a louder signal than any capacitance here |
| −2 `no_start` | the pull could not bring it to the starting level — compare `idle` |
| −3 `declined` | a reserved pin or a live panel |
| −4 | retired 2026-09-19; transcripts taken before that date carry it for a float column that bounced |

`unparked` counts the pins `probe_pin_is_dangerous()` refuses — flash, PSRAM,
the console. They keep switching throughout, so isolation covers the pins this
firmware may touch and not the whole package. `panel_driven` only says *this
firmware* is not driving a panel; whether the panel's own supply rail is up
cannot be read here, which is why both float directions are measured.

**The `mv` columns are secondary, and their blind spot matters.** A powered
display input is high-impedance with no DC path, so a static reading there
returns whatever the internal pull set and says nothing about it. What `mv`
does see is a resistive attachment — an I²C pull-up, a button, an LED string —
and a connected-but-*unpowered* input, whose clamp diode into a dead rail
conducts above ~0.6 V and pins the pin near 0.6 V against the pull-up where an
unconnected pin sits near 3.3 V. **No `mv` anomaly is therefore not evidence a
pin is unconnected.** The timing columns are primary and the only ones that
reach a powered high-impedance input. `adc_pull_held` 1 means an internal pull
survives into a conversion on this part and the `mv` columns are a real
divider; 0 or −1 means they are a floating pad. A `mv` of −1 is a reading
that was not taken: no ADC on the pin, the converter unavailable, or a
conversion that came back above any supply the part can run on. The last is
said once per unit per sweep as a `charac_adc` record with `"reading":"unavailable"`,
and no class rests on it.

**`temp_dc`** is die temperature in tenths of a degree at `begin` and at
`done`, −32768 where the part has no sensor (the classic ESP32). A floating
time is C/I and pad leakage roughly doubles per 10 °C, so without it two runs
of one board cannot be told from two different boards.

**What a float column is.** The first crossing, whatever happened after it. A
slow analog ramp through an input buffer with no hysteresis bounces, so an
edge count is a property of the threshold rather than of the net; `edges` and
`at` travel with the reading and are what separate a driven pin from a
high-impedance one picking up EMI. `unstable` is now the spread of
first-crossing times across repeats, reported as `float_spread_pct` — which is
−1, never a percentage, when no two repeats were comparable.

---

## 5. Why an ACK is not evidence

The most instructive failure in this project's history, kept here because the
reasoning generalises.

The 3.5" board reported an FT6236 at `0x38` on SDA 17 / SCL 18. It is not
there. **GPIO18 is the panel's WR strobe and GPIO17 is a battery-sense
divider** (100 kΩ/100 kΩ to BAT+), and the real touch bus is 38/39, which was
not even in the candidate list at the time.

It was convincing because three coincidences lined up: the part answers at
address `0x38` and its real SDA pin is GPIO**38**; the divider holds SDA near
mid-rail, which the master reads as a low, i.e. an ACK; and it did so
*repeatably*, so asking twice did not reject it. At one point that single
non-existent device answered to **eight of nine addresses**.

Five rules came out of it, and they are independent on purpose — each caught a
case the others missed:

1. **The lines must idle like a bus.** An idle I²C line reads `free` (no
   external pull-up) or `held_high` (the usual 4.7 kΩ). A line reading
   `analog` is not a bus and is not scanned. *This kills the case at the
   cause.*
2. **A bus that times out is not a bus.** An empty bus NACKs quietly and
   quickly; timeouts mean the lines are wedged. Every hit on such a bus is
   discarded.
3. **Sparsity.** A panel carries a touch controller and perhaps an RTC, never
   most of a lookup table. More than two answers discards the whole bus. *This
   was necessary because the eight-address case produced no timeouts at all,
   so rule 2 was blind to it.*
4. **Ask twice.** A real device answers every time. (Insufficient alone — the
   divider also answered every time — but it does catch transient hits.)
5. **Unstick before concluding empty.** A device interrupted mid-byte holds
   SDA low until it sees enough clocks to finish, which is indistinguishable
   from an empty bus. Nine clocks and a STOP, then re-measure. *Our own
   previous run is a likely cause, since the probe restarts buses constantly.*

The general lesson, which applies well beyond I²C: **a failure that looks
exactly like a correct negative result is the dangerous kind.** Rules 2, 3 and
5 all exist because one of those was being reported as fact.

### Confirming by touch

Even after all five, an ACK only says a line answered. What a stuck line
cannot do is **change when a finger lands**. So `findtouch` reads each
candidate untouched, asks for a finger, samples for four seconds, and keeps
only the ones whose data moved.

That is the same argument as the renderer's post-render report: do not believe
a thing answered — check that it answered *differently* when the world
differed.

---

## 6. The panel, and why a person is the instrument

The display bus is write-only in the direction that matters. ESP-IDF's i80
driver implements no `rx_param` at all, and its SPI one has no dummy-bit
support, so it cannot read an ID from any controller that needs one.
`LCD_CMD_RDDID` is defined in IDF and has **zero call sites anywhere**.
Nothing in IDF ever reads a panel's identity.

So "did it work" is a question only someone looking at the glass can answer.
That is the one place this probe is entitled to ask, and the questions are
shaped so a **wrong answer is a diagnosis rather than a failure**:

| answer to "the panel was filled red" | what it names |
|---|---|
| red | pin map, bus width and colour order all correct |
| blue | red and blue swapped (a BGR panel) **or** the two bytes swapped — `0xF800` byte-swapped is `0x00F8`, a 77% blue rather than a dark one, so the shade cannot separate them. A green fill does: BGR leaves it green, a byte swap turns `0x07E0` into `0xE007`, a red |
| white | ambiguous — see below |
| dark | backlight pin or init sequence; the bus reported no errors, so *not* the data pins |
| garbled | pixels are arriving, so the pin map is close — suspect bus width, pclk or WR polarity |

**White is ambiguous** and must not be diagnosed. It means both "every data
line is high" and "no pixel data arrived", and a solid fill cannot separate
them. Four vertical bars can, because they only appear if pixels land where
they were addressed. Still white after bars means command writes land and
pixel writes do not.

### The answer has to be in the answer space

A ranking is only an answer when the set being ranked contains the right one.
That sounds obvious and it is the failure that cost the most: on the 7" board
the probe ranked six SPI candidates, drove all six, and reported a 240×240 SPI
panel — on an 800×480 **RGB** board that had matched **its own board file** in
stage 3. Every step was locally reasonable. The right answer was never in the
list, and nothing said so.

Two things follow, and they are different in kind.

**A matched board file is a fact, not a candidate.** `pins_known: true` means
somebody read the schematic and wrote down the map, the panel size and the bus.
Putting that into the same ranking as 154 harvested maps, where it can lose to
six of them on a loading score, is giving the ranking an input it should never
have been given. So a matched file is tried **first**, whatever it scores; maps
that contradict it on bus or on panel size are not offered at all; and no
verdict may disagree with it. Sizes compare unordered — 480×320 and 320×480 are
the same glass addressed two ways.

**A bus this build cannot drive is a result.** A board on a bus with no driver
looks exactly like every SPI and i80 map failing, because that is what it is.
Saying *"this is an RGB panel and this chip cannot drive one"* is a shorter path
to a working display than six wrong SPI maps, and it names the gap instead of
hiding it.

The refusal is only ever made on **exact** evidence: a board file this run
matched, or a shortlist that came out empty while a complete off-bus map fits.
It is deliberately not made by comparing scores, and §11 says why.

**And the gap it named got closed, on the silicon that has the hardware.** RGB
is 16.8% of the 393 boards of `boards/board-data.json` (2026-10-18); §6.1 is
how it is driven. What the probe still refuses is QSPI, MIPI-DSI and I²C
(16.7%, though the panel image drives QSPI and MIPI-DSI), and RGB on a classic ESP32 — where the refusal is now a statement
about the die rather than about the image. `SOC_LCD_RGB_SUPPORTED` is defined
in `soc/esp32s3/soc_caps.h` and is not defined for the classic part, which has
no LCD_CAM peripheral at all. So the same source answers differently on two
chips because the two chips differ, and the refusal that survives is the true
one: *"this die has nothing to clock sixteen colour lines out of."*

## 6.1 RGB: driving a shift register instead of a controller

Everything else in §6 is about a controller. You send it commands, it remembers
a window and a pixel format, and it refreshes its own glass from its own
memory. An RGB panel is none of that. It is a **shift register with a row
driver**, and everything a controller would have remembered — where a line
starts, how wide it is, when the frame restarts — is restated by the host on
every pixel, out of a frame buffer in PSRAM, forever.

That single fact reshapes the whole search, in three ways.

**There is no init sequence, so a negative result means one less thing.** §6's
worst defect was one init table for 48 controllers, which made "nothing
appeared" ambiguous between a wrong map and a wrong sequence. Here there is no
sequence at all: `esp_lcd_new_rgb_panel` returning `ESP_OK` means the
peripheral accepted the pins, and if the pins are right something appears.

**Almost every error is visible rather than silent**, and the hierarchy is
sharp enough to search along:

| what is wrong | what the operator sees |
|---|---|
| **pclk on the wrong pin** | **nothing at all** — no clock, nothing shifted |
| **DE on the wrong pin** | **usually nothing** |
| sync polarity | a picture, rolling |
| porches | a picture, shifted, or wrapped with a seam |
| h/v active size | a picture, torn or slanted |
| pclk frequency | a picture, flickering or stretched |
| data line order | a picture, in the wrong colours |
| **the resolution** | **a lit or white screen with a band scrolling through it** — measured, see §6.2 |

So pclk and DE are the whole game and everything below them degrades into
something a person can describe. Two things follow.

*The question has to have those descriptions in it.* `discover.saw` offers
bars / colours / flash / nothing, and none of those is "it rolls", "it is
shifted" or "it is torn" — which on this bus are the answers carrying the most
information. Rule 2 of §6's questionnaire says what happens then: the honest
answer is not on the list, so it is answered anyway and answered wrongly. RGB
trials therefore ask `rgb.saw`, whose fourteen options **are** the table
above plus two relative ones — "worse than what I just saw" and "better, but
still not right" — and each answer maps to a correction that rebuilds the
bus. Wrong colours are corrected from the order of the sixteen lines — and
nothing is stored as the board's colour order until the bit-stripes
(`refine.stripes`) agree with it, because four solid bars pass two lines
swapped inside a channel, a reversed channel and a "fix" that reorders
fourteen lines. A stripe answer names the next correction (a group reversed,
the groups exchanged, a map on file sharing the bus); if none agrees, the
order that drew is kept with the fault named, not confirmed. A confirmed "worse" answer is the one exception to "each
answer maps to a correction": it reverts the correction just applied instead
of applying a new one (HW-22) — real bring-up evidence forced this in, after
two sessions of the same firmware on the same board gave two different
failure shapes and the ladder had no way to notice either one was a
regression. `rgb.saw` also asks the same question twice before trusting an
answer that would trigger a correction, for the same reason.

*"Nothing at all" is worth spending another attempt on*, because it is the
signature of one thing. The measured case: two boards in one family differ in
**exactly one pin** — pclk 42 against pclk 0 — with DE, both syncs, the
backlight and all sixteen colour lines identical and in the same order. Rank
either first and the other is a black screen. So a "nothing" answer retries the
same map with the pixel clock moved, drawn from the pins the corpus has ever
used as one, minus the pins that map already uses. On that 800×480 wiring the
map's own colour bus occupies 21, 7, 9, 47, 1, 14 and 45 — most of the
corpus's pclk column — and its syncs take 39, 40 and 41, so **exactly one
alternative survives, and it is GPIO 0.** The elimination does the work; the
search is one extra question.

DE is the other silent failure and is deliberately *not* retried: the corpus's
DE column is far more concentrated than its pclk column, and a second retried
pin multiplies the questions rather than adding to them.

**Timing is generated, never looked up.** Only 2 of the 42 RGB entries in the
corpus say anything about timing at all, and both say it in prose. So the
starting numbers are per *resolution* — the thing timing actually depends on —
seeded from the configuration the projects shipping that size converged on, and
computed from minimal blanking and a 55 Hz clock for a size with no row. A
board-keyed table would be a lookup wearing a mechanism's clothes, and it would
be empty for every one of the 21 distinct wirings. What a seed has to be is
close enough that a picture appears; the operator's description is what
corrects it.

Two consequences are cheap to state and easy to get wrong:

- **A map with no resolution cannot be driven at all.** There is no controller
  to ask how big the glass is, so the resolution *is* the driver. Several
  corpus entries record none, and those are skipped with that as the reason.
- **The pixel clock is bounded by PSRAM, not by the panel.** The frame buffer
  is in PSRAM and the DMA reads it there; past about 20 MHz the line runs dry
  and the picture tears in a way indistinguishable from a timing fault — which
  would make the operator's description mean the wrong thing, and their
  description is the only instrument on this bus. So the seed is clamped, and
  a 1024×600 panel refreshes slowly rather than not at all.

**And it is the riskiest thing the probe does** — which is why §6.2 puts
four pins in front of it, and why most maps never reach this paragraph.
The backlight search drives
one pin, or eight at the weakest strength, while one question is open. An RGB
trial holds around **twenty push-pull outputs at a megahertz clock** for as long
as the panel is up, on hardware nobody has identified, and the entire premise
is that the map might be wrong. So it carries its own consent (`rgb.go`) on top
of `discover.go`, announces every pin and the clock before asking, and adds one
exclusion the other buses do not need: **a pin measurement caught something
*driving* is refused outright**, because loading only ever ranks on SPI and i80
but here it would be twenty outputs against one. GPIO0 is a strapping pin and
turns up legitimately as a pixel clock; driving a strap on a running chip is
safe — it is latched at reset and nothing reads it afterwards — and what is
never done is trusting it as an input.

One frame buffer, not two. 800×480×16bpp is 750 kB and an 8 MB part would hold
two, so the reason is not memory: the probe draws its test patterns in
horizontal strips, and with two buffers each strip would land in whichever is
the back one and be swapped in, so a pattern written as 24 strips would arrive
as 24 half-frames and the operator would be asked to describe a picture that
never existed whole. Tearing is what double buffering is for, and nothing here
moves.

## 6.2 The four pins first, the sixteen after

§6.1 leaves the RGB path with one shape of test: bring twenty pins up at a
pixel clock and ask what is on the glass. That test answers two unrelated
questions at once — *is this panel scanning* and *are these the right sixteen
colour lines* — and it answers them at the cost of the largest commitment this
probe makes.

They separate cleanly, because the panel separates them. **A panel scans on
pclk, DE, hsync and vsync, and on nothing else.** The sixteen decide what
appears once it is scanning; they cannot make it scan and they cannot stop it.
So:

1. **Drive the four.** Ask whether *anything at all* changed on the glass. A
   yes proves all four at once, because a clock or a DE on the wrong pin shows
   nothing.
2. **Then the sixteen**, with the panel scanning — which is the case §6.1's
   stripe pattern was built for, and it reads all sixteen off in one draw.

The second half was never the hard part. Sixteen ordered lines are 16! and it
collapses to one question the moment pixels land. The first half is what was
being paid for with a twenty-pin trial per attempt.

**What the corpus says, measured.** All 42 RGB boards record all four control
pins, and they make only **16 distinct `(pclk, de, hsync, vsync)` tuples**;
four cover **30 of the 42**. The top two differ only in DE and VSYNC being
swapped, which is why the sweep order breaks ties towards tuples that share
pins with the ones already tried — an unpublished board is likelier to be a
variant of a published one than a wholly new wiring.

And the tuple very nearly hands over the colour bus too. **Fourteen of the
fifteen tuples that have a colour bus have a data *set* of exactly sixteen
pins** across every board that names them — 34 of the 39 complete entries. What
varies within a tuple is the *order*. So a hit leaves an order, not a search.

### The first RGB panel this ever drove

Written down before the design below, because the design was reasoned and this
was measured, and where they disagree the glass wins.

An ESP32-S3 with 8 MB octal PSRAM, GT911 touch at `0x5D` on SDA 19 / SCL 20,
backlight found at **GPIO 2, active high**, in the `driven` tier. The corpus
matched the ESP32-4827S043C / ESP32-8048S070C family and ranked
`esp32_4827s043` third: `de=40 vsync=41 hsync=39 pclk=42`, 480×272 at 9 MHz.
What happened:

| what was driven | what the operator saw |
|---|---|
| pclk 42, as the map declares | **nothing at all** |
| pclk 0, from the retry ladder | **lit, blank** |
| pclk 0, DE idle level flipped | white, with a black/white band scrolling top to bottom, repeating |

**Four things it settles.**

**The pixel-clock retry is real and it was necessary.** Nothing appeared until
the clock moved off the pin the corpus names. §6.1 argued for that retry from
two boards differing in one pin; this is that case on a bench. Our own
measured `dis08070h` file said pclk 0 all along, and the harvested corpus entry
for the same board says 42 — which is the corpus being wrong about a real board,
exactly the thing the retry exists for.

**A scanning panel with wrong timing visibly changes the glass**, and it does
so loudly. This is the assumption the four-pin phase rests on and it now has
evidence rather than an argument. Note which way the evidence points: the
ambiguous *black* screen this design was most afraid of did **not** happen —
wrong geometry read as white with a moving band. Two caveats keep it from being
proof: the sixteen colour lines were **driven** in this run and the four-pin
phase only **pulls** them, and this is one panel.

**The resolution was wrong, and that is a fault with its own signature.** 480×272
timing into an 800×480 panel. A band scrolling vertically through a lit field is
sync present and frame geometry wrong — geometry before polarity. So the ladder
for that answer starts with the resolution, and the corpus is what orders the
alternatives: 800×480 is 20 of its 39 complete RGB maps, 480×480 another 13.

**DE and VSYNC are probably exchanged on this board.** The corpus entry says
de 40 / vsync 41; the file derived from its schematic says de 41 / vsync 40.
That matters twice. It is now a rung of the band ladder — a change to the *pin
map*, which is why it cannot be a timing correction. And it is deliberately
**not** a rung of the four-pin phase: with those two exchanged a panel still
scans, because both pins carry a real signal, so the scan test cannot separate
them and asking would spend a question for nothing. It belongs where a picture
can be judged.

**And it found a defect that had nothing to do with RGB.** The `boardfile` line
— the one that gets pasted into `boards/` and carried to the flasher — was built
from the candidate as *ranked*, not as *driven*. A run that drew with the clock
on GPIO 0 would have handed over a file saying GPIO 42, and the next person to
flash it gets a black screen with no clue why. Every path that corrects a map
while driving it now reports the corrected one, and says so where the two
differ.

**The answer that did not exist.** The operator's words were: *"I can see a
rolling update once. The screen is white but a black/white thing scrolls from
top to bottom after every answer. I can't select anything that would represent
it."* Nothing in the twelve-option vocabulary fitted — `blank` says lit and
nothing on it, `rolling` says a picture that rolls and there was no picture — so
the run stalled. That is §6's rule 2 happening on hardware rather than in a
comment, and the fix is `band`: *"Lit or white, with a band scrolling through
it."*

### How you scan with four pins

`esp_lcd_new_rgb_panel` takes sixteen `data_gpio_nums`, and the question was
whether it will accept `-1` for them or whether the four signals have to be
generated by hand.

**It accepts them, and the acceptance is structural rather than incidental.**
`lcd_rgb_panel_configure_gpio` guards every data line with `if (… >= 0)` before
it calls `gpio_func_sel` and routes the signal to a pad, exactly as it guards
DE, PCLK and DISP — the same pattern the API documents for "set to -1 if it's
not used". Nothing earlier validates them: the argument checks cover
`data_width`, the frame-buffer flags and the buffer count, and never the pin
numbers. So a data line of `-1` is simply never connected to a pad.

That decides it, and the reason to prefer it over a hand-written sync generator
is not effort. **It is the same object.** Same `esp_lcd_new_rgb_panel`, same
timing struct, same single frame buffer in the same PSRAM, same DMA reading it
at the same rate — the only difference is which pads sixteen output signals
reach. A control set proved this way is proved for the trial that follows it,
because nothing about the peripheral's configuration differs between them. A
sync generator would have had to get hsync's phase against pclk right by hand,
and a pass would then have proved something about the generator rather than
about the driver that runs next.

The cheaper variants were available and were not taken for the same reason: a
`no_fb` bounce-buffer bring-up would save 750 kB and change what the pixel
clock is bounded by, and §6.1 is explicit that the clock here is bounded by
PSRAM rather than by the panel.

### Making "scanning" different from "dead" — the trap

The obvious version of this test does not work, and it fails in the direction
that produces a confident wrong answer.

**Floating data lines need not produce visible noise.** Sixteen undriven CMOS
inputs may settle at a stable low, which paints a uniformly black screen —
indistinguishable from a panel that never scanned, which is the exact question
being asked. A working control set would read as a failure.

The suggested fix — internal pull-ups on the sixteen, shifting all-ones in for
a white screen — is safe (73 µA, no output driver) and is still not enough,
because it fails the other way: **a panel with no signal at all commonly shows
a bright white screen.** That is the classic no-signal failure, and it is
already written down in §6 as the reason white is ambiguous. A static all-ones
test would call a dead panel alive.

So the answer is not a level. It is a **change**, and a change of a specific
kind:

> One byte of the bus is pulled **up** while the other is pulled **down**, and
> they swap about twice a second.

Three properties, each closing one hole:

- **It is a change question**, which §6's rule 4 already prefers to a state
  question. A panel that is not scanning cannot change what is on it: nothing
  is clocking anything into it, so whatever was there stays there. Black stays
  black and white stays white.
- **The split is at the byte, so the answer is a hue.** In RGB565 the low byte
  is all five blue bits plus the bottom three green, and the high byte is the
  top three green plus all five red — so the two phases are `0x00FF` and
  `0xFF00`, a saturated blue against a yellow. **A backlight can change how
  bright a screen is; it cannot change what colour it is.** That is what stops
  the answer being about the lamp, which is the failure §6 rule 1 is named
  after.
- **A pull cannot short anything.** It is an input with a ~45 kΩ resistor to a
  rail. §8's rule about never driving a pin something else is driving does not
  even engage, because nothing is driven.

The question is `rgb.scan` and it offers six answers: *two different colours
alternating*, *alternating lighter and darker*, *noise or bands, moving*,
*nothing — the screen is as it was*, *show me again*, *stop*. The first three
all prove the four pins and they are not the same observation — the second is
what a bus whose halves happen to balance looks like, the third is the panel
clocking something the pulls are losing to — and listing them separately is
§6's rule 2: the honest answer has to be on the list or it gets answered
anyway, and answered wrongly.

**The residual risk, stated.** A panel whose colour inputs are held by
something stiffer than 45 kΩ defeats the pulls in both directions and answers
"nothing" while scanning. That is a false negative, and it is the failure worth
having: a false negative costs the phase, while a false positive would spend
the operator's attention on a lie. It is also the one thing here that no
offline test can settle.

### What it costs, and what it inherits

**The backlight must already be proved.** "Is anything on the glass" asked
about an unlit panel is a statement about the lamp, and this bus cannot tell
the difference. The run's proved verdict is inherited the same way every other
bring-up inherits it, so the lamp is held on and its pin is excluded from the
pulls. Where there is **no** verdict yet the phase stands aside and says so,
and the full trial runs instead — that path carries the two lamp answers and
can send the run back to find one, after which every later map gets the phase.
So "no verdict" costs the phase, never a wrong answer.

**A known board costs one question.** The candidate's own control tuple is
tried first, whatever it scores, for the same reason a matched board file is:
it is the specific claim being tested and everything else is a prior.

**An unknown board costs at most fourteen** — the corpus's sixteen tuples less
the one with no colour bus and the one whose syncs are the console UART. Swept
over the corpus: 14 at worst, 5.8 on average, and 10 of 20 inside four
questions.

**And the pixel-clock ladder got cheaper rather than longer.** §6.1's retry —
"nothing at all" means the clock is on the wrong pin, so move it — used to cost
a full twenty-pin trial per alternative. It is now a four-pin question per
alternative, and the twenty-pin trial runs once, on whichever control set
scanned. Across the corpus that is 4 pins held instead of 20 while a question
is open: **20% of the exposure.**

**Where no candidate fits at all**, which is the case this really unlocks, the
sixteen tuples are swept directly. A hit there names the clock and both syncs
and DE of a board that is in no table anywhere — and because the tuple
determines the colour set for 34 of the 39 complete corpus entries, what is
left is an order rather than a search. The maps that carry the hit tuple are
then a shortlist built from this board's own behaviour rather than from a
loading score, and they are tried.

**A negative never rejects a map on its own.** A "nothing" here means the four
pins were wrong *or* the pulls lost, and only the first is a finding. What it
does is decline to spend a twenty-pin trial on that pixel clock. And a
"nothing" from the twenty-pin trial *after* a control set has been proved is a
different fact from before: the panel was scanning a moment ago on these four
pins at this timing, so the clock and the syncs are right and the sixteen are
the wrong sixteen. That used to be indistinguishable from a wrong clock.

### Which controllers can actually be initialised

(For RGB there is nothing to initialise, which is §6.1. What follows is about
the 71.4% of the corpus that has a controller behind the bus.)

The corpus names **48 distinct controllers**. This build can instantiate six:
ILI9341 (and ILI9342, which shares its command set), ILI9488 and its IPS
variant, ST7789, ST7796 and GC9A01. ST7789 is the important one — 58 of 259
boards, the largest single family — and it needs no dependency at all, being
part of ESP-IDF's own `esp_lcd`.

Before that, everything not matching `9341` was initialised as an ILI9488. That
is worse than it sounds, because it makes a **negative result meaningless**: a
trial of an ST7789 map that shows nothing may mean the pin map is wrong, or may
mean an ST7789 was handed an ILI9488 init table, and one question cannot
separate them. A test whose failure has two unrelated causes is not a test.

So the candidate's declared controller now chooses the driver, matched on the
part number rather than the whole string, because the corpus spells the same
part a dozen ways. Where nothing is declared the default is the commonest
controller **for that bus** — ST7789 on SPI, ILI9488 on parallel — and it is
announced as the guess it is.

A controller the build has no driver for (an e-paper part but SSD1683, UC8179, SSD1677 and SSD2677, and any name not in the table) gets **none**: the
`driver` record says `"using":"none"`, `"why":"no driver for UC8151"` and `"drove":[]`, `lamp` and `draw` then end
with white or drawn `"none"` having driven no pin, sent no SPI and pulsed no reset. The page reads that as *cannot
test*, never as *failed*. The rescue ladder cannot override it: ST7789's INVOFF is master activation on an SSD1683.

An SSD1683, UC8179 or SSD1677/SSD2677 map with a BUSY pin draws one black and white picture (`draw corner|corners|bars|stripes|letter`, HW-98): one full refresh, BUSY waited out for 12 s at most, the controller put to sleep and every pin let go before the question is asked. A session spends three refreshes; the fourth is refused (`refreshes` in the draw record). It has no lamp: `lamp white=1` answers none.

The rescue ladder still tries a deliberately *different* controller, and that
stays: a pin map can be right while the corpus is wrong about the part, and
switching the init table is the only way to find out. The change is that doing
so is now a rescue rather than the only thing the probe knows how to do.

### The questionnaire

Since 2026-10-14 the probe asks only what the server orders (§0). Of the questions below `lamp.lit` follows rules 4 and 5
again (a blinking lamp or frame, and `again`, §0.6), and `refine.red`, `refine.green` and `refine.stripes` are back as
`draw.red`, `draw.green` and `draw.stripes` (§0.7); the rest of the table of ids further down is the retired guided probe's.

Every question here exists because no instrument on the board can answer it.
That makes the operator's attention the scarcest thing the probe spends, and
a wrong answer worse than no answer — it is confidently wrong, and nothing
downstream can detect it.

**Four kinds of question, and the rules differ by kind.**

| kind | example | what it needs |
|---|---|---|
| **change** | "Is the panel blinking?" | positive, negative, **and** no-change |
| **observation** | "What colour is it showing?" | the things that can actually be seen |
| **confirmation** | "Hold a finger on the panel" | a way to decline |
| **fact** | "Which markings are printed?" | a way to say *none* and *done* |

Only change questions take the three-outcome rule, and it earns its place:
merging "steady on" with "no change" loses a real distinction. A group that
leaves the panel *steadily lit* contains the pin and something is holding it
on; a group that changes *nothing* does not contain it. Same button before,
two different facts, and the search goes the wrong way on one of them.

**Seven rules, each learned by getting it wrong.**

1. **A question needs a state in which the answer would have differed.** The
   backlight search asked "did it light up?" while the panel was already lit,
   so every answer was yes and every split was noise. It found the right pin
   by luck. This is the same failure as an I²C line that ACKs every address.

2. **The honest answer must be among the options**, or it will be answered
   anyway and answered wrongly. A run reported "no" to the group containing
   the known-good backlight pin, because the panel had lit and gone dark
   before the question arrived and nothing on offer said that. The search
   then eliminated the right answer. **Nothing detects this** — the reply is
   well-formed and false.

3. **Never one option.** Someone who cannot comply has no way to say so and
   waits out the timeout. Every confirmation carries "skip".

4. **Prefer behaviour to state.** "Is it lit?" requires holding a baseline in
   your head while reading a question, and the baseline changes in between.
   "Is it blinking?" is true at every instant it is true. Where a test can be
   made to *move*, make it move.

5. **Always offer "show me again."** A missed observation should cost a
   repeat, not a wrong turn. This is cheap and it is the difference between
   an operator who is guessing and one who is answering.

6. **The question must survive the wire.** A question is emitted as one JSON
   line; a truncated one is unparseable, so the page renders no controls and
   the probe waits for an answer it never offered. Length is checked and a
   compact form is sent rather than half of a long one. Board names contain
   quotes — `3.5"` — so everything is escaped.

7. **Measure first, ask last.** Every question that measurement could have
   answered is a question that should not have been asked.

**What each question establishes**

| id | kind | establishes |
|---|---|---|
| `board.marks` | fact | which peripherals exist — explains loaded pins, excludes nothing |
| `board.headers` | fact | pins broken out to headers — **excludes**, because a panel bus is not on a header |
| `board.touch` | fact | whether a finger is a usable instrument here |
| `touch.hold` | confirmation | that a finger is on the glass while pins are watched |
| `bl.baseline` | change | the rest state, before anything is driven |
| `bl.polarity` | change | whether the backlight is active high or low — measured, not assumed |
| `bl.glow` | change | which half of the candidate set holds the pin. A group whose yes no single pin bears out is asked once more, then left behind; the search ends saying which pins it ruled out |
| `discover.go` | confirmation | consent before any pin is driven |
| `rgb.go` | confirmation | consent for the RGB path — four pins first, and ~20 at a pixel clock only where those four prove out |
| `rgb.size` | fact | the resolution a box or listing states, before any pin is driven — a fact replacing every candidate's own guess (HW-22, free text, exact match only) |
| `rgb.scan` | change | whether the panel is **scanning at all**, from four driven pins with the colour lines pulled rather than driven. §6.2 |
| `discover.saw` | observation | whether a candidate map put pixels on the glass |
| `rgb.saw` | observation | *how* an RGB map is wrong — rolling, shifted, torn, flickering, or worse/better than what this trial last drew — because on that bus those are visible and are the answers that carry the most. Asked twice before a correction acts on it (HW-22) |
| `rescue.seen` | observation | whether one bus setting fixed a blank panel. A yes is kept only when the pattern, drawn again, is described as stripes, colour or a flash (`discover.saw`, HW-22) |
| `refine.red` | observation | which colour fault, from how red was corrupted |
| `refine.green` | observation | BGR or a byte swap, after red came out blue |
| `refine.stripes` | observation | whether every visible data line is in order — asked twice before a fault is acted on (HW-22); confirms a colour order before it is stored |
| `refine.edges` | observation | offset or wrong resolution |
| `panel.corner` | observation | which mirror is wrong |

### Test patterns, and what each one can name

A solid fill is a poor diagnostic: it is one colour, and one colour cannot
say which of sixteen wires is wrong. Each pattern here exists because it
separates faults the previous one merges.

| pattern | what it separates |
|---|---|
| **solid red** | colour-order faults — BGR or a byte swap shows blue (a green fill then says which), inversion shows cyan |
| **four bars** | "no pixels at all" from "pixels land but wrong" — bars only appear if addressing works |
| **16 bit-stripes** | *which data line*. Stripe N is lit by data bit N alone (retired: `draw stripes` draws WEB-106's ramps, §0.7) |
| **corner squares** | mirrors, offsets, and wrong resolution |

The stripe pattern is the one that names a wire. In RGB565 the bits are five
blue, six green, five red, so a working bus draws five blue stripes going
dark to bright, then six green, then five red — a shape anyone can describe
without knowing what a pixel format is. Brightness is the only thing a line's
weight shows, so the lowest two or three lines of each channel draw too dark
to see (G0 is 4/255): a transposition among those is below what anyone can
judge, and the check speaks for the lines that can be seen. The faults then
separate cleanly:

- **one black stripe** → that data line never arrives, and its position *is*
  the bit number, which the board file turns into a GPIO
- **every stripe tinted** → a line stuck high, adding its bit to every pixel
- **brightness jumps around** → two lines transposed; the bus works, the
  order does not, and the panel is usable but miscoloured
- **colour groups in the wrong order** → the two bytes of the bus swapped

### Where bisection applies, and where it does not

Bisection needs a test that means something for a **group**, and most of what
this probe looks for has no such test.

- **Backlight** — bisects. Drive many pins at once; if any of them is the
  backlight, the panel answers for the whole group. Ten candidates in about
  four questions instead of ten.
- **Reset** — bisects, and is the cleaner case: by then a picture we drew is
  on the glass, and pulling the real reset low destroys it. Destroying a
  picture is unmistakable in a way that "is it lit" was not.
- **Dead data lines** — bisection would take about four questions. The stripe
  pattern does all sixteen in **one** and names the wire, so bisection is the
  wrong tool here even though it would work.
- **Candidate pin maps** — **cannot** bisect. There is no such thing as
  driving half a pin map: it either works or it does not, so they are tried
  one at a time in likelihood order. This is why the measurement and
  elimination stages matter so much — they are what makes the linear list
  short enough to walk.
- **One pin inside an RGB map** — not bisection either, but the reason is the
  opposite one and it is worth the contrast. A pixel clock on the wrong pin
  shows *nothing*, so the group test that bisection needs does not exist; what
  does exist is an answer space of three or four pins, because the map's own
  sixteen colour lines and three syncs have already claimed most of the pins
  the corpus ever clocks from. Elimination did the work and the "search" is one
  question. See §6.1.
- **The four RGB control pins** — not bisection, and this is the case where a
  group test *does* exist and still is not one. Driving pclk, DE, hsync and
  vsync together and asking "is anything on the glass" answers for the whole
  group, but a **yes** proves every member rather than narrowing the group: a
  panel scans on all four or on none, so there is nothing left to split. The
  four are one fact, not four. See §6.2.

### Orientation is fixed, not reported

A flipped screen is four possibilities and one question, not a defect report.
By the time pixels are confirmed, **only mirrors can be wrong**: a wrong
`swap_xy` puts every column address past the end of the controller's window,
so the panel would have stayed blank and the previous stage would already have
said so. A square in one corner resolves all four mirror combinations at once,
where a centred mark or a yes/no could not. The answer is applied and redrawn
in the session.

### The touch transform is derived, not asked

Two taps on two known corners give two correspondences; the sign and magnitude
of the movement between them names the swap and both mirrors. Nobody is asked
*"is Y mirrored"*, which is not a thing anyone can see.

---

## 7. The order of the funnel

Each stage is cheap and safe **given what the ones before it established**,
which is the whole reason for the ordering:

1. **silicon** — costs nothing, drives nothing
2. **wiring** — buses found by looking, not driving
3. **identity** — narrowed against every board on file
4. **panel** — the first step that drives pins, so the only one that asks first
5. **pixels** — proving pixels land where addressed
6. **orientation** — corrected in the session
7. **touch** — transform derived from taps

Within a stage: measure, ask only what measurement cannot decide, verify
before moving on. **A question spends a person's attention**, so the ones that
remain are the ones with no instrument on the other side.

---

## 8. Safety rules, and what they are for

- **Never drive a pin something else is driving.** Two outputs on one pin is a
  short, not a glitch. `gpio` measures first and refuses; `gpio force`
  overrides and says so. LovyanGFX has no such gate, and it cost them: on the
  ESP32-S3-BOX-3 it drove GPIO48 as LCD RST where that pin is something else,
  held it low, and the display stayed white.
- **Latch the level before enabling the driver.** Enabling first drives
  whatever the output register happened to hold — a momentary push-pull of
  unknown polarity into unidentified circuitry.
- **Open-drain only** when clocking an unknown bus.
- **Reading is safe; it is not invisible.** Input mode is high impedance and a
  45 kΩ pull loses to anything real at about 70 µA, so nothing can be damaged.
  But it *reconfigures* the pin, which floats it if it was an output — so it
  is refused while a panel is being driven.
- **Check that the drive worked.** Everything here goes out at the weakest
  drive strength the silicon has, about 5 mA. That makes a mistake survivable;
  it does not make one unlikely, and the two get confused. A pin that measured
  as free can still be wired to something driving it — a measurement is one
  instant and a bus is not — and 5 mA into a held line is 5 mA flowing for as
  long as nobody looks. So look: at this drive strength 5 mA developed across
  whatever is holding the line does not reach a logic high, which means the
  pad's own input path answers "is something else driving this?" without a
  second instrument. A short reads low. `probe_drive_checked()` is how a pin
  is first driven, a picture's bus pins included, before a peripheral has them.
- **Give it time before accusing it.** A colour line at the end of a long
  flex, a gate with a snubber, an input behind a series resistor — all of them
  are slower than a read taken microseconds later, and a single sample would
  call every one of them a short. A pad this drive can move gets there in
  microseconds even loaded; a pad something else is holding never gets there.
  Almost nothing sits in between, so the check waits milliseconds and reports
  a pin that arrives late rather than quietly accepting it. Arriving late is
  the only measurement of load this firmware takes while driving.
- **Never answer a contest by driving harder.** Winning it is the one outcome
  here that could actually damage something. A pin that fails the check is
  released and struck off for the rest of the run.
- **Full strength only after the person's yes.** `draw ... at=firmware` runs
  the panel firmware's drive and clock, and is refused until the ramps and the
  four colours were answered right on the same wiring this boot (0.7.1).
- **A pull is not a drive, and neither is the other.** 73 µA through the
  chip's own 45 kΩ cannot contend with anything; 5 mA out of a push-pull
  driver can. Three orders of magnitude decide which one needs the operator's
  consent, so both the log and the pin map say which is happening — and a soft
  pull is never *assumed* to have moved what it was applied to. Where it may
  not have, the same question is asked again with a line driven.
- **Hand pins back.** A tool that mutates pins must be able to undo it.
- **A held supply is nobody else's to touch.** `rail hold <gpio>` (HW-79) keeps a
  supply enable driven, and the pin then reads as reserved: no observation,
  pull, decay sweep or map reconfigures it, because doing so switches the panel
  off mid-run. `rail <gpio>` only measures: driven at 5 mA, every other pin
  re-read under both pulls, released, re-read; which pin is an enable is the
  server's call from the corpus, since passive readings do not single it out.
- **An I2C scan believes nothing once.** `i2cscan` (HW-80) uses only the
  internal pull-ups, refuses a line that idles low or clamped below 2.3 V
  (with `low`: `clamp` for both lines low or a partial level, `stuck` for
  SDA alone),
  clocks no faster than five rise times allow, and keeps an address only
  when it answers three times; a stuck-low SDA acknowledges every address.
  `id_read` says per kept address whether an identity read was tried: `ok`, `none` (tried, nothing sensible: an
  AHT20 at 0x38) or `skipped` (never tried; `id_why` says why).
  An unconfirmed 0x38 also gets one bare read, no pointer byte written; its byte is `bare`, evidence only.
  It writes no data byte to 0x20-0x27 or 0x38-0x3F (a PCF8574 would drive its port from it, a CH422G take it as
  its mode; DEC-142): those addresses stay `acked_only`, `skipped` with `no_pointer_proven`.
  A slow line costs time: about 0.2 s at 10 kHz, about 1.7 s at the 1 kHz
  floor (a 150 us rise). That is accepted (2026-10-13): a scan that is right
  once beats a fast one that has to be repeated. Stage 2 scans every candidate
  pair this way and ends with an `i2c_sweep` count; `touch=1` first asks for a
  finger on the glass, which wakes a controller that sleeps untouched.
  Every pair is first asked a short ranked list (HW-148): up to 16 addresses, each one START, the address byte and
  STOP, about 20 ms at 10 kHz against 190 ms for all 112. The list is `addrs=HEX,...` from the server (the addresses
  other boards declare on that exact chip and pair first, then the most common ones overall) or, with none, the 16
  most common in the corpus, compiled in by `tools/i2c_priors.py` from `boards/board-data.json`. Only a pair that
  ACKed one is swept as above; a silent pair's record says `"phase":"short"`, the list and `probes`. When no candidate
  pair answered the list, stage 2 sweeps the pairs that rose and stayed silent in full (`"phase":"full"`,
  `i2c_sweep` `second`), so a bus whose parts are all off the list - a lone 0x51, the Tab5's dense system bus - is
  still found; the server does the same with `i2cscan S C full=1`. Leave-one-board-out over the corpus, the list
  holds a part of 98 of 106 buses, 100 with the pair prior (`tools/i2c_priors.py report`). What the extra clocking
  does to a pin something else drives is not measured on any board; the Tab5's SDIO lines 8-13 are not in
  `p4_reserved`, and whether a pull-up pair scan may touch them is open.
- **A held supply goes with the result.** The hand-off writes the held rail
  and the shown map's power enable as `pwr=` (HW-83), so the panel holds them
  from boot instead of coming up on dead glass.
- **An expander pin is switched only once its chip and its pin are known.**
  `expander` (HW-84) asks `expander.go` first, re-reads the chip's identity, reads every pin twice and
  refuses one something else drives, records the switch in NVS, switches one
  pin for about 200 ms and puts it back. A switch the next boot finds
  unfinished was a power latch: that pin is blacklisted for the session.
  `touchrst` (HW-85) pulses one reset candidate with a GT911's INT strap
  (INT low: 0x5D, high: 0x14; 10 ms before the rise, 200 ms after).

---

## 9. Things we got wrong

Kept because each was a plausible mistake and the corrections are the content.

- **"The panel is broken."** A white screen was blamed on the data bus. It was
  an orientation bug — the controller is natively 320×480 portrait, addressed
  as 480×320 landscape, so every column was out of range. *The taps proved it:
  they reported y up to 441 on a panel declared 320 tall.*
- **A DMA use-after-free.** `fill()` queued sixteen `draw_bitmap` calls and
  freed the buffer immediately; on i80 those are asynchronous, so up to four
  transfers were reading freed memory. Feeding a panel freed memory looks
  exactly like a wiring fault.
- **"Measurement determines the data-pin set."** It does not — panel inputs are
  high-impedance. It ranks. See §4.
- **An unescaped quote.** A board name containing `3.5"` made the question line
  invalid JSON, so the flashing page could not parse it and silently rendered
  no buttons. Nothing errored.
- **A truncated question, which was still valid JSON.** The fix for the quote
  introduced the same class of bug one level down: questions were escaped
  through a 160-byte buffer and free-text ones through 96, and two real
  questions in this firmware are 148 and 158 characters. Both were cut off
  mid-sentence and both arrived perfectly well-formed, so the page rendered a
  question asking half of what was meant. **A length check that runs after the
  line is built is not a length check.** The same applied to every report line:
  `vsnprintf` truncates silently, and a truncated JSON line has lost its
  closing brace, so a viewer drops it and the fact it carried disappears with
  no error anywhere. Both now check before, and a line that will not fit is
  replaced by one that says so.
- **A check that runs before, against a buffer nobody sized.** The fix above
  is right and it was not enough: two of the `decay` header's three lines are
  786 and 820 bytes against a 768-byte buffer, so every transcript ever taken
  is missing them and the only trace is an error line an operator reads as
  noise. Checking before turns a corrupt line into a lost one; it does not
  make the line fit. `python3 tools/emitcheck.py check` measures every
  `probe_emitf` format literal against the buffer size it reads out of
  `console.c`, so the next one fails a build instead of a board.
- **Ranking with the answer missing from the list.** The 7" board, above. The
  correction was §6, *"the answer has to be in the answer space"* — refusing
  rather than mis-identifying, which was right while there was no alternative.
  The second correction is §6.1: the answer space got bigger. A refusal is the
  right output only for a board that is genuinely out of reach, and 42 of 259
  boards were being called out of reach by an image that could have driven them
  with about 22 kB more flash.
- **One init sequence for 48 controllers.** Also above. It did not produce a
  wrong answer; it produced answers that could not be interpreted, which took
  longer to notice.

---

## 10. The corpus

`boards/reference/` held 259 deduplicated boards when this section was written (`boards/board-data.json` holds 393 on 2026-10-18); they were harvested from Arduino_GFX,
TFT_eSPI, LovyanGFX, esp-bsp, esp32-smartdisplay, ESPHome, lvgl_esp32_drivers
and arduino-esp32 variants, each with the exact source URL it was read from.
None are built or flashed.

By bus, of the 393 boards of 2026-10-18: **SPI 235 (59.8%)**, RGB 66 (16.8%),
i80 23 (5.9%), QSPI 24 (6.1%), MIPI-DSI 21 (5.3%), I²C 21 (5.3%), none stated 3.
The S3 build draws on the first three — 82.4% — and the classic ESP32 build the
first and third, 65.6%, because RGB needs a peripheral that die does not have. §6 says what happens on the rest.

Of the 42 RGB entries, **39 state a complete map** — four signals and sixteen
colour lines, all in range — which the ranking counts as **21 distinct
wirings**, for the reason two paragraphs down. 20 of those 21 are reachable on
an S3; the one that is not is `esp32_s31_korvo_1`, whose colour bus runs on
GPIO 33–36 with its syncs on 43 and 44 — octal flash and PSRAM on one set, the
console UART on the other, and no build can have either. Not one of the 42
records a timing.

Two uses, and they need opposite treatment:

- **Ranking** counts a wiring **once**. Vendors rebadge heavily — 259 boards
  collapse to 199 wirings — and letting each name vote would measure rebadging
  rather than popularity.
- **Matching** keeps **every** name. One wiring ships under many: 35 wirings
  are shared across 108 board ids, and the CYD alone answers to seven. Naming
  all of them is more useful, and more honest, than picking whichever sorted
  first.

Cautions carried in the data rather than resolved: RGB `data[]` channel labels
disagree between sources for the same board — the 16-pin set matches, the
per-channel positions do not — and 25 entries are marked `conflict: true`
where sources genuinely disagree, usually one calling a signal unused where
another gives a pin. That disagreement is information about board revisions.

---

## 11. Prior art

A dedicated sweep — ~110 GitHub queries, Sourcegraph, the complete Arduino
Library Manager index (9,901 libraries, regex-scanned), PlatformIO, esp32.com,
the Arduino forum, Hackaday and Hackaday.io, StackExchange, Gitee, CSDN,
Bilibili, and the hardware-discovery tool family — found **nothing that
discovers the pin assignments of an unknown ESP32 display board.**

The field splits in two, and the halves are unevenly served. *"Which
controller is this?"* is a solved, decade-old problem — ID-register dumps go
back to `LCD_ID_Reader` (2015) through `MCUFRIEND_kbv` to `ropg/spi_lcd_read`
(2024). *"Which pins is it on?"* is answered by buying a board someone already
documented, reading the flex silkscreen with a loupe, or prying the panel off
and beeping it out.

**Why the gap exists** is worth understanding, because it is not that the
problem is hard:

- **Everything else that needs discovering learned to self-describe.** SPI
  flash has SFDP, monitors have EDID, USB and PCI enumerate, I²C sensors have
  WHO_AM_I. Discovery tooling grows where a bus answers back. A display's only
  self-description is ID registers reached through a MISO line the board maker
  often omits, returning values that are zero on half the parts.
- **The economics defeat the individual.** Each person hits this once, on one
  cheap board. Beeping it out takes an afternoon; a general prober takes
  weeks. So they reverse-engineer by hand and post the pinout — and that post
  becomes the next person's table entry. **The crowd-sourced table is the
  community's answer**, and it works well enough that nobody built the
  alternative.
- **Every mechanism is proven, on other buses.** Pull-classification and
  combination search (Glasgow's `jtag_pinout`), false-positive pair rejection
  (JTAGenum's loopback check), pin finders in consumer hardware (Bus Pirate's
  `bluetag`), identity without a table (SFDP, MCUFRIEND's `readID()`),
  candidate-map brute force with crash-resume on ESP32 (Anarchon's SD
  scanner). The hardware-hacking community built pin finders for buses that
  talk back; the display community built tables for buses that do not.

### Worth stealing

| from | idea |
|---|---|
| **HenrysCat/ESP32-2432S028-CYD-Diagnostic-Tool** | switch driver at runtime and **auto-revert after 10 s if nobody confirms** — the operator cannot lock themselves out of a readable screen. Also mirrors every question to serial, so the wizard survives an unreadable panel |
| **ropg/spi_lcd_read** | multi-byte register reads come in **two conventions** — sequential, and indexed via `0xD9`. TFT_eSPI implements only the indexed one and misreads some controllers |
| **Meshtastic `ScanI2CTwoWire`** | verify by **register content**, not by ACK: write `0x00`, read back, mask — and it explicitly catches a magnetometer squatting on the display's address |
| **Anarchon SD pin scanner** | **NVS checkpointing**, so a sweep resumes after the crash the sweep itself causes |
| **MCUFRIEND `diagnose_Touchpins`** | the only other real pin discovery on a display board: drive one pin low, `analogRead` the rest, and find resistive-touch pins by the panel's own sheet resistance |

### Not established

- Whether loading reliably distinguishes a wired panel pin from a floating
  one across boards. It held on the boards measured so far. It is scored
  accordingly, not trusted.
- The SPI path. 116 of the 152 candidate pin maps are SPI and are ranked but
  not yet driven. SPI is also the harder case: 4–6 pins are far less
  distinctive than 16.
- **Whether a scanning panel actually looks different from a dead one.** §6.2
  turns the four-pin test into a change - one byte of the colour bus pulled up
  against the other, swapped - precisely because a static level fails in both
  directions. Half of this is now measured: on the 7" board a panel scanning
  with the wrong geometry showed white with a band scrolling through it, which
  is unmistakable, and the ambiguous-black case did not occur. What that run
  does **not** settle is the other half, because its sixteen colour lines were
  *driven*: whether a real panel's colour inputs follow a 45 kOhm pull at all. If they are held by something
  stiffer, the test answers "nothing" while the panel is scanning. That is a
  false negative and it costs the phase rather than producing a wrong verdict,
  which is why the test is built to fail in that direction - but it is
  unverified, and it is the single assumption the whole phase rests on.
- **The RGB path, mostly — but no longer entirely.** One 800×480 board has now
  been driven by it and responded (§6.2), which settles the pixel-clock retry
  and the premise that a mis-timed panel is visibly different from a dead one,
  and cost the corpus one wrong pclk, one wrong resolution, one probably-swapped
  DE, one missing answer and one boardfile defect. What is still unverified is
  everything downstream of that: no run has yet reached a correct picture, the
  four-pin phase has not been exercised on glass, and the pull-based
  discriminator has not been seen to work on an undriven bus. The decisions are
  swept over all 20 reachable corpus wirings offline. That gap cannot be closed by the emulator either:
  `esp_lcd_qemu_rgb` is a QEMU-specific *virtual device*, not the S3's LCD_CAM
  peripheral, so a passing emulator run would exercise none of the timing,
  none of the pin assignment and none of the PSRAM frame buffer. The parts
  that could be checked without hardware have been: the question fits the wire,
  every seeded timing is a legal frame inside the clock clamp, each correction
  moves the thing it claims to, and the pixel-clock retry narrows the measured
  800×480 case to exactly GPIO 0. What is unverified is everything on the other
  side of the pins.
- Whether the generated timings actually produce a picture on any real glass.
  They are seeds, and the design assumes they are wrong in describable ways
  rather than that they are right.
- Whether the pull-up resistance estimate is accurate enough to be worth
  quoting. It is reported in bands for that reason.

### Established, and negative: the bus cannot be ranked for

Worth stating because it looks like it should work, and two plausible versions
of it were built and measured before being thrown away.

The question is whether the probe can tell from its own measurements that a
board is on a bus it cannot drive — so that the refusal in §6 could be made on
any board, not only one with a board file on record.

- **Compare the best off-bus score with the best on-bus one.** Fails because
  the layouts pack different numbers of scored slots: RGB has five signal slots
  against i80's six and SPI's seven, but an i80 map commonly assigns only four
  of its six. On the same board an RGB map outscores the i80 map that is
  actually right, by one point, for no reason but the packing. Across the
  corpus that mis-ranked **three** real boards.
- **Compare the fraction of each map's own pins that measured loaded.** Fixes
  the scale and breaks the other way. On an RGB board with 21 loaded pins, any
  four-pin SPI map whose pins fall inside those 21 fits *"100%"*. Across the
  corpus that is **all 22** complete RGB maps.

There is no third statistic, and the reason is §4: a panel's inputs are high
impedance, so loading **ranks** and never decides. What bus a set of pins
carries is not a property those pins have while idle. It can be looked up; it
cannot be measured. Which is why the refusal that ships is the exact one.

None of that changed when RGB became drivable — it only became less often the
thing that matters. An RGB map on an S3 is now ranked and tried like any other,
so the question "can measurement tell me this board is out of reach" is only
asked about QSPI, MIPI-DSI and I²C, and on a classic ESP32 about RGB as well.
The answer is still no, and the refusal is still the exact one.

## 12. Backtesting

Decay, pin test, I2C and lamp are judged on recorded real data (DEC-150): the corpus and library samples and the `fixtures/golden/` console records in lumilang-tools' `packages/board-fingerprint`, DEV `setups.sessions` rows from real boards (told apart from QEMU runs), and the boards we own. A constant or rule is set or changed with a backtest report: sample size, units per model (one unit is not a model), before/after numbers. Real data used to set a statistic is not the only data it is judged on: hold some out. QEMU readings are not real data (all GPIOs read 0 there). `make -C probe/test/host backtest` drives a simulated board, so it proves the console steps, not a constant; `probe/test/pin_decay_replay.py` re-reads real decay transcripts; `make -C probe/test/host golden` diffs against the real records.

Confidence (DEC-150): each backtested decision names the real data it was judged on and its size (records, units, models), what that supports and what it cannot, and one label: `backtested-real` (enough real data, held out), `backtested-thin` (real but few units or models) or `simulated-only` (no real record). Thin and simulated-only stay marked until more data exists, and the entry names the cheapest next measurement that would raise it.

