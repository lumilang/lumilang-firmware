# Flashing and detect page: specification

Scope: `tools/mksite.py` (page `index.html`, the same bytes at `install/index.html`), `tools/fpflow.js`, `fpqueue.js`, `nvsimage.js`, `tools/i18n/*`. Tests: `tools/pageharness.js`, `tools/test_page*.js`, `tools/simulated_owner.js`. The `--debug` console is not specified here; its inspector is WEB-56 (`tools/inspector.js`; `node tools/inspector_layout.js` checks 400 and 1280 px in a lab browser). `node tools/test_page_cards.js --browser` checks the card geometry the same way. Marks: **O** observed in code or test, **D** decision, **I** inferred. `PENDING` = in flight, not on main.

| Topic | Where |
|---|---|
| Flows | §1 |
| States, primary action, i18n key | §2 |
| Constants | §3 |
| Web Serial | §4 |
| esptool-js and write plans | §5 |
| Manifests | §6 |
| Probe protocol | §7 |
| API calls | §8 |
| Remembered boards, storage, privacy | §9 |
| Consent, naming, never-list | §10 |
| Accessibility, layout, language | §11 |
| The address and old links | §12 |
| Conformance | §13 |
| UNSPECIFIED / PENDING | §14 |
| Cards (WEB-58..60; shell built, steps PENDING) | §16 |
| One step, one decision (WEB-82) | §17 |

## 1. Flows

**Connect (O).** Needs Web Serial in a secure context, else one card "This page needs Chrome or Edge" with a copy-address button. `choosePort` reuses a granted port when it is the held one or the only granted port of the same USB device; otherwise it shows the chooser. A cancelled chooser offers "Choose the port" and "The list was empty". A port that will not open (`NetworkError`, `InvalidStateError`) shows "Another program is using this port". Opening sends `setSignals(DTR=0, RTS=0)`.

**Detect (O, D-130/134).** Start detection opens the port and sends `hello` every 500 ms for 6 s (progress "looking for a running probe"). `probe` continues (a restart, or the first press on a port granted before a reload, shows the probe card first); `busy` (stopped on a question) restarts the probe; no answer flashes the probe. The probe then reads the fingerprint sections silicon, pins, decay or race, i2c. The page posts them, asks the service for the next step and carries it out. Nothing is installed before the probe has passed.

**Consent step (O, D-134/140/141).** A step that drives pins waits behind a card naming the candidate board. One consent per board; the button names the step: Test this board, Test background light, Find background light, Test the display, Test touch. A weak candidate makes "Not this board" the primary button. The pins sit in a closed disclosure. A lamp step with `blink=` says the screen backlight pins blink for a few seconds, and its question offers It blinks, It is dark, It is lit but steady, Show me again and I don't know (WEB-62). Only `i2cscan` runs without consent. Service text is never printed.

**Touch (O; WEB-61, HW-107, SRV-62).** Before the confirm step the service may ask `step.ask.touch` (yes, no, I don't know; own words, one card) and then name a `touch` step; the page announces `step_ask`, `step_touch` and `step_touch_issue`. The question and the `touch_issue` card (conflict, cannot be checked; WEB-77, SRV-77) list what the touch-pin scan found as controllers it could be, never as identified. The touch step waits behind the candidate's consent (button Test touch), then one card, fixed layout (header "Tap the green square.", a diagram of the four corners and "N of 4 done" with the corner the square is at now, no action while the probe waits 20 s per mark; WEB-100). A tap off the square (the probe's `{t:"tap",hit:false,x,y,w,h}` line) shows "Missed - tap right on the square." and a dot where it landed in the corner diagram; the count moves only when the next square is drawn (HW-107). The probe's `{t:"touch",outcome,cause,hits:[{id,hit,x,y,dx,dy,misses,raw_x,raw_y}],reach,corrected}` line decides: only passed goes on; a passed record with `corrected:{tswap_xy,tmirror_x,tmirror_y}` (the taps fit another orientation, INS-6) shows "Touch was mirrored - corrected." and goes on with Continue, the setup line carrying those touch-only keys. Every other result is an error card (WEB-75): untestable or silent says "Touch could not be checked on this board" and that this blocks the confirmation, a failure counts the marks hit. It offers Try again (not for `no_driver` or `e_paper`, where a retry cannot differ), This board has no touch (posts answer `touch` = `no`), and the links Not this board (a cancelled attempt, the next candidate) and, for those two causes, Ask for support (WEB-82); Stop is the shell's. No `test` line is posted and an untestable record is no touch verdict. After a passed SPI test the setup line carries `tctrl=XPT2046 tcs tmiso` (tirq as the line already names it). The result record names marks by id with the id hit and the raw counts, so a colour-patch tap test reuses the card.

**Display id (HW-112, SRV-73).** The page announces `step_display_id`; the service may then name a `draw` step whose commands are the staged map and `display_id`, run under the candidate's draw consent (DEC-172). The probe's `{t:"tid"}` line ends the command and goes to the service with the others.

**Button listen (O; WEB-73, HW-117).** With a probe attached, a leading candidate whose setup line names an SSD168* or UC81* controller (or the answer `tech` = `epaper`) gets one card, `listen`, at the first non-ask step, before any consent or drive: "Press every button or turn the knob once; BOOT is fine, and RESET is handled", each pin as it arrives ("pin 14"), Done and There are none, no timeout. The page sends `listen pins=auto ms=4000` and again after each closing `listen` line. A restart (the probe's `board` or `state` line, or the ROM banner) shows "That was RESET, press the others", keeps the pins, asks `hello` every 500 ms and listens again on its answer; a link that dropped is the existing reattach (`!sync`, the `state` line). A probe that refuses the command (`unknown command`, `listen refused`, a panel up) ends the card. The result is the trace row `{t:"buttons", buttons:[pins], encoder:[[a,b]], none, unavailable, reset}` among the probe lines; the identify record has no field for it (the service's `knownRecord` does not know `buttons`), so nothing else is sent. One card per run.

**Confirm the setup (O; HW-73, WEB-24, WEB-34, SRV-29).** After the setup line is applied the panel asks and the page draws the glass card (`confirm.touch` four corners, `.keys`, or `.digits` typed here) from the panel's `confirm` lines; the panel reverts after 3 misses, 3 wrong digit pairs or the countdown running out (60 s at a first start, else 30 s; HW-73), and the page waits 25 s for a first line (a panel from before HW-73 falls through to the proof). `kept` ends the check with no proof card, whatever proof the outcome returned (WEB-25); only a panel that never asks reaches the card, where the person scans a code the service gave, types the digits or skips; typed wrong digits have no limit on the page (UNSPECIFIED). A board without touch shows a large code, corner marks and a dither strip (e-paper: one refresh, 45 s); the page takes the code typed (a board with keys also a key press) and offers `confirm.skip` (`screen skip`, kept unverified, no second check) and, after a revert, `confirm.anyway` (HW-106); a panel that never asks is `unverifiable`, said in the log. The card and the proof's mirror answer also offer a link, "The text is mirrored or turned" (WEB-91): seven sample letters, one pick, then the whole line goes again with `swap_xy`, `mirror_x` and `mirror_y` corrected and the panel asks again, three times at most, each named in Details. The detection's `draw.letter` question (probe hello `letter`) and the probe-first install's last picture use the same samples; a probe without `letter` is asked the corner square. The server side is lumilang-fleet-api `contract/setups.md`, "Confirming a setup on the glass".

**Flash (O, D-145).** From the moment a board is chosen or detected its likely parts download in the background, never as progress. Press Install or Update: the page reaches the ROM loader and measures chip, flash and PSRAM, asks "Use this board" only when the press does not already answer (chip and flash class match, button announced the settings fate), waits for any part still missing, size-checks every part, then writes, shows progress and hard-resets. A failed download is told then, with Try again. A retry builds a new loader and keeps the downloaded parts.

**Handover and retry after reset (O).** The flasher lets go; the page polls `getPorts` for up to 20 s and opens the port. On an adapter known to ignore DTR/RTS it asks for the RESET button; otherwise it pulses RTS 250 ms and watches 3 s for any line, then tries the USB-Serial-JTAG sequence, then asks for the button. It sends `!sync` every 2 s, up to 8 times. Only a port the browser lists now is opened, never the object from before a re-enumeration. On an Espressif native-USB port the page sends no pulse of its own after the flasher's reset and listens. Open waits 8 s (an open that lands late is closed), setSignals, close and cancel 3 s; none can hold the page. A lost port is polled for 60 s, a failed takeback for 20 s; then a card offers "Try again" and "Choose another port" (the takeback card says "Another program" only when a listed port will not open), and a `connect` event runs the card's retry by itself.

**Reload with a running probe (O).** The first Start detection after a reload (a granted port reused) asks `hello` for 6 s, so a chip silent for 1.5 s after the open reset is still asked, and shows the restart card: a current build gets Continue first, an older one the flash first. Only silence is flashed. A `state` that names an open question, seen by a page that did not start the run, resets the probe (DEC-158); the page then begins a new run and never joins.

**Remembered board (D-136, DEC-152).** A probe run never reads a remembered pick, the saved-board list, earlier setups or an undelivered record: none changes a card, ranking, a test or a request. The saved-board list ("Boards you have set up") and the `df.identify` list stay for the person to send, copy, export and delete.

**Channel (O; WEB-94).** Behind the safety card's Details, when a dev build is published, a person picks Production (checked) or Dev, with the line that a Dev board accepts lab and dev builds and that switching later needs USB. Dev flashes the probe alone, then writes the detected board's dev image (`install-<id>-dev.json`) in the one write after the pass, as a probe with no room for the panel does (DEC-145); a board with no dev image says so and gets the release one. The pick lives in page memory only: the safety card opening resets it to Production, and a reload does too. `tools/test_page_channel.js`.

**Details and Copy details (O; WEB-93).** From a run's first card the page's Details (`#flashDetails`, under the card) hold one English report: versions, manifests and channel, chip and the last three bytes of the MAC, each i2c scan with its outcome and addresses, the ranked candidates with their source (the shortlist's own reason, never an AI's), the board named and how, the questions asked and the answers given, touch and screen outcomes, and the last 50 log lines. Copy details copies that text; a missing or refusing clipboard opens the Details with the text selected. The Wi-Fi password is masked as each log line is taken, credential lines (`setup`, `wifi`, `mqtt`, `keep`, `ident`) are dropped, and an address, serial number or a key named like a secret is masked in the whole text. Card parts and status lines are written only when their content changed, and the Details are not rewritten over a selection held in them. `tools/test_page_details.js`; `node tools/test_page_cards.js --browser` selects text in headless Chromium.

## 2. States: visible heading, one primary action

Language: `navigator.language` starting `de` selects German, else English (§11). Strings marked `EN-only` are hard-coded English (§14). Progress block `data-state` is idle, working (status.preparing, writing, probing, or status.step while the service names the next step, drawn after 400 ms and marked `data-step`) or waiting (status.waiting); waiting hides the bar and wins over working.

| State | Heading (key) | Primary action |
|---|---|---|
| list | search and filters, no board count; six boards, the rest behind `list.more` | pick a board, or the large `detect.open` button below it |
| no browser support | "This page needs Chrome or Edge" EN-only | Copy this page's address |
| board card | board name | Install on this board (`flash.install.button`); Update is a second `.btn` of equal weight |
| detect panel idle | `detect.head` | Start detection (`choice.identify`) |
| port chooser | "Choose the board in the window" EN-only | the browser chooser |
| port refused | "No port was chosen" EN-only | Choose the port |
| port busy | "Another program is using this port" EN-only | Try again |
| restart card, current | `probe.card.is.current` | `probe.card.continue` |
| restart card, older | `probe.card.is.older` | `probe.card.current` (flash) |
| confirm board | `flash.confirm` | `flash.use` (`flash.anyway` if smaller) |
| declined | `flash.declined` | `flash.another` |
| preparing, writing | `status.*` | none, controls disabled |
| write failed | `flash.stopped`, `flash.firstblock`, `flash.lost` | `flash.again` |
| chip silent | "Hold BOOT, tap RESET" EN-only | Done, try again |
| link retry, gone | "lost the port", "went off the cable" EN-only | none (automatic) |
| waiting for RESET | "Press the RESET button" EN-only | I pressed it |
| probe silent | "The board does not answer" EN-only | none (text says RESET) |
| reading fingerprint | `status.reading` | none |
| consent | `loop.candidate`, `loop.possibly` | step button; weak: `consent.no` |
| probe question | the question | first option |
| passed candidate | `loop.candidate` | `loop.install`, or `loop.apply` with `loop.apply.note` when the panel is already beside the probe |
| not passed | `loop.notpassed` | `loop.no` |
| not drawn (`probe_draws` false) | `loop.notdrawn` | `loop.no` |
| test consent, failed | `test.head`, `test.failed` | `consent.try`, `test.again` |
| not found | `loop.notfound` | none primary (§14) |
| not recognised | `notrec.head`, with a finding `notrec.found` | none primary (kept for WEB-70's support request); secondary `notrec.help` |
| service or gate down | `loop.down`, `gate.closed` | `loop.again`, `gate.again` |
| glass confirm | `confirm.touch`, `.keys`, `.digits` | `confirm.skip`, `confirm.nothing`; digits: `proof.check` |
| screen proof | `proof.qr`, `proof.digits` | `proof.scanned`, `proof.check` |
| screen failed | `fail.head` | Try again |
| contribute | `contrib.head` | `contrib.send` (off until the licence box is ticked) |

Phases in `S.phase` (not drawn): ready, flashProbe, handover, probing, flashPanel, handback, sending, complete. Link: idle, live, retry, gone. Busy: preparing, writing, testing, null.

## 3. Constants

Baud 115200, buffer 8192. Reset hold 250 ms; boot evidence 3 s; sync every 2 s, 8 tries; `hello` every 500 ms for 6 s; relink 60 s; port takeback 20 s; panel announce wait 9 s with `id` every 3 s, then an error with Listen again, Send and Stop (WEB-75); settings sent and unanswered 15 s, then an error with Send again and Stop; settings go by themselves only to a board whose address was read, else Send waits for the press (WEB-115). Section waits: silicon 12, pins 15, decay 30, race 15, i2c 15 s. Probe step: hold plus 30 s. Glass fallback 25 s. Part download retry 0.5, 1.5, 4 s (Retry-After wins, capped 30 s); run limit 32 MiB. Queue retry min(300 s, 15 s doubling). Console line 95 characters. Log 1,000,000 characters, 1200 probe lines held, 600 per post. Service 429 waits Retry-After, default 60 s.

## 4. Web Serial

Firefox gets the browser card with its own reason (`page.browser.firefox`, display-fleet#548): its Web Serial fails esptool's reset and sync. `requestPort`, `getPorts`, `open({baudRate:115200,bufferSize:8192})`, `setSignals`, `close`; events `disconnect` (accelerator only) and `connect` (only while link is gone). Read failure is the loss signal. The port signature is `vendor:product`; two Espressif products (0x303a) are the same device, since native USB changes product id on reset. The signature is kept in sessionStorage `LumiLang:port-sig`. The ordinary pulse is DTR=0/RTS=0, RTS=1, hold, RTS=0. The fallback sequence is eight signal steps ending EN released, IO0 high. An adapter whose resets did nothing is remembered under `LumiLang:noreset` and cleared when a reset is seen to work. All signal refusals are logged once. During a write the page does not hold the port; `disconnect` then reports "interrupted" (writing) or "unplugged" (before).

## 5. esptool-js 0.7.0 and write plans

`ESPLoader` over `Transport`, 115200, default stub, `loader.main()`; a stub left running sets `IS_STUB = true` (the library does not). Flash measured as min(JEDEC id, eFuse code) (C3, S3); PSRAM from the S3 eFuse. `writeFlash` uses flashMode, freq, size `keep`, `compress`, then `hard_reset`. A transport disconnect always runs.

| Plan | Parts | Erase | Settings |
|---|---|---|---|
| Install, board named | board's own class (largest `flashMb` <= measured, PSRAM mode fits) plus NVS image part | data partitions | replaced |
| Install, tested board, room for both | `first-manifest` build in the same panel directory, no NVS | data partitions | erased |
| Install, tested, no room | probe alone, then the panel (second write, same confirmation) | data partitions | erased |
| Detect, probe not answering | largest first build <= flash, else probe alone | none | kept if combined, else replaced |
| Update | panel parts that fit an app slot or otadata only; refused if any part overlaps NVS or a data partition, or the build has no table, or the board's own table (read at 0x8000) differs from the build's or cannot be read (card: full install, erases settings) | none | kept |

"Data partitions": every data partition of the build's table that no part covers whole is written blank (0xff) in the same write, app slots are left as they are; a build with no table, or a part covering a data partition in part, falls back to erase-all. A wrong chip, no fitting image or a build with no NVS slot writes nothing. The erase checkbox is debug-only (§14). esptool-js and `yaml` come from the site's `third-party/` at their pins (`tools/deps/`); the page's policy runs only those and its own inline scripts (SEC-34).

## 6. Manifests

`panel-manifest.json`, `panel-dev-manifest.json`, `probe-manifest.json`, `first-manifest.json`: `{name, version, new_install_prompt_erase:true, new_install_improv_wait_time:0, builds[]}`. `install-<id>[-dev].json` adds `classes[]`. Build: `{chipFamily, parts[{path,offset,bytes,sha256}], nvs{offset,size,refused?}, table[{label,type,subtype,offset,size}], class?, flashMb, psram[], flash?}`. Every part carries its sha256; a download whose size or sha256 differs is refused before any write and not retried (`flash.download.hash`). The page picks by chip, then measured flash, then PSRAM; the board file's `mcu.image_class` breaks ties.

## 7. Probe protocol

Lines end `\n`; JSON lines have `t`. Page sends: `!sync`, `hello`, `fingerprint <section>`, `lamp map ...`, step commands, `@<seq> <answer>`, `setup ...`, `boot panel`, `id`, `proof`, `screen ...`. Receives: `state{phase,asking,safe_mode}`, `ask{id,seq,q,opts}`, `hello{fwk,build,fw}`, `fp`, `board`, `panel`, `confirm`, `screen`, `err`. A `!sync` repeats the open question and is never an answer. A probe stopped on a question answers `hello` with `not one of the options`. Older probes answer `unknown command` (page treats as unsupported). Setup passwords are masked in the log.

## 8. API (all `credentials:omit`, CORS; no service means local pick only)

`--identify-api` is an https origin or a path on the page's own origin (`/api/setup` on lumilang.ai). Every setup line the service sends (candidate or step) passes the panel's own grammar (`BoardSetup.parseLine`) whole, or none of it reaches the board (SEC-33).

- `GET /v1/boards?fields=index` revalidated by ETag; `GET /v1/health` gives `{ok,decay}`.
- `POST /v1/boards/{id}/setup` `{client:{kind:'page'}}` gives `{setup,source,experimental}`.
- `POST /v1/identify` creates the session (201, or 200 for a repeat of `client_id`); an older service rejecting `client_id` gets one retry without it.
- `POST /v1/identify/{id}/answers|outcome|probe`; `DELETE /v1/identify/{id}`; `POST /v1/setups`; `POST /v1/setups/{id}/evidence`.
- `POST /v1/setups/{id}/candidates` `{client,share,probe,attempts,stay}` gives candidates and the next `step`.
- `POST /v1/screen-reports`; `POST /v1/identify/{id}/contribution` (multipart).
- `POST /v1/evidence-reports` (WEB-102, SRV-116): what the ROM-loader session read before it chose an image, once per session, not awaited; `tools/evidence.js`.
- Errors: 429 waits; 4xx on soft calls return `rejected`; other failures raise one notice. The queue in IndexedDB `df.fp` redelivers.
- Cloud enrolment: the page has none (O); the local path needs no account.

## 9. Memory and privacy

`localStorage LumiLang:board:<mac>` plus `LumiLang:index` (record `{mac,chip,board_id,preset,presetLine,probed_at,config}`, read only by the saved-board list, never by a probe run); `LumiLang:noreset` and `LumiLang:flash-baud:<vid>:<pid>` (transport quirks of the USB bridge: no card, ranking or test reads them; a failure after the baud was raised stores 115200 before the card shows, and only a person's press ever starts the next write, as "Try again slowly"); `LumiLang:board-index`; the channel pick and the Details report are never stored; `df.identify` (session id, key, delete token); sessionStorage port signature. Picked means `preset` and no `probed_at`. No expiry on the page (server keeps 90 days). MAC never leaves: dropped from posted lines, replaced in logs. Wi-Fi password never stored or logged; it goes to the board only, in the install's NVS image or as the Wi-Fi step's `setup ssid= pass=` line (WEB-57). Opt-out box stops screen reports and the evidence report. The evidence report (WEB-102) holds the board's boot text (credential-shaped lines dropped, MAC and IP addresses and network names masked), partition table, otadata, the app slots' first 0x120 bytes and NVS as keys with type, length and a 4-byte hash; the value stays only for the panel's own namespaces (`setuprvt`, `panelcfg`, `panelprev`, `ota`) and never under a credential's key, and Wi-Fi and identity keep none. The board key is the sha256 of the MAC, never the MAC.

## 10. Rules

D-134 consent per candidate; D-140 one consent per board, step-named buttons; D-141 no raw service text; D-145 press as confirmation; D-130 no install before a pass; D-136 every install starts with the probe. The page never calls an AI provider (a failed AI source is one line beside the card, WEB-75), never drives pins without consent, never writes outside a confirmed run, never writes a line holding a control character, and refuses an outside setup line that holds a network, a MAC or a person's choice (SEC-33).

## 11. Accessibility, layout, language

Status sentence, banner and card name are live regions; tooltip opens on hover, focus, tap, closes on Escape; a consent card focuses its primary button. One card fills the screen at every width (§16). `prefers-reduced-motion` stops bar, sweep and card fade. No language switch.

## 12. The address and old links

One install page (WEB-16): `sitecheck.py` refuses a second. `?board=<id>` opens that board's card once the list arrived. `#identify` opens detection. Any other fragment is dropped unread before anything can log, keep or send the address: links of Home Assistant integration 0.3.0 (`#t=`) carry a broker login there. The panel joins with the code it shows.

## 13. Conformance

What the page, the probe and the flash must be able to do, as numbered assertions with the test behind each: `probe/CAPABILITIES.md` (WEB-99).

| Rule | Proof |
|---|---|
| list, offline | test_page.js |
| busy lock, interrupted | test_page_busy.js |
| restart card | test_page_card.js |
| first flash | test_page_first.js |
| erase only after confirm | test_page_gate.js |
| one primary, no service text | test_page_onestep.js |
| port reuse | test_page_port.js |
| download retry | test_page_prefetch.js |
| no counts, short list, Detect button, background download, next-step indicator | test_page_calm.js |
| press as confirmation | test_page_press.js |
| probe-first install | test_page_probefirst.js |
| progress text | test_page_progress.js |
| update guard | test_page_update.js |
| identify, consent, proof | test_page_fp.js |
| owner ground truth | simulated_owner.js |
| card stack, focus, live region | test_page_cards.js |
| every state: one step, one callout, two buttons, nothing impossible | test_page_steps.js |
| card geometry at 400 and 1280 px, reduced motion | `node tools/test_page_cards.js --browser` (lab) |
| i18n key parity, aria | UNTESTED |

## 14. UNSPECIFIED and PENDING

1. MISMATCH: some banners are still hard-coded English; only `fingerprint.*.json` keys translate (the handover, relink and "said" lines now do).
2. MISMATCH: "detected" memory text exists but only picked boards are stored (mksite.py:3117); the erase box exists only with `--debug` (mksite.py:2758).
3. UNSPECIFIED: board card has two equal buttons, and not-found and probe-silent cards have no primary action.
4. UNSPECIFIED: expiry of remembered boards, manual language choice.
5. PENDING: req-session-page register PR (no page change).
6. UNSPECIFIED: a board chosen from the list (WEB-24's probe-first install) runs the stripes, the four fills (blue, white, red, green) and `corner` only and no touch test; the four colours the person names are placed on a flag by the same table as the service (WEB-78), and fewer than three agreements fails the test; only the identify loop runs the touch step (WEB-61), so a picked board reports no success (a missing verdict is unknown, never kept).
7. UNVERIFIED on glass: the native-USB handover (no second reset) and the 6 s `hello`.
8. UNVERIFIED on a board: the dev image written after a probe-only first flash (WEB-94); the Details report and its selection in the browser of the person who met the fault (WEB-93, host tests and headless Chromium only).

## 15. Backtesting

Page flows are replayed against recorded real sessions (DEC-150): `python3 tools/e2e_identify.py --replay` makes a recorded real-board console (DEV session 35984978, an ESP32 classic, from lumilang-tools' `fixtures/golden/`) the serial port of the page harness (`tools/pageharness.js`). A flow, timeout or text rule that depends on probe timing or answers is set or changed with a backtest report: sample size, units per model (one unit is not a model), before/after numbers. QEMU readings are not real data. Recordings used to set a rule are not the only ones it is judged on: hold some out. `tools/simulated_owner.js` simulates the owner and is used only where no recording covers the flow, and the PR says so.

Confidence (DEC-150): each backtested decision names the real data it was judged on and its size (records, units, models), what that supports and what it cannot, and one label: `backtested-real` (enough real data, held out), `backtested-thin` (real but few units or models) or `simulated-only` (no real record). Thin and simulated-only stay marked until more data exists, and the entry names the cheapest next measurement that would raise it.


## 16. Cards (WEB-58, WEB-59, WEB-60, WEB-69, WEB-73; DEC-157, DEC-152, DEC-158)

One step, one card; all are full-screen. **Built (O):** `#cards` holds board selection (`select`) and the side card, named `board`, `notice`, or a run's card: `detect` (2), `probing` (3), `ask` (4, one per question), `look` (a probe question with a preview: lamp, draw), `touch`, `listen` (e-paper only), `offer` (5, consent and confirm), `none` (no board to offer) and `test` (a chosen board's screen test). A run's card draws through one call: heading, summary strip, body, and its buttons in the slots. **PENDING:** cards 6 to 10 (flash plan, flashing, Wi-Fi, screen check, done) still draw in the board card.

| # | Card |
|---|---|
| 1 | Board selection (search without a count, compact firmware list, large "Detect my board") |
| 2 | Probe consent and safety |
| 3 | Probe running |
| 4 | Ask (one per question) |
| 5 | Candidate and confirm ("Use this board" at once; firmware prefetch runs behind it) |
| 6 | Flash plan |
| 7 | Flashing |
| 8a | Wi-Fi offer, optional (WEB-57) |
| 8b | Wi-Fi details (WEB-57) |
| 9 | Screen and touch check |
| 10 | Done or failed |

**Full-screen** means the card covers most of the viewport, shows one step, a quiet Back or Cancel link and nothing else scrolling in.

**Wi-Fi (WEB-57).** Card 8a has one primary button, "Connect to Wi-Fi" (English and German), and a quiet Skip link with one line: without Wi-Fi the panel shows its own screen. Pressing it opens card 8b: network name, password, one short line under the password (it goes from this tab over the cable to the board), one button "Connect", Skip. Neither card has a status line, a second "on the device" path, an install button, an explanation block or an Advanced disclosure. The install button lives only on the flash-plan card (6). Credential handling is unchanged: cable only, never a server.

**Transitions.** Only a choice or a press moves to the next card; during a run the run's next step (a question, an offer, the probing card) replaces the card the press left. On a run's card Back reads Stop: it ends the run and returns to board selection (default; open to the owner). A reload or new page session never resumes a card of an earlier run and never joins a probe run in progress: it ends the run and starts at the first card (DEC-152, DEC-158). A flashing in progress (port handover) is not a probe run and continues. A run starts clean, with no remembered pick or earlier-run state in its cards. This replaces the restart card of §1 "Reload with a running probe" once built. The change fades 150 ms; under `prefers-reduced-motion` it is instant.

**Layout contract** (nothing shifts):
- A card is header (heading and summary strip), body, action area. The action area has a reserved height with fixed slots: primary, secondary, link, grid cells whose size never follows their content (one row; three stacked rows at 600 px and below).
- A button that does not apply is `visibility:hidden` or `disabled`, never removed.
- A question's options sit in a fixed grid sized for its options.
- The working indicator (WEB-44) has a reserved slot; it appears only after about 400 ms.
- After first paint no element above the buttons changes height except by the card change.

**Information budget (WEB-69).** Per card: a heading of at most 8 words; a summary strip of at most 2 lines (the board in question unless the heading names it, then the owner's answers in the page's words; no pins, chip, versions, scores, counts or percentages); at most 2 sentences and 35 words of body text; the step's own controls, at most 3 in the body outside an answer grid; at most one Details disclosure, closed; the primary, secondary and link slots and Back. The safety card has 3 bullets and one lead sentence instead of the 2 sentences (WEB-76 keeps a five-sentence note there on purpose, issue 2449; the check strip and the note show only before the press, Start detection is the card's centre). An observe-and-answer card (lamp, draw bars, draw corner) draws a preview of what the probe showed with one sentence, and every answer is a button of a fixed grid that is not counted; its bar holds only I don't know and Stop. The page's own Details (the report, WEB-93) sit under the card and are not counted against it. Pins, where the probe is written and what identification records sit behind Details; service notes and AI reasons are never shown (DEC-141). A finished card leaves nothing visible on the next; "My setups" and the footer show only on board selection.

**Directions first (O; WEB-100).** On a card where the person acts (ask, look, touch, listen, offer, test) and on the glass confirm, the step's own body is the first block of the card in the page, and the bar, its message, the time left, "do not unplug" and Details follow it, quieter: no bar, one muted line each, the unplug note as a note and not a box. The first flash's write line sits inside Details. A card says the action first, in one sentence; the touch card's heading is that sentence (at most 8 words, 1.9rem, 1.6rem on a phone, wrapping, the header growing with it) over a corner diagram of 176 px and a count larger than the hints and its body shows the four corners, filled in as the probe's `note` lines report each square ("N of 4 done", "Green square at the top left of the board"). The resistive hint shows only when the `touch` command names the SPI bus or a resistive controller (XPT2046, STMPE610, ADS7846, TSC2046, TSC2007, NS2009, AR1021); after 10 s without a new square one line says to press firmly and tap the board, not the page. The draw questions begin with what to answer and keep the colour or place the screen should show after it. Audit of the cards: the touch card (rewritten), the fills, bars, stripes, letter and corner questions (reordered), the glass confirm (its time left is a muted span after the instruction), the safety and consent cards (unchanged: their body is the consent), the lamp and the button-listen cards (already led with the action; only their order in the page changed).

**Colour questions (O; WEB-88).** A colour answer is a button in that colour with its name as text (`data-colour`, `data-value`), ordered blue, yellow, white, black, cyan, magenta, grey, red, green; the swatches are the `--swatch` rules in `mksite.py`, and `node tools/test_page_colours.js` keeps them apart under protanopia, deuteranopia and tritanopia (`tools/colourblind.js A B` prints the difference of two colours). The service's `draw bars` question is three cards, answered as one probe value: stripes seen, the third bar (blue), the right bar (white); a pair that fits no row is `garbled`.

**Phone and focus.** At 400 px a card is one column and the action area sits at the bottom. On a card change focus moves to the new card's first control, which is the primary button when there is one; Tab order is header, body, actions, link; the change is announced by the live region.

**Outside cards.** Only the debug build's log inspector (WEB-56). Proof: `tools/test_page_cards.js` lists the card at each step of a harness run, the slots, the summary and the focus; `--browser` measures header, body, action area and slots before and after each step, replays every run card against the budget and the card before it, and fails on a removed button, a third sentence and safety text left visible.

## 17. One step, one decision (WEB-82)

The rule, for every screen of the install page (decided 2026-10-19):

1. **One step.** The screen shows the current step only. A finished step is at most one summary line or hidden, never repeated in full; a later step is not visible; what the last step showed is hidden now.
2. **One callout.** At most one error, warning or notice shows at a time, error over warning over notice. The others merge into it or sit behind a fold. A callout that applies replaces the stale content it contradicts.
3. **Two buttons.** At most two buttons per step: one primary, one secondary. More actions go behind Advanced or become a link. A choice's inputs (multi-select, radio, picker items, an answer grid) are not buttons. A destructive action is never the primary and never shares a row with it. Exception (DEC-145): the board card keeps Install and Update as two rows of equal weight, Install saying beside it that it replaces everything on the board.
4. **No impossible action.** An action the state cannot perform is not offered (hidden, or disabled with its reason; never removed, WEB-59). A waiting state names what it awaits and has one way out. A wait the page ends by itself also shows what is left of it (`#progLeft`, `timeLeft()`), and a question waiting on the person shows none.

**How the page applies it (O).** `S.view` is the one value: plan, work, send, wifi or check. Each block of the side card carries `data-view` (the steps it may show in); `drawView()` in `tools/mksite.py` is the only code that hides them (`data-vh`). Writers move the step with `enter()`: `openCard` plan, `setBusy`, the handovers and `listenForPanel` work, `showResult` send, the Wi-Fi step wifi, the glass confirm and proof check. `banner()` is the one callout: a warning with its own button is the whole card (progress hidden, focus on its button, scrolled to its top); a warning without one falls back to its step's home (work to plan), where the next action is; a notice shows beside the step; in each case the step's own notes (`boardNote`, `sendNote`, `probeWarn`, `data-kind="notice"`) fold into it. Send is disabled with its reason while there is no port; the do-not-unplug note goes once the port is gone. With no Web Serial the board card shows the browser card in place of Install and Update. The card of a board that borrows the ILI9341 init shows one warning, which stands in for the unverified one (HW-162); the card of a declined board is a warning; the layout card's erasing install is its ghost button; the Wi-Fi card sits below Install, never between the two buttons; a refused flash size says so and does not blame the chip. The screen proof's fold opens when the page sends the proof, so the panel never shows a code whose answer is folded away; and when the glass kept the setting (corners, key or code), no proof is sent.

**Proof.** `node tools/test_page_steps.js` (also run by `test_page.js`) drives the matrix below on the harness and audits the visible blocks, notices and buttons; a failing state names R1 (a block of another step is visible), R2 (more than one callout), R3 (more than two buttons) or R4 (an offered action the state marks impossible, "waiting for your answer" with nothing asking, no enabled button or link). `tools/page-steps-baseline.json` lists the states allowed to break a rule, each with its reason; it only shrinks. The harness reads the markup's `data-*` and `hidden`; it has no CSS, so what a person sees is checked in a lab browser (`test_page_cards.js --browser`).

**State matrix (harness).** List: no board, board service down, search with no match. Board card: verified, unverified, not installable, no Web Serial. Port: chooser dismissed, blocked, held by another program. Write: preparing, "Use this board" asked, declined, chip silent, chip not identified, a part does not download, wrong chip, no image fits the flash, stops part-way, setup service down, update the table forbids. After the write: waiting for the panel, panel silent (Send on the owner's say-so), port gone and board silent, port gone while Send shows, another board announces, settings found on the board, settings written. Send: pressed, refused, another board, stored, no answer. Glass: confirm by touch, by code, Wi-Fi step, Wi-Fi refused, kept on the glass and the end (no proof is sent), and with no verdict the proof's digits and its QR code. Detection: before Start, a question, a candidate, no board matched, service down, probe flashed and silent.

