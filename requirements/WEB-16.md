# WEB-16 — One web page installs a board and puts it on Wi-Fi; Home Assistant adds the panel with the code it shows

## need

An owner installs a board from one page, without a toolchain, and adds it in Home Assistant with the code on its
screen. A second page for people coming from Home Assistant missed the fixes the first got.

## accepts

- a board with a live `boards/*.yml` installs in one flow: pick board, install, Wi-Fi; the page says that the panel then shows the code to add it with in Home Assistant (`tools/test_page_session.js`)
- exactly one page of the site installs boards, at `install/` and, byte for byte, under the unlisted slug; a second page or script that carries a flasher or sends a board its setup fails the site check (`tools/sitecheck.py`, `tools/test_sitecheck.py`, `tools/test_mksite.py`)
- a broker of one's own is typed, or an install link pasted, in the panel's own Wi-Fi portal (`panel/main/panel_wifi.c`), never on the page; a `pass` never appears in a URL, a log line or the page's saved state
- a broker that refuses the credentials is named as refused on the glass, a refused `dn/ctrl` subscription as `broker refused: control topic`, never `mqtt up` (unseen live)
- an install link of a released Home Assistant integration (`/install/#t=...`, a broker login in its fragment) opens the page like any visit: the fragment is dropped unread, and nothing it carries is shown, stored, logged, sent or kept in the evidence record (`tools/test_page_session.js`; in Chromium, owner flow T10)
- the Wi-Fi details card (WEB-57) lists the networks the panel itself hears (`wifi scan`), strongest first, and a failed join shows the panel's own reason ("wrong password") on the Wi-Fi step, retried in place
- before a server document the glass shows one family of setup screens, each following where the connection is; with no server it names what is missing and the way out on the same screen: no address names Settings, a network shows Not paired yet, Displays, Panels and a Pair key (`test_lumilang_remote.c`, `test_mqtt_link_refused.c`, `plugin/host/scenarios/setup-pair.yml`, `setup-no-wifi.yml`)
- a paired panel whose Home Assistant did not answer its dial asks again after 1 s, then 4 s, 10 s and every 20 s, so a server that is back after a few seconds is on the glass within seconds of its return and not after a fixed 20 s; after a refused login it asks only every 20 s, so a removed panel is not shut out (SEC-36) (`test_mqtt_link_redial.c`; QEMU against a real Home Assistant held for 10, 12, 15, 25 and 60 s: times in the pull request)
- every wait is named with its bound on the page ("Joining Wi-Fi, up to 60 s"); an update keeps Wi-Fi and broker (WEB-4)
- the page asks search engines not to index it until its listing is decided (WEB-1), and nothing published on Pages carries a credential: no NVS image is published, and a manifest's `nvs` entry is an offset and a size
- the page offers a channel, Production (default) or Dev, and says that a Dev board accepts lab and dev builds and that switching its key later needs USB; Dev flashes the dev-signed image, Production the release-signed one (OTA-2)
- a `setup` line may carry `ssid=` and `pass=` (percent-encoded UTF-8): both land in NVS `wifi` with the configuration, one restart; an invalid SSID or pass, or `pass=` without `ssid=`, refuses the whole line with what, why and fix; a line without them leaves stored credentials alone; no reply, log or crash report carries the pass (`test_setup_door.c`, `qemu_setup_door.py`)
- the door takes `setup` whenever the panel runs: `id=` replaces the board configuration, otherwise only the named fields change on the stored one (refused when none is stored); an unknown key, malformed value or configuration the next boot would refuse changes nothing and answers what, why and fix; success names what changed, `pass=***`, and restarts (`test_setup_door.c`)
- the serial door adds `ident pub`, `ident sign enroll <challenge>` and `ident cert set`; `ident sign` signs only the enrollment label, and no verb prints private-key bytes (host test with SEC-10)
- the `setup` line's fields are the ones panel_setup.c parses, an rgb board's DMA guards (`rgbrst=`, `bb=`, HW-31) among them, and tools/nvsimage.js writes the same keys in the same order for a one-go install (`tools/test_page.js`)
- a Wi-Fi password typed on the flashing page goes only to the board: into the NVS image built in that tab, or as `setup ssid= pass=` in the Wi-Fi step (WEB-57); never to a server or storage, masked in the log, and the field emptied once sent (`tools/test_page_wifi.js`)
- the serial door reads both wires a board may have: UART0 and, on every chip with a USB Serial/JTAG block (`SOC_USB_SERIAL_JTAG_SUPPORTED`: C3, S3, P4), that port, so a board whose USB-C is the chip's own port takes the page's `setup` line (`panel/main/panel_setup.c`); hypothesis: on a C3, not yet seen on a board

## note

Harder to undo: the serial-door key names for Wi-Fi and broker are a contract
every flasher and panel must honour. Verbs: `wifi <ssid> <pass>`,
`setup ... ssid=<%XX> pass=<%XX>` and `keep get|set|secret|erase <plugin>
<key> [value]`. A refused CONNECT reaches the page as
esp-mqtt's `Connection refused` line (QEMU). lumilang-ha `docs/api.md` section 2 defines
the install link; only the panel's own portal reads one. Integration 0.4.0 adds a panel by its code (PROV-2, SEC-36). The claim rides a non-retained `up/announce` until Home Assistant
publishes `dn/claim`, then is erased, never printed; a `dn/login` before it replaces its password. HA-63 allows `ws://`,
`wss://` and `uri2`; WEB-27 owns which stage a missing link stopped at.
