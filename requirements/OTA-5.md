# OTA-5 — Every published image says which build it is, and a hand-built one holds

## need

Thirty publishes in two days carried one version string while `panel/`
changed, because the version was base plus set id (PLG-5), which moves only
with the set. A USB-flashed board never received two later fixes, and every
hand-built diagnostic image was silently replaced by the store's within a
minute of Wi-Fi, so reports were about an image nobody had chosen.

So the version carries the build: CI appends the short commit sha,
`<base>+<set>.<sha7>`, and without the variable it is `<base>+<set>.dev`. The
set id is unchanged (the store keys on it) and OTA-3's comparison gains what
it lacked. An image whose build is `dev` holds: the watch fetches and logs,
says once why it does not install, and `FOLLOW HOLD`, `RELEASE` and `FOLLOW`
move the hold at runtime, persisted nowhere. A CI image never holds by itself
(OTA-3). The uncomposed default is `.dev`, never published.

## accepts

- an image composed with PLUG_BUILD set carries `<base>+<set>.<build>` in esp_app_desc_t.version and one composed without it `<base>+<set>.dev`; CI sets PLUG_BUILD to the seven-character commit sha, and the string fits the descriptor's 32 bytes
- the build is stamped into the linked image (version, checksum byte and appended SHA-256 recomputed before signing) with the tree configured at `.dev`, so a new build id configures and compiles nothing, and `esptool image_info` reads the stamped image as valid and a flipped byte as invalid, signed or not (`tools/test_store.py`, 2026-10-15)
- the set identifier parses out of both forms and out of the older `<base>+<set>` form as the set alone, so the store's channels, the plugin manager's `on <set>` and mksite's set check all key on the set and never on the build (host-tested in panel/test/test_store_url.c and tools/test_mksite.py)
- composing one set twice with two different builds - what two commits differing only in panel/ look like to plugc, since it never reads panel/'s tree to decide the build - moves the version while the set id stays put, and composing it twice with the same build does not move the version at all (tools/test_store.py, issue #54)
- the first panel boot line (`panel: image ...`), the OTA watch's `running ...` line, the settings sheet and the flashing page show the full version, build included; the manifest the page publishes and the store's channel name the version read out of the image, so they carry the build by construction
- an image whose build is `dev` fetches the manifest as before and does not install a differing version over itself; it logs once that it is holding and why, and the count of installs stays at zero (OS tier: plugin/host/scenarios/hand-build-holds.yml)
- a CI-published image never holds unless told to at runtime
- `FOLLOW HOLD` sets the hold, `FOLLOW RELEASE` clears it and `FOLLOW` reports `@@FOLLOW {version, held, dev}` on the control channel, on every board backend; the hold is not stored, so a reboot returns to the rule
- `FOLLOW HOLD` also stops the unattended manifest checks, so a benchmark's hold has no TLS handshake every minute; a person's check still runs, and a `.dev` build's own hold still fetches (`qemu_install_final.py` hold)
- the settings sheet shows `held` beside the version while the hold is on, and its Firmware channel row says so and only explains when tapped (OTA-18)

## note

Proven by tier 2026-09-03. Host: the version parses three ways
(`panel/test/test_store_url.c`, 41 checks) and the page, manifest and store
carry the build. OS tier: `hand-build-holds.yml` follows a channel, fetches
twice and installs nothing. Emulator: a PLUG_BUILD image boots as
`0.1.1+39c7a163.4dfa0c7` with `held:false`, and one without boots as `.dev`,
holding. esp32s3: `imagefacts.py --inspect` reads set and build back from the
linked image. Not seen on a board: a real image declined over the wire is
the booting tier. 2026-09-09 (display-fleet#54): a test in `tools/test_store.py`
composes the same set with two PLUG_BUILD values and asserts two versions and
one set id (and none moved for the same value); an esp32s3 `calculator` build
links at `0.1.2+eca9e136.aaa1111`, read back independently. Reopen when a
board declines an image on the wire.
