# WEB-97 — A failed fast flash from the page never repeats at the fast speed

## need

A board behind a USB-to-serial bridge can fail a flash at the raised speed: the write errors, or the bridge drops the port. If the page raises the speed again on the next start, after the person resets the board, the same failure repeats and the person cannot get out of it. The page raises the speed for time and must fall back for certainty, and only the person starts another write.

## accepts

- a bridge flashes at 460800 baud (921600 for FTDI, CH343), a native USB port at 115200 (test_page_baud.js)
- a failure after the raise, other than a download or Stop, keeps 115200 for that USB id before it is reported; a later success keeps it and the page never raises it again by itself (test_page_baud.js)
- a failure after the raise reruns the session once at 115200, said in English and German; a lost port is not rerun, and its card button reads Try again slowly (English and German), whose press writes at 115200 only (test_page_baud.js)
- after a failed write a reset, a reconnect or a new Start detection on the silent board writes nothing; only the failure card's button starts the next write (test_page_baud.js)

## note

hypothesis: a CH340, CP210x, FTDI or CH343 bridge holds 460800 or 921600 for 2.5 MB; from esptool-js 0.6.0, not seen on a board.

hypothesis: an Elecrow ESP32 2.8" board fails or drops its port at the raised speed and works at 115200; from the owner's report, reproduced on the host only.
