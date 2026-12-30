# panel/ — the control-channel verb surface

`@req PLG-13` (the mechanism), `@req LAB-13` (the channel is compiled in on
every backend, not only the bench). One line in, `@@`-prefixed lines out,
fed by the console UART on the bench (`sim_control.c`) or by a composed
transport plugin on a board (`cap_control_feed()` — MQTT's `dn/ctrl` topic
today, issue #437). This is the whole verb surface a set can offer; nothing
here is specific to what is on screen, and nothing not composed in is
present at all. No doc listed it before this file — grep the same call
sites (`cap_control_register(` and `panel/main/ctrl_channel.c`'s own
dispatch) if this has drifted.

A verb's own reply shape is what its owning file prints (`@@<WORD> {...}`
JSON, or a bare `@@OK`/`@@ERR`); this file names what a verb does and who
owns it, not its wire format.

## Core (`panel/main/ctrl_channel.c`, always present)

| verb | does |
|---|---|
| `ALIVE` | `@@HERE` — a bare connectivity echo, no plugin required. Was `PING`/`@@PONG` until `@req LAB-16`: that name collided with net-scan's own registered `PING <ip>` (a real network probe) and, matched before `cap_control_dispatch()` ever ran, made net-scan's verb permanently unreachable whenever both were composed. Renamed so the two no longer share a name — `PING <ip>` now reaches net-scan below |
| `TAP`/`DOWN`/`MOVE`/`UP`/`SWIPE` | inject a stroke that owns the pointer until LVGL has read its release, whatever the touch controller says (`ctrl_stroke.c`, `LAB-23`); `@@TAPEND press=1 release=1` follows the read; at most 6 queued, else `@@ERR stroke queue full`. A step that deletes a login, changes the server or the network, changes where updates come from or grants access (`panel/main/control_hand.c`) takes only a press by hand: a stroke from here that reaches one is refused, counted and said as `@@VERBHAND {"v":<verb>,"n":<count>}`, and every other tap works as before (`SEC-63`) |
| `NEXTAPP` | hand the screen to the next app in the composed set |
| `TREE` | dump the node tree on screen, with tap coordinates |
| `SCROLLTO`/`SCROLL` | scroll a node, by its id on the screen or a sheet, into view, or a scroller to a pixel offset |
| `PLUGLIST` | every plugin in this set plus what PluginFS holds beyond it, running or not |
| `PLUGSTART <id>`/`PLUGSTOP <id>` | start or stop one plugin without reflashing (`PLG-37`) |
| `PLUGRM <id>` | remove a plugin PluginFS holds (`PLG-12`) |
| `DEBUG <level>` | set the log level (`none`/`info`/`debug`/`verbose`) |
| `FOLLOW [HOLD\|RELEASE\|STABLE]` | report or change whether this image holds itself off the OTA manifest (`OTA-5`), or switch the update channel to Production once its manifest names an image for this panel; never to dev, which only Settings confirms (`OTA-18`). Answers `@@FOLLOW {version, held, dev, ch}` |
| `CHAIN [order]` | on a 4 MB chain-load table: store `src=url url=https://... [size= sha256= version=]` (or, PANEL_MQTT_OTA builds on an approved board only, `src=topic size= sha256= chunk=`) and restart into the loader, which fetches the image (`OTA-11`, `OTA-13`); bare `CHAIN` reports the layout and what the loader slot holds; refused while that is not the loader. The loader answers the same verb on `dn/ctrl` |
| `LOADER order` | on a chain-load table: write the loader from `src=url url= size= sha256= version= board=` into the loader slot, replacing the probe; never the running slot, never on probation, otadata untouched; `@@LOADER {"installing":V}`, then `chain: loader install:` lines (`OTA-15`) |
| `EPDVARIANT [proven\|tricolour]` | read or set the e-paper driver variant the next boot runs: the `epd` key `setup epd=` writes, same checks; refused on a board that declares no `epdopt` (`HW-46`, tri-colour unconfirmed on glass). Undo with `EPDVARIANT proven` then `RESTART` |
| `ROTATE [0\|90\|180\|270] [auto\|controller\|cpu\|ppa]` | the rotation on the glass, applied live and stored, as the settings row does; bare, the state. `@@ROTATE {rotation, by, result, refused, line}`; any other word refused and counted; the state is also in the retained `up/device` (`rotation`, `rotate_by`, `rotate_set`, `rotate_why`, `rotate_modes`) (`HW-70`, `UI-18`) |
| `MADCTL <hex byte>` | write the controller's register 0x36 raw, live, and log it: the glass test of whether a controller obeys MADCTL; the rotation is unchanged (`HW-70`) |
| `HOLD [seconds] [FORCE]` | a sleeping panel stays awake that long (30 minutes at most, 600 s bare, `HOLD 0` lets go); on a battery it is refused below 30 % and capped at 10 minutes unless `FORCE` (`PWR-1`, `PWR-4`) |
| `PPADEV [guard=0\|1] [timeout=0\|1] [pace=0\|1] [lose=N]` | P4 only, boards approved for development pushes: report the PPA copy's switches, or store them for the next boot; `lose=N` (this boot only) hides the end of the next N PPA jobs, so the timeout and the recovery run on demand; a temporary workaround for esp-idf#19096 (`HW-93`, display-fleet#2662) |
| `RESTART` | reboot; the whole word only, never a prefix; refused on an image on probation, and the refusal names CONFIRM |
| `confirm` (serial door), `dn/confirm` (broker) | not verbs of this channel: the person at the cable, or the owner's account on a topic only it may write (never `dn/ctrl`, which a lab or the dev MCP may), confirms an image on probation; `{"t":"image","note":"confirmed <version>"}` or `already confirmed`, on `up/confirm` over the broker (`OTA-20`) |
| `POWER [json]` | bare, the stored sleep config; with a `dn/config/power` message (`{"sleep":"deep","interval_s":900}`), apply it to the stored config for the next wake, by origin and counter; `@@POWER {result, config}` or `@@ERR POWER ...`. A deep-sleeping panel wakes on the timer and on its keys (`PWR-1`, `PWR-3`) |
| `DISPLAY [ON [s]\|OFF\|TIMEOUT dim off]` | the screen from a server, never a touch: `ON` wakes an off panel and lights a dim one, then holds it lit `s` seconds (30 minutes at most, renewed by a later `ON`); `OFF` darkens it now until a touch, key or sensor wakes it; `TIMEOUT` sets the dim and off timers in seconds (0 never, a day at most), stored only when they change; bare, the state. `@@DISPLAY {state, dim_s, off_s, held_s, result}`; `up/health` says `timeouts` `[dim, off, held]` (`UI-13`) |
| `WAKE` | bring an off panel back as a board key does, never as a touch, so nothing under it is pressed; `@@WAKE {was, woke}`, and nothing changes on a panel that is active or dim (`UI-13`). `up/health` says `present` and `present_s` (`DEV-18`) |
| `INFO`/`HEALTH`/`MEM` | device identity, heap/LVGL-pool health, and an `lv_mem_monitor()` dump (`DEV-12`) |
| `HEAPTASKS` | per-task heap usage (`CONFIG_HEAP_TASK_TRACKING` builds only) |
| `HEAPTRACE` | `tools/heaptrace.py`'s allocation trace (`MEA-2`; `CONFIG_HEAP_TRACING_STANDALONE` builds only) |
| `CRASH fault\|abort\|overflow\|twdt` | reset the panel on purpose, to prove the fault report (`DEV-21`; `PANEL_CRASH_TEST` builds only, registered through `cap_control`) |
| `WDOG hang\|spin\|state\|lapse <ms>\|fire` | stop the display loop (blocked, busy), read the watchdogs, shorten the control period, run the stall's expiry path (`DEV-27`, `DEV-41`; `PANEL_CRASH_TEST` builds only) |

Control (`DEV-41`): the first of `TAP`, `DOWN`, `MOVE`, `UP`, `SWIPE`, `NEXTAPP`, `TREE`, `SCROLL`, `SCROLLTO`, `PLUGSTART`, `PLUGSTOP`, `FOLLOW HOLD` or a `dn/ota` message starts a five-minute period that each further one restarts; the panel restarts when it lapses (cause `agent control lapsed`), and `FOLLOW RELEASE` ends it. Queries, plugin verbs and a `TREE` the image refuses for want of the tree dump never count (`panel/main/control_lapse.c`).

Console (`NET-3`): a line from the broker writes one line on the panel's console strip unless it only reads: `ALIVE`, `INFO`, `HEALTH`, `MEM`, `TREE`, `PLUGLIST`, `HEAPTASKS`, and a bare `FOLLOW`, `ROTATE`, `CHAIN`, `EPDVARIANT`, `POWER` or `PPADEV`, or only shows on the glass: `WAKE`, `ROTATE` with any argument, `DISPLAY` bare, `ON` or `OFF` (`DISPLAY TIMEOUT` stores a setting and writes its line) (`cap_control_reads_only()` in the same file). A plugin's verb always writes one.

## Bench only (`panel/main/sim_control.c`, `PANEL_SIM` builds)

| verb | does |
|---|---|
| `LUMILANG <json>` | load a LumiLang document straight onto the screen, bypassing every plugin |
| `FSTATE <json>` | set the state bound into whatever document is showing |
| `HANDGATE [0\|1]` | whether the strokes of this channel count as a hand for the steps `control_hand.c` lists: off in the emulator build, which its tests rely on, on in every board image (which has no such verb); bare, the state (`SEC-63`) |
| `DTEST align\|motion\|colour\|burst\|ghost\|light\|off` | start a mode of the display test (UI-118), or stop it; no board image has this verb |

## Plugins (composed in, absent otherwise)

| prefix | owner | does |
|---|---|---|
| `SCOPE`, `DISCOVER`, `PING <ip>`, `PORTSCAN <ip>` | `plugin/plugins/net-scan/net_scan.c` | authorise a network scope and discover/ping/port-scan inside it (`NET-2`); reaches `cap_control_dispatch()` now that the core's own liveness echo above is `ALIVE`, not `PING` (`LAB-16`) |
| `NET`, `DNS`, `SSDP`, `OPEN`, `SEND`, `STREAM`, `RECV`, `CLOSE`, `UDP`, `HTTPS` | `plugin/plugins/net-agent/net_agent.c` | raw network access for an MCP-driven agent (`PLG-13`'s worked example) |
| `CONTRACT` | `plugin/plugins/cap-contract/cap_contract_plugin.c` | run every capability's contract test against the real device and print the verdicts |
| `TV` | `plugin/plugins/samsung-tv/samsung_tv.c` | drive a paired Samsung TV — see below (`PLG-52`) |
| `RADAR` | `plugin/plugins/ld2410-presence/ld2410_presence.c` | an LD2410 radar on the plugin UART: bare, the port, frames, target and last exchange; `READ` asks the radar for its gates and hold; `SET <moving gate> <still gate> <hold s>` writes them only where the radar stores others (`PLG-185`) |

### `TV` — the Samsung TV remote

| verb | does |
|---|---|
| `TV STATUS` | whether this plugin has been opened, the TV's phase (`search`/`online`/`offline`/`waking`), pairing state, name, address, volume and mute — everything `samsung_tv.c` already tracks, read with no new state added to carry it |
| `TV KEY <name>` | send one key (`samsung_tv_keys.lumi.json`'s names — `power`, `volup`, `ok`, ... — `tv_key_index()` in `samsung_proto.c` is the full list) |
| `TV LAUNCH <id>` | launch one app by its catalogue id (`samsung_tv.c`'s `APPS[]`), not by the view's slot number |

`TV KEY`/`TV LAUNCH` reach the same `post()`/`handle()` the view's own keys
and app tiles use, refusing immediately (not silently, not queued) when the
plugin has never been opened, when a key is sent unpaired, or when the TV is
not answering. `KEY_POWER` and `KEY_SOURCE` skip the view's two-tap arm on
this path by design: see `requirements/PLG-52.md`'s `need` for why. Sending
an action only takes effect while this plugin is the one on screen — an
"app"-kind plugin's job system runs only then (`PLG-31`); `TV STATUS` alone
works regardless.
