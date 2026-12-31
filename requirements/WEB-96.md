# WEB-96 — The flashing page shows the Development consent before it writes a dev image, and the panel then follows its channel by name

## need

An owner who wants the development firmware flashes it over USB from the page, in one flash and without a second tool. The page already offers Production or Dev (WEB-16), but it only notes that Dev boards accept lab and dev builds. It does not say what the panel's own Development confirm says (OTA-18): the build is unreviewed, can be read by its developer, and going back needs USB. Nor does the flash leave the panel following the chosen channel by name, so Settings can change it later.

## accepts

- the flashing page offers Production (default) or Development for each board, before any write (`tools/test_page_channel.js`)
- choosing Development shows the same consent text as OTA-18's Development confirm, on the card beside the choice, and writes nothing until the person ticks it; Production asks nothing, and every change of channel unticks it (`tools/test_page_channel.js`)
- the image written is the chosen channel's image for the board's chip and layout, signed with the dev key for Development: the board then trusts that key, so it accepts lab pushes and the dev stream, and no release image
- after the flash the panel follows the chosen channel by name (`ota/ch`), never a pinned address (`ota/url`), so Settings changes it without USB (OTA-18)
- the probe-first test (WEB-42) still runs before the panel is written
- the page's own headless tests run both choices, the declined consent, and a mutant that pins an address instead of a name

## note

Withdrawn 2026-12-31, in favour of WEB-16: every setup installs the release firmware. A development image can restart a panel, is unreviewed and lets its developer's broker update it and read its log, which no person setting up a board should be led into. What it asked for is kept below as it was.

The page already offers the choice (WEB-16, WEB-94) with a one-line warning only, and the written NVS carries no channel name; the dev image is `panel-ota-<chip>-dev.bin` signed with OTA_DEV_SIGNING_KEY (`docs/infrastructure/ota-channels.md`). Amends WEB-94's line that switching later needs USB, which holds only for the key. Built on the page: the choice and its consent show on the safety card and the board card, and no write happens before the tick. The `ota/ch` naming of the written panel does not exist yet.
