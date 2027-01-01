# SEC-60 — No firmware prints a Wi-Fi password, a broker login's password, a token or a claim, on any console, in any answer or log

## need

What a board prints is copied into help requests and its log lines reach the broker. A person types the Wi-Fi password at the
serial console, on the glass and in the setup page, sometimes at the wrong prompt or with a space the line does not
take. The firmware printed such words back as "unknown command" or as a field it does not know, and ESP-IDF's storage
prints every text it stores once debug logs are on. A filter behind it cannot know another firmware's words.

## accepts

- marked passwords (percent-encoded, quoted, with signs, 63 characters, 64 hex digits) sent through the serial door, the setup form, the keyboard and the probe, right, wrong, cut in two, asked for again and forgotten, leave no four characters in what is printed, in no encoding (`panel/test/test_no_secret_printed.py`)
- the whole panel image with every log level compiled in and on prints none while it stores, joins its broker, is refused, restarts and forgets (`panel/test/qemu_no_secret_printed.py`, CI's scheduled run)
- no print or log call in the panel, its plugins, the loader or the probe takes a value whose name says it is a secret; one copied under another name is found only by the two runs above (`panel/test/test_no_secret_printed.py`)
- where a firmware's HTTP client takes up a link or a redirect, an error line names the fault alone (`panel/test/test_no_secret_printed.py`)
- a value named for a secret, or an address that carries a login, is neither kept as a readable value nor read back at the serial door (`panel/test/test_setup_door.c`)

## note

No log line prints a network's name (SEC-70). The one word after `wifi` is a network's name: a password typed
there is taken for one. So is one typed behind `PLUGSTOP` or another verb that names a plugin or a screen node, behind the `#` a tool marks its request with, or as
the answer to a question the probe asks in words. The closed Wi-Fi driver is not heard on QEMU, which has no radio.
