# Board detection — the strategy, argued from the corpus

> Historical since 2026-10-14: the probe no longer ranks or holds a board table (its compiled corpus and
> `corpus_discriminability.py` are removed); ranking is the setup service's (SRV-36). The measurements below stand.


`PROBING.md` owns *how* each step works and why each safety rule exists. This
file owns a different question: **given the corpus we have, what is the best
order to spend measurements and operator attention in, and what can that order
actually deliver?** It exists because the current logic grew step by step
without that question being asked once, and three real-hardware sessions
identified one board.

Every number here comes from `python3 probe/test/corpus_discriminability.py`,
which reads `boards/reference/esp32-display-pinmaps.yaml` and nothing else. It
is deterministic, takes about a second, and needs no hardware and no build —
re-run it rather than trusting a figure quoted downstream.
`--replay <log>` ranks a captured session's own measurements the same way.

The deterministic tables (§2, §4) are exact. The sampled ones (§3, §6, §8) draw
one observation per board from a stated noise model and move by a point or two
if the model or the seed changes — read them as the shape of a gap, not as
three significant figures.

---

## 1. The finding

**The probe needs two detection mechanisms, not one better one.** That is the
structural claim, and both of the 2026-09-18 hardware failures are one instance
of each.

A board whose display occupies 16–21 pins — RGB, i80 — is identified by its pin
inventory, and the reason it currently is not is arithmetic: `score_impl()` sums
agreement and never charges disagreement. A two-sided score takes top-1 board
from 30% to 59% and bus selection from 72% to 94% (§3). That is a change inside
one function.

A board whose display occupies 4–6 pins — most SPI, every e-paper — **is not
reachable that way at all, and no amount of tuning the score would ever have
made it so.** On the e-paper log, four of `nm-epd-420`'s six display pins read
`free` — they are high-impedance panel inputs, exactly as `PROBING.md` §4 warns
— while fourteen *unrelated* pins read loaded, because that board also carries
SD, LoRa, a battery divider and a codec, all named in its own `buses:` block. It
ranked **138th of 146**. At that operating point the observation does not
contain the answer, so no set-similarity measure can extract it. Those boards
need the corpus's own `detect:` rules and a BUSY-toggle test instead (§6, §8.4).

**The corpus simulation was hiding this, and that is worth more than the
finding.** Simulated against the corpus at a plausible noise level, the scoring
fix looks like it works everywhere: SPI top-1 52%, comfortably above today. The
real board sits at an operating point the model never visited — 67% of display
pins reading free against the model's 20%, fourteen unrelated loaded pins
against the model's four — and at *that* point accuracy for sparse maps is 10%.
A model that reports a fix working, against a reality where it cannot, is worse
than no model: it would have sent the next change to the scorer and called the
e-paper board unlucky. What caught it was running every survivor count twice,
on a perfect inventory and a degraded one, and treating **the gap between them
as the result** rather than picking one to quote. The gap is where the model's
assumptions live, and it mattered here more than either number did.

### The ceiling

These figures are of the 261-board corpus of 2026-09; `boards/board-data.json` holds 393 boards on 2026-10-18 and they were not recomputed.

| claim | figure |
|---|---|
| corpus boards uniquely identifiable on every signal the probe can obtain | **231/261 (89%)** |
| genuinely indistinguishable, whatever we build | **30 boards, 12 groups** (§4, named in full) |
| corpus boards this image can drive at all | 229/261 (88%) |
| named before a pin is driven — perfect inventory / degraded | 161/261 (62%) / **96/261 (37%)** |
| named after one driven trial — degraded | **166/261 (64%)** |

89% is the bound, not a target: 30 boards share every obtainable signal with
another, and three of the four largest groups differ only in the size of the
glass, which no measurement yields and no question in the current flow asks. A
strategy that states its ceiling is worth more than one that implies none
exists, so §4 names every one of those 30.

Today's figure is none of the above. Across three real sessions it is one board
in three, and on the two captured logs the correct candidate was either dropped
from the shortlist entirely (e-paper) or left tied with five others after 36
questions (RGB).

Evidence: the project's private board logs hold two of the three 2026-09-18 sessions
verbatim; the third (`02:00:00:00:31:44`, the one that succeeded) survives only
as prose in the decision notes of that day. Landing all three as replay fixtures is
item 2 of the implementation plan below, and is the prerequisite for auditing
any claim here against hardware rather than against the corpus.

---

## 2. One signal at a time

Each row: partition the 261-board corpus on that signal alone.

| signal | classes | resolves alone | largest class | expected survivors |
|---|---|---|---|---|
| chip family (efuse) | 9 | 1 (0%) | 101 | 72.1 |
| bus class | 6 | 0 (0%) | 164 | 113.5 |
| I2C touch address | 8 | 2 (1%) | 194 | 148.7 |
| resolution | 35 | 15 (6%) | 87 | 39.9 |
| panel controller | 56 | 28 (11%) | 56 | 22.6 |
| **pin set (exact)** | **198** | **160 (61%)** | **9** | **2.0** |

The pin inventory is not one signal among several. It is an order of magnitude
better than everything else combined, and it is free, passive and silent.

The signals that cost nothing at boot — flash size, flash vendor, PSRAM size
and mode, chip revision — are **stated for 0 of 261 corpus boards**. They
are excellent for telling two *physical* boards apart in a fleet and worth
nothing for matching one against the corpus. The probe prints them; it must not
be redesigned around them.

---

## 3. The scoring model is the defect

`score_impl()` (`main/logic.c`) sums +2 per matched signal pin and +1 per
matched data pin. It rewards agreement and never penalises disagreement in
either direction: a candidate is not charged for pins it claims that measured
free, nor for loaded pins it cannot explain.

`PROBING.md` §11 records this question as **settled negative** — "the bus
cannot be ranked for" — after two models were built and thrown away. Those two
were *best raw score* and *fraction of the candidate's own pins that measured
loaded*. Neither is a two-sided test. The third one is, and it is not covered
by that finding:

> **jaccard** = |map ∩ loaded| / |map ∪ loaded|

Each corpus board in turn is treated as the unknown; its pin set is the
observation, degraded as stated.

| observation | model | top-1 board | top-3 board | top-1 bus |
|---|---|---|---|---|
| perfect | additive (today) | 46% | 71% | 75% |
| perfect | precision (PROBING.md §11's 2nd try) | 30% | 55% | 58% |
| perfect | **jaccard** | **75%** | **93%** | **99%** |
| 20% of wired pins read free | additive | 39% | 66% | 77% |
| 20% of wired pins read free | **jaccard** | **66%** | **88%** | **98%** |
| 20% free + 2 unrelated loaded | additive | 30% | 53% | 72% |
| 20% free + 2 unrelated loaded | **jaccard** | **59%** | **84%** | **94%** |
| 20% free + 4 unrelated loaded | additive | 23% | 44% | 60% |
| 20% free + 4 unrelated loaded | **jaccard** | **54%** | **80%** | **94%** |

The degraded rows matter more than the perfect one, because a panel's inputs
are high-impedance (§4 of `PROBING.md`) and a board has loaded pins that are
nothing to do with the display. On the RGB board of 2026-09-18 the probe
measured 16 loaded pins against corpus maps of 20–21, which is roughly the
"20% free" row.

`--replay` reproduces that second failure on real data rather than in
simulation: against that log, the precision model's top hit is
`dfrobot_lorawan_esp32s3`, a **three-pin** SPI map that lies entirely inside the
sixteen loaded pins and therefore scores a perfect 1.000. Jaccard puts six
480×480 RGB ST7701-family boards on top instead, which is the right
neighbourhood.

**This is the single biggest change in this document.** It is arithmetic inside
one function, it needs no new measurement, and it roughly doubles top-1 board
accuracy and takes bus selection from a coin-flip-plus to near-certain.

Two honest limits on it. The weighting does not need tuning — an asymmetric
penalty on unexplained loaded pins was swept from 0 to 2× and symmetric is
already at the optimum, so there is no knob to get wrong. And the improvement is
real but bounded: it fixes the *ranking*, not the *observation*, which §6 shows
is the binding constraint on exactly the boards that failed.

---

## 4. The bound — what nothing can separate

30 of 261 boards share every obtainable signal with at least one other. An
honest probe reports the group, not a name.

| group | what actually differs |
|---|---|
| `esp32_8048s043c` `esp32_8048s050c` `esp32_8048s070c` `esp32_8048s550c` `jc8048w550c` | **glass size only** — 4.3" / 5.0" / 7.0", identical wiring |
| `esp32_8048s043` `esp32_8048s070` `jc8048w550` | glass size only |
| `esp32_8048s043n` `esp32_8048s050n` `esp32_8048s070n` | glass size only |
| `esp32_8048s043r` `esp32_8048s050r` `esp32_8048s070r` | glass size only |
| `esp32_4848s040ciy1` `esp32_4848s040ciy3` | panel revision behind an identical ST7701 init |
| `esp32_2432s024` / `…s024n`, `esp32_2432s028r` / `…rv2` | corpus duplicates / silent revisions |
| `esp-box-lite` / `tft_espi_setup250_…`, `tft_espi_setup27_…` / `setup36_…` | the same board harvested from two sources |
| `esp32_s3touchlcd4p3` / `esp32_s3touchlcd7`, `lilygo_t_deck` / `t_deck_plus`, `waveshare_esp32_s3_lcd_1_3` / `…_prism` | glass size or an off-display peripheral |

Three of the four largest groups differ **only in the physical size of the
glass**, and the `c`/`n`/`r` suffix (capacitive / none / resistive) already
splits cleanly on the I2C scan. So the residual ambiguity at the top of this
corpus is one question wide — *how big is the screen* — and **the probe never
asks it**. `boards/README.md` already argues that a physical size cannot be
derived from a resolution; the same argument says it cannot be derived from a
pin map either.

For the remainder, the deliverable is a **family**, not a board: identical
wiring means the firmware brings the panel up identically, and the only thing
lost is the label. Say so; do not manufacture a choice.

---

## 5. Where the current run spends its budget

Session `2026-09-18-020000000001` (private board logs), 36 operator
questions before the operator stopped:

| question | count | what it bought |
|---|---|---|
| `rgb.saw` | 16 | **nothing** — `esp_lcd` refused all 16 data lines every time and `esp_lcd_new_rgb_panel()` returned `ESP_OK` anyway, so the operator judged trials that never physically ran |
| `bl.polarity` / `bl.confirm` / `bl.glow` | 12 | **worse than nothing** — concluded "no candidate pin lit the panel"; GPIO 38 is the backlight, eliminated by a question asked after `released` with no intervening `driving` |
| `board.marks` / `board.headers` | 2 | nothing — answered "done" and empty |
| `touch.hold` | 1 | nothing — "nothing moved" |
| `board.touch`, `bl.baseline` | 2 | one bit each, and the corpus is silent on touch for 194/261 boards, so the first filtered almost nothing |
| `discover.go` / `rgb.go` / `rgb.size` | 3 | consent gates; `rgb.size` was skipped |

**At most 2 of 36 questions moved the answer in the right direction.** Twelve
moved it in the wrong one. The other session asked 6 and stopped at the
shortlist, correctly.

Meanwhile the strongest cheap signal never fired. The I2C scan attempted six
pin pairs and **all six were refused before a single transaction**, by the
idle-state gate (`PROBING.md` §5 rule 1: a line reading `analog` is not a bus).
The same gate refused 6/6 on the e-paper board. The one session of three that
identified its board (`02:00:00:00:31:44`) is the one where this gate happened
to pass and a GT911 answered on 19/20.

Several of those refusals were *correct*. GPIOs 13–18 on that board are its RGB
data lines and genuinely read like dividers. And 19/20 are the S3's **native USB
D−/D+**, carrying the probe's own console (#653, #655) — a pair the probe cannot
scan while it is talking over it, and exactly where `dis08070h` and the
ESP32-4827S043C family put their GT911. Rule 1 was written against a real
false-ACK incident and is not the thing to delete.

What is wrong is what the run said next: *"no I2C device answered, so there is
no touch bus to match on"*. Nothing answered because nothing was asked. **A
not-scanned bus reported downstream as a negative result** is the same class of
defect `PROBING.md` §5 exists to catch, one level up — and it is live, because
the operator had just confirmed the board has touch and the firmware went on to
match pins as though it had not.

---

## 6. Where the inventory works, and where it does not

Simulated: 20% of wired pins read free, 4 unrelated pins loaded.

| bus | boards | median map pins | unique on pin set alone | top-1, degraded |
|---|---|---|---|---|
| spi | 164 | 6 | 63% | 52% |
| rgb | 42 | 22 | 40% | 52% |
| i80 | 23 | 13 | 78% | 74% |
| qspi | 17 | 7 | 76% | 65% |
| mipi_dsi | 12 | 2 | 67% | 33% |

Those SPI figures are **optimistic, and the e-paper log says by how much.** The
model's two parameters are both far worse in reality for a sparse map:

| | model | `nm-epd-420`, measured |
|---|---|---|
| display pins reading `free` | 20% | **4 of 6 (67%)** — `sck`, `mosi`, `dc`, `cs` are all panel inputs |
| loaded pins that are not the display | 4 | **14** — SD, LoRa, battery divider, codec, all named in the board file's own `buses:` block |

| unrelated loaded pins | map ≤8 pins | 9–15 | ≥16 | all |
|---|---|---|---|---|
| 0 | 69% | 65% | 54% | 66% |
| 2 | 60% | 56% | 57% | 59% |
| 4 | 51% | 62% | 57% | 54% |
| 8 | 40% | 50% | 52% | 44% |
| **14** | **10%** | 33% | 39% | 20% |

At the board's real operating point the inventory carries essentially nothing,
and the run bears that out: `nm-epd-420` ranked **138th of 146** on the
recorded measurements. This is `PROBING.md` §4's "loading ranks, it does not
decide" and §11's "SPI is the harder case: 4–6 pins are far less distinctive
than 16", with numbers on them.

Two things follow, and both are cheap.

**Subtract what is obviously not a panel.** A panel input is high-impedance: it
is never *actively driven* and never a resistor divider. Dropping pins the
inventory already marks `driven`/`active`/`analog` from the loaded set moved
`nm-epd-420` from 138th to 102nd — not a fix, but free, and it is the correct
direction rather than a fudge.

**Use the one display pin a sparse board does show you.** Of `nm-epd-420`'s six
pins, the two that read loaded were `rst` (GPIO 5) and `busy` (GPIO 6) — the two
that are not panel inputs. **BUSY is a panel *output***, so it is observable
without driving anything, and a pin that toggles across a reset is an e-paper
panel saying so. `probe_wait_busy_deassert()` already exists (HW-23, #648). That
makes display technology a **measurement**, not the operator question §8.6
otherwise has to ask.

---

## 7. Dead data

| asset | size | used by the firmware |
|---|---|---|
| `detect:` blocks — LovyanGFX-style identity tests, transcribed with source URLs | 60/261 boards | **no** |
| ↳ `panel-id` register readback | 30 rules | no |
| ↳ `efuse-pkg-ver` | 23 rules | no — and the probe already prints `pkg_ver` |
| ↳ `i2c-register` / `i2c-ack` | 11 rules | no |
| ↳ `gpio-preset` guards ("hold pin N high or this test lies") | 4 rules | no |

24 of the 80 boards still tied after chip + pin set carry a `detect` rule.
`boards/reference/README.md` documents this schema at length as the answer to
"which board is this", and `tools/test_boards.py` validates every block on
every CI run — *"detect: 60 entries, 76 checks, kinds known, sources pinned"*.
What does not happen is anything else: `tools/boardgen.py` never emits it,
`board_profiles.h` has no field for it, and no code path reads it. The data is
checked and then thrown away.

Three of the addresses those rules name — `0x34` (AXP192/AXP2101 PMIC, 4
rules), `0x24` (TT21100), `0x58` — are **not in `KNOWN_I2C`**, so even a
working scan would miss them.

---

## 8. The proposed sequence

Stages are ordered by cost, and each one's output is a **set of surviving
candidates plus a reason for every exclusion**. Nothing is a verdict until §8.6.

Survivors after each stage, every corpus board taken in turn as the unknown.
"Degraded" is the realistic inventory: 20% of genuinely wired pins read free
(panel inputs are high-impedance) and two loaded pins belong to something that
is not the display.

| stage | cost | survivors, perfect | survivors, degraded | named, perfect | named, degraded |
|---|---|---|---|---|---|
| 8.1 silicon | free, silent | 139.5 | 139.5 | 0% | 0% |
| 8.2 + I2C scan | cheap, safe | 135.2 | 135.2 | 0% | 0% |
| 8.3 + pin inventory | free, silent | **2.5** | **3.4** | **62%** | **37%** |
| 8.4 + `detect:` rules | free, silent | 2.4 | 3.3 | 65% | 40% |
| 8.5 + one driven trial | risk + 1 question | 1.5 | 1.8 | 80% | 64% |

Read that table with §6 beside it. **8.3 is where the field collapses** — by a
factor of forty, for nothing — but the averages hide the split §6 measures: it
does that for a 21-pin RGB map and it does not do it for a 6-pin e-paper one,
and the mean of the two is not a board.

8.2 removes almost nothing *in this corpus*, and not because an I2C address is
a weak fingerprint. The corpus is silent on touch for 194 of 261 boards (§5),
so a hit confirms and cannot exclude. It stays where it is because it is nearly
free, because it is what identified the one board three sessions managed to
identify, and because enriching the corpus's touch data — from the same
upstream sources the pin maps came from — would make it a real filter.

### 8.1 Silicon — free, silent, no risk

efuse chip family, revision, package version, flash size/vendor, PSRAM
size/mode, MAC. **Rules out:** RGB maps on a classic ESP32 (42 boards), and the
23 corpus `detect` rules keyed on `efuse-pkg-ver`. Expected survivors: ~72.
Keep exactly as it is, and additionally join `pkg_ver` to those 23 rules.

### 8.2 Wiring — passive, ~1 s, no risk

Read every usable GPIO against an internal pull-up, a pull-down and the ADC.
This is the stage that carries the answer. Five changes:

- **Report a per-pin confidence, not a five-value enum.** `analog` currently
  means both "resistor divider" and "pulled-up line with a load on it", and the
  I2C gate treats them identically. A line at 3100 mV pulled up and 5 mV pulled
  down is not a divider; a line at 2350 mV both ways is.
- **Never let "not scanned" become "nothing there."** Report `scanned`,
  `skipped` (with the reason) and `answered` as three separate counts, and make
  every downstream consumer of the touch signal read `skipped > 0` as *unknown*,
  not as *absent*. This is the one change in this section that is not an
  improvement but a correctness fix.
- **Demote a suspicious pair to last-scanned, do not refuse it.** Rules 2–5 of
  `PROBING.md` §5 (timeouts, sparsity, ask twice, unstick) each independently
  kill the false-ACK case and cost nothing to run.
- **Release the device before concluding it is absent.** Drive the candidate
  touch `rst` high where the corpus names one — a GT911 held in reset NACKs
  exactly like an empty bus. 50 corpus entries name a touch `rst`.
- **19/20 needs the other console.** On S2/S3 that pair is native USB, so it can
  only be scanned from the UART0 console (#655's dual console) or before USB
  comes up. Say which, in the transcript, rather than reporting it as empty.

Add `0x24` (TT21100), `0x34` (AXP192/AXP2101), `0x58`, `0x5A` (CST226), `0x2E`
(CHSC6X), `0x53` (SPD2010), `0x41` (ILI2118A) to `KNOWN_I2C`.

### 8.3 Match — free, silent, and where the answer is

Score the whole corpus with a **two-sided set-agreement score** (§3), judged
only over pins actually measured, and with pins marked `driven`, `active` or
`analog` subtracted from the loaded set first — a panel input is neither (§6).
Emit:

- a ranked list with each candidate's matched / missing / unexplained pins;
- the **equivalence group** when the top candidates are tied on every signal
  (§4) — one group, not five names;
- the exclusion reason for anything dropped;
- **how much this stage is worth on this board**, from the map size of the
  surviving candidates. A 21-pin RGB map agreeing on 18 pins is evidence; a
  6-pin SPI map agreeing on 2 is not, and the run must say which it has before
  spending anything downstream on it.

**Expected survivors: 1 for 185/261 boards** on an ideal inventory — but §6 is
the real gate. Where the surviving maps are sparse, this stage narrows and does
not decide, and §8.4 becomes the primary discriminator rather than a tie-break.

### 8.4 Deterministic identity — machine-judged, no operator

**For sparse-bus boards this is where the answer actually is** (§6), not a
tie-break after the inventory. Run the corpus's own `detect` rules for surviving
candidates, honouring `before:` guards. `panel-id` needs a register readback, which `PROBING.md` §6
correctly notes IDF's `esp_lcd` cannot do on i80 or SPI. Two routes exist
anyway and both are worth building:

- **ST7701-class RGB panels have a mandatory 3-wire SPI init line** (confirmed
  against the ST7701S IM[3:0] table, `espressif/esp_lcd_st7701`, and Linux
  `panel-sitronix-st7701.c`). That line is bit-banged GPIO, not `esp_lcd`, so it
  is readable. It also falsifies `main/discover_rgb.inc:9`'s founding premise
  that an RGB panel has no controller — the file's whole failure hierarchy is
  built on that sentence and needs re-deriving.
- Bit-bang the ID read on SPI/i80 directly rather than through `esp_lcd`.

Add one rule kind the corpus does not yet carry and the hardware makes free:
**`busy-toggle`**. Reset a candidate's `busy` pin and watch it; an e-paper panel
drives it, an LCD has none. `probe_wait_busy_deassert()` already exists. That
names display technology by measurement, which is the question §8.6 would
otherwise have to ask, and it is observable on exactly the boards the inventory
is weakest on.

This is the only stage that can break a tie **without spending a person**.

### 8.5 Driven trial — costs risk and one question, gated

Only for candidates still tied after 8.4. Preconditions, all mandatory:

1. every pin the trial needs is confirmed *claimable*, by reading back the
   reservation table, before the trial is announced;
2. a `driving` event was emitted and the drive-check passed;
3. the panel settled for a stated interval before the question renders;
4. the question offers a truthful escape ("I cannot tell", "nothing", "the
   backlight just came on").

If 1 or 2 fails, the trial is **reported as not run and never reaches the
operator**.

### 8.6 Operator — the scarcest resource, spent last and deliberately

Ask only questions with no instrument on the other side, ordered by how much
of the *remaining* ambiguity each resolves:

| question | when | resolves |
|---|---|---|
| **display technology** (backlit LCD / e-paper / OLED) | only when §8.4's `busy-toggle` was inconclusive | the whole e-paper branch; today no question anywhere asks it, so an EPD panel is walked through a backlight hunt |
| **physical size** ("how many inches, roughly?") | when the survivors are one of §4's glass-size groups | 24 of the 80 boards still tied on chip + pin set |
| panel appearance under a trial | 8.5 only | the specific trial |

Delete the rest.

---

## 9. Failure modes the design must be immune to

Each one has already produced false data on real hardware.

| failure | structural fix |
|---|---|
| a trial that did not physically run reaches the operator | 8.5 preconditions 1–2; a question is emitted by the *drive*, never by the code that planned it |
| a question with no truthful answer | every question carries an escape; forced choice is banned |
| an answer describing the previous state | 8.5 precondition 3, plus re-ask on any answer arriving faster than the settle interval |
| a wrong answer converted into a confident verdict | elimination from a single answer is not permitted to produce a verdict; one answer may only reorder |
| a gate that fails closed and looks like a negative result | any gate that refuses gets a counter in the transcript; 8.2's rule-1 demotion is the first application |

---

## 10. What to delete

| what | why |
|---|---|
| `board.marks`, `board.headers` | 0 information in 2 sessions; the silkscreen is `PROBING.md` §3.5's own "only half of it eliminates" |
| `touch.hold` as an identity signal | the finger test belongs to the touch *transform*, not to board identity; the I2C address is the fingerprint |
| the backlight tier sweep as a *filter* on candidates | 12 questions to produce one wrong exclusion; after 8.3 the surviving candidates name their own backlight pin, so this becomes a one-pin confirmation |
| `bl.glow` / `bl.confirm` bisection over 23 pins | a search the pin inventory has already answered for 41% of boards outright, and narrowed to a median of two candidates for the rest |
| the raw additive branch of `score_impl()` | replaced by §3; `pl_bus_probe_cannot_draw_why()` and the reserved/taken/degenerate gates all stay — they name a class of error |
| `discover_rgb.inc`'s controller-less premise (line 9) and the failure hierarchy resting on it | factually wrong for ST7701, which is 11 corpus boards and both unidentified RGB sessions |

Kept, explicitly: every safety rule in `PROBING.md` §8; the I2C rules 2–5; the
"answer has to be in the answer space" refusal; the `conflict: true` entries;
`bl.baseline`.

---

## 11. Implementation, ordered by value

Each stage is independently landable and independently useful. Register first —
allocate ids with `python3 tools/reqidcheck.py check`, not by reading `main`.

| # | change | touches | payoff |
|---|---|---|---|
| 1 | two-sided set-agreement score | `logic.c` `score_impl()` | top-1 board 30% → 59% on a realistic inventory; bus 72% → 94%. Pure arithmetic, `test_logic.c` + `test_simulate.c` cover it |
| 2 | replay both board logs as fixtures | `probe/test/runs/` | both of 2026-09-18's defects would have been caught before hardware; prerequisite for trusting anything below |
| 2b | subtract `driven`/`active`/`analog` pins from the loaded set before matching | `logic.c`, `discover.c` | free, lands with 1; moved `nm-epd-420` from 138th to 102nd on its own recorded run |
| 2c | `busy-toggle`: name e-paper by measurement | `pins.c` (primitive exists), `discover_boardfile.inc` | replaces the operator question for display technology, on exactly the boards §6 shows the inventory cannot reach |
| 3 | report the equivalence group instead of a name | `discover.c` shortlist | stops the probe promising identification the corpus cannot deliver (§4) |
| 4 | I2C: separate `skipped` from `answered`, demote instead of refuse, drive touch `rst`, extend `KNOWN_I2C`, scan 19/20 from UART0 | `probe_main.c`, `pins.c`, `flow.c` | stops a not-scanned bus being reported as an absent one; recovers the signal that made the one successful session work, on 6/6 refusals today |
| 5 | display-technology question first; delete the dead questions | `flow.c`, `discover_backlight.inc` | ends the e-paper-through-a-backlight-hunt path; cuts ~15 questions from a run |
| 6 | `detect:` through `boardgen.py` into `board_profiles.h`, evaluate the efuse and I2C rules | `tools/boardgen.py`, `discover_boardfile.inc` | 34 of 60 rules run with no new bus work |
| 7 | bit-banged panel-ID readback; ST7701 3-wire SPI init | new; `discover_rgb.inc` premise | the remaining 30 `panel-id` rules; the only tie-break that costs no operator |
| 8 | physical-size question, gated on a §4 group | `flow.c` | 24 of 80 residual boards |

A note on order. 1 raises the ceiling for RGB and i80 boards; 2b, 2c, 4 and 7
are what move sparse SPI and e-paper boards at all. Both of tonight's failures
were one of each, so neither half of this list is the whole job.

Corpus work, in parallel and cheap: the corpus is silent on touch for 194/261
boards, which is why an I2C hit currently excludes almost nothing. The same
upstream sources the pin maps came from carry it.
