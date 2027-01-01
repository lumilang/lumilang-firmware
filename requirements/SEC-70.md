# SEC-70 — A log line marks what is private with <Redact>, whatever is shared hides it, and no log line prints a Wi-Fi network's name

## need

A serial log is what a person sends for help and what a share link shows. Whoever keeps it for them needs the board's id and the addresses
to find the fault; whoever else reads a shared copy must not learn them. A filter behind the firmware has to guess what each line holds;
the firmware knows. So it marks, and the log stays whole until it is shared (owner decision 2026-12-30).

## accepts

- a private value in a log line stands between `<Redact>` and `</Redact>`, on one line
- private are a board's hardware id (MAC, chip id, serial number, a name ending in one), an IP address, a host name, a server's or broker's URL
  and a person's account
- an update link is named by its server and its file, between the marks; the folders between them and what follows a `?` are left out
- a board's name in the catalogue (`dis03024h`) is never marked
- the panel's own id on its server (SEC-10) is not marked: it is made from a key the panel draws for itself and names no hardware
- what is only drawn on the glass (the network console's strip) carries no marks
- no log line prints a Wi-Fi network's name, marked or not; no password, token or key is printed (SEC-60)
- a line a program reads (`@@…`, the console's JSON answers) keeps its form, without marks
- such an answer may carry a network's name (a scan, a join's outcome, an echo of what was sent); whoever keeps it replaces the name first
- marked values are stored with the log and hidden only where it is shared: a share link, a copy, a saved file
- an opening mark without its closing one hides to the end of the line, a closing one without its opening from its start; inner marks add nothing
- what the firmware cannot mark (ESP-IDF's lines, other firmware, older images) is marked by whoever keeps the log (WEB-37, SRV-70)

**Test:** `panel/test/test_no_secret_printed.py`, `panel/test/test_store_url.c`.

## note

The test fails on a log call in the panel, its plugins, the loader or the probe that prints a value named as a network's name, or one named as an
address, a host, a URL, an account or a MAC outside a mark. It reads names in the call: a value copied under another name, or formatted into a
text first and printed as that text, is not found; review holds those.
