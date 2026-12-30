# SEC-70 — A log line marks what is private with <Redact>, whatever is shared hides it, and no log line prints a Wi-Fi network's name

## need

A serial log is what a person sends for help and what a share link shows. Whoever keeps it for them needs the board's id and the addresses
to find the fault; whoever else reads a shared copy must not learn them. A filter behind the firmware has to guess what each line holds;
the firmware knows. So it marks, and the log stays whole until it is shared (owner decision 2026-12-30).

## accepts

- a private value in a log line stands between `<Redact>` and `</Redact>`, on one line: a board's hardware id (MAC, chip id, serial number,
  a name ending in one), an IP address, a host name, a server's or broker's URL, and what names a person's account or home in the same way
- a board's name in the catalogue (`dis03024h`) is not private and is never marked; nor is the panel's own id on its server (SEC-10), which is
  made from a key the panel draws for itself, names no hardware and changes with that key (`ident reset`)
- what is only drawn on the panel's glass (the network console's strip) is no log line and carries no marks
- no log line prints a Wi-Fi network's name, marked or not; it says what happened without it. No password, token or key is printed (SEC-60)
- a line a program reads (`@@…` and the JSON answers of the console) keeps its form, without marks. An answer a person picks from or
  compares may carry a network's name (the scan's list, a join's outcome, the echo of what was just sent); whoever keeps such a line replaces the
  name before storing it
- marked values are stored with the log and hidden only where it is shared: a share link, a copy, a saved file. An opening mark without its
  closing one hides to the end of the line, a closing one without its opening hides from the start of the line, and marks inside marks are
  the outer one
- what the firmware cannot mark (ESP-IDF's own lines, another firmware, images from before) is marked by whoever keeps the log (the install
  page WEB-37, the setup service SRV-70)

**Test:** `panel/test/test_no_secret_printed.py`: every log call in the panel, its plugins, the loader and the probe that prints a value
named as a network's name fails, and every one that prints a value named as an address, a host, a URL or a MAC outside a mark. It reads names
in the call: a value copied under another name, or formatted into a text first and printed as that text, is not found; review holds those.
