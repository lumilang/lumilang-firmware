# WEB-57 — The flashing page sets a board's Wi-Fi in one optional step of its own, after the glass has confirmed the configuration

## need

The owner sets a board up from the flashing page and then connects it to Wi-Fi, in the same words and
steps whichever way the board was installed. Nothing asks for the network until the board is proven: the
page asks after the glass kept the configuration, so a person whose install fails has handed over no
secret. The password goes to the board and nowhere else, over the serial line the page still holds, and
skipping is fine.

## accepts

- no card before the screen test asks for a network name or a password: the board card, the detect panel and the flash plan hold no Wi-Fi field, and no image the page writes carries an `ssid` or `pass` NVS key (`tools/test_page_wifi.js`, a mutant that bakes them in fails)
- the setup line the page sends carries no `ssid=` or `pass=`; the Wi-Fi goes as its own `setup ssid= pass= mac=` line over the port the page still holds, after the glass kept the configuration, with no second flash; each new install asks again; a board swapped meanwhile refuses it and the page says so (`tools/test_page_wifi.js`)
- the Wi-Fi step is two full-screen cards, worded alike in English and German (`tools/test_page_wifi.js`): an offer with one primary Connect to Wi-Fi and Skip as its secondary button, with one line that the panel shows its own screen without Wi-Fi
- the details card holds network name (with `wifi scan` suggestions), password, one short line that the password goes over the cable to the board, one primary Connect and Skip
- neither Wi-Fi card has a status line, a second on-the-device path, an install button, an explanation block or an Advanced disclosure; the install button is on the flash-plan card only (WEB-58)
- Skip sends nothing, says the panel shows its own screen without a network, and ends the check; a board already holding settings the page did not send is named once, on the offer card, with Change, whether or not a card was drawn when it announced itself
- the password is masked in the log, absent from every request to a server, from storage and from the evidence report, and the field is emptied after sending (`tools/test_page_wifi.js`, planted password)
- a board announcing `cfg:"stored"` that the page did not just write gets a card, This board already has settings, with Use the stored settings and Replace them with the picked board; nothing is sent until one is pressed
- with the panel already beside the probe the card says Use this board and flashes nothing: it tests the board unless it passed, sends `boot panel`, then the settings; done shows only when the panel answers, a probe answering again is retried once; a different image is named and Install writes it (DEC-151, `tools/test_page_fp.js`)
- once the board runs the panel software and the page offers to send its settings, the send step shows one primary button, a full sentence naming the board, and neither Use this board nor the Wi-Fi fields (`tools/test_page_fp.js`, English and German; a mutant keeping the board card in the send step fails)
- the Advanced and help disclosures are translated, in English and German

## note

`wifi` in the panel's announce means stored credentials, not a joined network, so the page says saved.
The board is still on the serial port when the screen test ends, so the late ask costs one line and no
second write; the first boot is simply offline until the step, which is what the panel says on its glass.
The console's line holds 512 bytes, which an escaped network and password pass with room to spare.

hypothesis: the panel stores `setup ssid= pass=` and restarts with `wifi` true; read from panel_setup.c
and proved against the host stand-in, not seen joining a real access point.
