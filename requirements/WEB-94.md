# WEB-94 — The detection flow offers Production or Dev, and Dev installs the detected board's dev image

## need

A person who detects their board with the page and wants it to accept lab and dev builds had no way to say so: the
flow ended in the release image. The choice is the one the board card already offers (WEB-16), made
before the run and not remembered after it.

## accepts

- the safety card shows, in view and outside any disclosure, "Firmware:" with Production (checked) or Development when a dev build is published, with the line that a Development board accepts lab and dev builds and that switching the key later needs USB, in English and German (`tools/test_page_channel.js`)
- the board card shows the same choice outside any disclosure, and a board with no dev image does not keep a Development pick (`tools/test_page.js`)
- a run starts on Production: the pick lives in page memory only, and a reload or the safety card opening resets it
- Dev writes the probe beside its chip's dev panel in one write (`first-dev-manifest.json`) and boots it after the pass, as Production does (WEB-105); a chip and flash with no dev build gets the release panel; a dev board whose dev panel this visit did not write gets its dev image (`install-<id>-dev.json`) in one write after the pass
- a board with no dev image says so and gets the release image
- hypothesis: a dev board accepts that image after a probe-only first flash; read from the manifests and the page harness, not seen on a board

## note

Withdrawn 2026-12-31, in favour of WEB-16: every setup installs the release firmware. A development image can restart a panel, is unreviewed and lets its developer's broker update it and read its log, which no person setting up a board should be led into. What it asked for is kept below as it was.

The dev write after the pass remains only for a probe whose panel this visit did not write, the second write of DEC-145's path.

WEB-96 adds the Development consent and the channel name to the flash; switching the key later still needs USB.
