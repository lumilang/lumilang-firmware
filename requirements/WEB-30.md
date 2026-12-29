# WEB-30 — Screen setup asks the glass to confirm the configuration, shares the result by default, and one tick box with fixed wording turns sharing off

## need

The page is where most boards get their screen configuration, so it is
where a person learns what the glass asks of them and where they decide
about sharing. The maintainer decided that
configurations are shared during screen setup unless the person ticks
one box. Its wording names what the code does, failed settings
included, and is held verbatim.

## accepts

- in the board card's Advanced section on the flashing page (closed by default) there is one unticked box, decided before anything is installed or tested; the detection card has a second one, "Don’t share my results", for the same choice: a tick on either is a tick on both (`tools/test_page_optout.js`)
- its English label is exactly this, its German one (`share.off`) says the same: After the screen test your settings are shared, whether they worked or not, so that others with the same board can benefit. Tick this box if you don’t want to share yours. They never contain your Wi-Fi, broker login, MAC or IP address.
- ticked, the page writes `prefs/share` 0 into the NVS image, adds `share=0` to a setup line, tells a panel already set up with `screen share 0`, and posts no screen report, kept or failed; unticked writes nothing (absent is sharing on)
- the install's NVS image puts the new configuration on trial (HW-73)
- the page then says what the glass asks (touch each target, press a key, or type the digits shown) with the countdown, sends `screen confirm NN` for a board without input and shows the verdict, naming corners not reached; a panel from before HW-73 never asks and the page goes on after 25 s
- on the flashing page it counts the corners reached and the seconds left and offers "Picture right, touch wrong" and "Nothing usable on screen"
- the code field keeps what is typed and its focus while the countdown ticks, and takes digits typed quickly; the card is redrawn only when its shape changes, and `tools/test_page_fp.js` types a digit at a time across ticks while `tools/test_page_cards.js --browser` does the same in Chromium
- it says "Done. {name} is installed and its screen confirmed it." when kept and the reason with Try again and Detect it when reverted, and keeps the QR proof and contribution under "Help add this board to the database"
- after either verdict the page asks the panel for its report (`screen`), reverted installs included; it is posted to `/v1/screen-reports` with the attempt's id, the tried line's source (catalogue, heuristic, probe, user) and the fingerprint printed on the trial boot if the panel had no line
- then `screen ack <id>` (`screen refused <id>` for a 4xx other than 404 and 429); if the service is unreachable, busy or absent nothing is acknowledged and the panel keeps it (HW-72)
- `tools/test_page.js` and `tools/test_page_fp.js` hold the label verbatim, the trial and share keys, `share=0`, the verdicts, the digits, a kept and a timed-out report posted once and acknowledged, and nothing posted when ticked
- `tools/e2e_identify.py`'s `screen_report` posts the report QEMU printed through the page to the service on PGlite and finds the row, and nothing with the box ticked
