# WEB-53 — A board the probe cannot test reads as cannot test, not failed, and an e-paper board installs after a check the owner does themselves

## need

The probe's draw and lamp lines for an e-paper board came back as no driver and nothing drawn, and the page called that a failed test. The board was not wrong; the probe had no driver for it. A failed test sends the owner to another board and loses the right one. Until the probe has a driver for a controller (DEC-146), that board needs a check the person does by eye.

## accepts

- a probe line `driver none`, `white none` or `drawn none` reads "The probe cannot test this screen yet" in English and German, is posted as untested and is not counted as a failed attempt
- a candidate with an e-paper controller is offered no lamp question; the card says the probe cannot test e-paper and the install follows the owner's own check after it (test_page_fp.js, `epaperWords`)
- when the probe can drive the controller (HW-86, DEC-146) the same board goes through the probe test and this path is not taken for it
- a cannot-test card offers the install only after the person confirmed the board; it never shows the word failed

## note

reports/epaper-match/report.md (NM-EPD-420 session: the probe had no SSD1683 branch). WEB-34 states the e-paper note; this entry adds the other cannot-test lines and the owner's check.
