# MEA-18 — A host tool compares each streamed band with the same document drawn on the host and saves the three pictures of a band that differs

## need

A band that differs between the board and the host is only a finding if the host's picture is known to be
the board's picture for that document and state. The tool has to keep what the board was sent, draw it on
the host at the board's size and format, say which bands match, and save expected, actual and difference
for one that does not.

## accepts

- the command `python3 tools/rendercheck.py watch` (or `replay`) takes the document and each state change the board was sent, draws them on the host renderer at the board's size, rgb565, and compares the checksum of each streamed band that no later band of the settled frame overlaps
- on a mismatch it pulls exactly that rectangle and writes expected.png, actual.png and diff.png under reports/render-check/<board>/<time>/, and a match writes nothing
- the share of streamed bands that match, for the lvbase band documents and the owner's scene documents drawn by the QEMU esp32s3 image, is reported with each differing band's cause, and what the check compares is defined from it [QEMU]
- a planted fault in the board's renderer (a skipped glyph run) is detected and the pulled band shows it [QEMU]
- the tool and the module write nothing to a board's flash, and the tool sends no push to a board
- on QEMU esp32s3 at 480x480 the host renderer and the image draw the same pixels at rest for each document and state that does not draw time; a document that draws a clock or an uptime differs by design, and the tool says when the buffer changed between the stream and the pull [QEMU]
- the watch turns the stream on (`BAND ON`) on the channel it reads, so a board's bands reach it over the broker with no other step [QEMU]
- the watch draws with the theme the board was given: a `--theme` file, else a `dn/lumilang/theme` message it saw; the board's own report on `up/lumilang/theme` gives only its direction and mode, since it names neither the seed nor the colours it took; with `--doc`/`--state` files the watch works with a login that cannot read `dn/lumilang/` [QEMU]
- a band that lies wholly inside the panel's own layers (`sys_*`) is not compared and is counted apart; their boxes come from `TREE` in an image with the tree dump, else the console strip and the FPS graph are laid out from their layer documents by the host [QEMU]
- hypothesis: on a Tab5 [glass] the set-point digits of thermostat match once the watch draws with the theme the board was given; on 2026-11-27 they differed with the board grey (#101010, #e7e7e7) and the host warm (#181008, #f7efef)
