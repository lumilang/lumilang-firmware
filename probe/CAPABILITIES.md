# Install capabilities: what the probe and the flashing page must be able to do

WEB-99. One list of assertions for the identify, test and flash path. Each row names the requirements it serves, the test that
asserts it, the tier that test runs on, and whether it is **covered** (the test fails if the claim breaks), **partly** (some of the
claim, or the test is not in CI) or **gap** (nothing asserts it yet). A row that is not covered names an open issue or pull request.
`python3 tools/probecoverage.py check` reads this table, the corpus and `probe/main/touch.c`, and fails on a row that names a missing
test, an unknown requirement or no issue (`--help` for the rest). `PROBING.md` explains each mechanism, `tools/PAGE-SPEC.md` the page.

Tiers: `host sim` (probe host build, board_io on fakes), `page harness` (`tools/pageharness.js`, a fake port and service), `e2e`
(`tools/e2e_identify.py`, with its simulated owner where a row says so), `QEMU`, `glass`. No row is checked on glass.

| ID | Assertion | Requirements | Asserted by | Tier | Status | Open |
|----|-----------|--------------|-------------|------|--------|------|
| INS-1 | Identify ends on the right board or an honest not-found, and a refused candidate is never driven | WEB-34, WEB-43, SRV-65 | `tools/e2e_identify.py --host all`; `tools/e2e_identify.py --owner scenarios` | e2e, host sim | partly | display-fleet#4507 |
| INS-2 | A failed screen test (lit but unchanged, white or dark glass) strikes that candidate, and the page never loops through colour flips | WEB-90, WEB-83, HW-111 | | host sim | gap | display-fleet#4505 |
| INS-3 | A retry or a repeated question keeps the owner's earlier answers | WEB-34, WEB-61 | `tools/e2e_identify.py --owner scenarios`; `tools/test_page_touch.js` | e2e, page harness | partly | display-fleet#4507 |
| INS-4 | Every display bus and controller in the corpus that the panel drives can be brought up by the probe | HW-152, HW-64, SRV-95 | `tools/probecoverage.py check`; `tools/probeparity.py check`; `tools/lcdgolden.py check` | host sim | partly | display-fleet#2597, display-fleet#2600 |
| INS-5 | Every touch controller in the corpus that board_io drives can be touch-tested by the probe | HW-107, HW-121, HW-123, HW-66, HW-87 | `tools/probecoverage.py check`; `probe/test/host/touch_cases.sh`; `probe/test/host/Makefile`; `tools/test_page_touch.js` | host sim, page harness | partly | display-fleet#4502 |
| INS-6 | The touch test derives swap_xy, mirror_x and mirror_y from the four taps and writes them into the setup line | HW-107, HW-73, WEB-91 | | host sim | gap | display-fleet#4503 |
| INS-7 | A touch test that could not run or failed never counts as a pass, and the page offers retry, no touch or another board, never a way past | WEB-61, WEB-75 | `tools/test_page_touch.js`; `tools/test_page_cannot.js` | page harness | covered | |
| INS-8 | A failed fast flash is rerun once at 115200 and that baud is kept for the USB id | WEB-39, WEB-97 | `tools/test_page_baud.js` | page harness | covered | |
| INS-9 | A failed write is never restarted by itself: a reset, a reconnect or a new Start detection writes nothing | WEB-97, WEB-35 | `tools/test_page_baud.js` | page harness | covered | |
| INS-10 | Nothing is erased or written until the person presses Use this board | WEB-39 | `tools/test_page_gate.js` | page harness | covered | |
| INS-11 | The flow offers Production or Development per board before any write, and Development writes nothing until its consent is accepted | WEB-94, WEB-96 | `tools/test_page_channel.js` | page harness | partly | display-fleet#4506 |
| INS-12 | After the flash the panel follows the chosen channel by name (`ota/ch`), never a pinned address | WEB-96, OTA-18 | | page harness | gap | display-fleet#4506 |
| INS-13 | One identify session per install: a run opens it once, a manual pick opens none that stay empty | WEB-34, WEB-35, WEB-28, WEB-98 | `tools/test_page_probefirst.js`; `tools/test_page_probing.js`; `tools/test_page_restart.js`; `tools/test_page_forget.js` | page harness | covered | |
| INS-14 | The setup line reaches the panel whole, or the panel says it arrived cut short, and board_io rejects a bad one with a reason | HW-147, HW-157, HW-149 | `tools/test_page_line.js`; `components/board_io/test/test_board_io_line.py`; `tools/linecheck.py check` | page harness, host sim | covered | |
| INS-15 | The setup line carries the touch keys a passed touch test established, for every controller the test reaches | HW-107, WEB-61 | `tools/test_page_touch.js` | page harness | partly | display-fleet#4502 |

## Open items

- display-fleet#4507 CI runs the simulated-owner scenarios of e2e_identify, so a wrong-candidate or silent-owner regression turns a check red.
- display-fleet#4505 A failed screen test on a wrong board strikes that candidate instead of looping through colour flips.
- display-fleet#2597 QSPI controllers have no probe path: the probe image leaves the QSPI bus off (`components/board_io/probe_gaps.yml` G-02).
- display-fleet#2600 The probe draws on no ESP32-P4 bus: `pl_bus_probe_draws` is false there (G-05).
- display-fleet#4502 The probe's touch test drives the STMPE610 SPI controller (every I2C kind is covered since display-fleet#4510).
- display-fleet#4503 The probe's touch test derives swap_xy, mirror_x and mirror_y from the four taps and writes them into the setup line.
- display-fleet#4506 The flashing page shows the Development consent and leaves the panel following its channel by name (WEB-96).

## The controller check

`tools/probecoverage.py check` covers INS-4 and INS-5 over the corpus (`boards/*.yml` and `boards/reference/`, 441 boards). A touch family
is testable when `driven_controller` in `probe/main/touch.c` reaches it (I2C) or the file names it (SPI); a display is testable when
`tools/probeparity.py` says the probe draws its bus and controller on that chip. Today's gaps are `probe/coverage_gaps.yml`, each with its
issue; the check fails on a gap that is not listed, and on an entry whose driver has landed, so the list only shrinks. A controller
board_io names no driver for is the panel's gap (HW-64), not listed here.

A new capability adds a row here in the same change, with the test that asserts it.
