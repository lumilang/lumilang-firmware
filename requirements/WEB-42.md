# WEB-42 — Probe-first install: every install of a probe-capable board starts with the probe, which confirms the selected settings before the firmware is written

## need

A chosen board's settings can be wrong, and the panel image cannot say so. The install therefore starts with the probe, picked or detected alike: it tests the selected display and touch on the glass, and offers a pin repair (SRV-44) or a touch controller (SRV-45) when they fail. The panel is written only after the person confirmed the settings.

## accepts

- an install of a probe-capable board writes the probe first, runs it with the selected settings and writes the panel only after the person confirmed them on the glass
- a failing display or touch offers the repairs and controllers the API proposes, each asking before it drives any pin (DEC-134, DEC-137)
- the panel then starts with `boot panel` and the setup line of the confirmed settings; a repaired line is shown as a difference before it is kept
- only a board the probe cannot test is installed without the probe, and the page says so
- a probe already running on the board is kept only when its `hello` build is one of the served probe images' builds; any other (older, unreadable or newer) is replaced by the served probe, whichever press found it, with one line naming its version (test_page_card.js)

## note

 WEB-24 (probe optional), WEB-39 (one flash) and WEB-34 are amended by the page change, not here. Nothing exists yet.
