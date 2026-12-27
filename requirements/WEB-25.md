# WEB-25 — The flashing page names the board from its fingerprint, follows the stop rule and asks the shared setup questions

## need

Bringing up a board should start with what the board itself says. The
page holds the connection and can add what the firmware cannot see, the USB
bridge's VID/PID. Picking from the list needs no service; identification itself is the fleet API's (WEB-34).

## accepts

- the page inlines the board-fingerprint package unchanged and adds `usb` from Web Serial `getInfo()` to the record
- the page reads every section the probe offers and runs no matcher and no questions: a test finds no distance, ranking or question on screen, only the candidate the API returned
- the wait for the first fingerprint record is bounded: silence or an `err` asks again, then ends on a card with a Read again button and the list; a port back after that resumes the run (test_page_silence.js)
- a kept candidate preselects the board's configuration as WEB-24's picker does, and the full picker, the import form and the probe stay one tap away at every candidate and record the choice
- when the glass kept the setting (four corners touched, a key pressed or the code typed, HW-73), the page sends the panel no screen proof, whatever the service returned: the glass proved this screen and nothing is recorded by a second check
- when the glass gave no verdict (a panel from before HW-73), the person proves the screen by scanning the QR code, or without a phone by typing the two check digits the panel shows, or reports "I can't see anything" as a failure at the screen stage; typed digits never make a record proven
- on that path the page tells the person to enter the number shown on the panel to confirm that the screen works, with one field and Check

The contract: probe/FINGERPRINT.md. Experimental: detection needs data to work.
