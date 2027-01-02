# A panel on your own MQTT server

<!-- @req SEC-72 @req UI-216 -->

A panel needs no Home Assistant and no account: any MQTT 3.1.1 server will do. On the panel tap **MQTT**, then **Set up**, and type
the server's address, user name and password. It restarts and shows the topic it waits on, `disp/a931e514/dn/lumilang/doc`;
`a931e514` is the panel's id, the same after every restart. Publish a design there and it is on the glass.

```sh
P="mosquitto_pub -h 192.168.1.20 -u kitchen -P secret"; T=disp/a931e514
$P -r -t $T/dn/lumilang/state -m '{"temp":21.5,"on":0}'
$P -r -t $T/dn/lumilang/doc -m '{"lumilang":1,"id":"kitchen","root":{"type":"col","children":[{"type":"label","text":"Kitchen {temp} °C"},{"type":"button","text":"Light","on":{"tap":{"emit":"light.toggle"}}}]}}'
$P -t $T/dn/lumilang/patch -m '{"temp":22}'
mosquitto_sub -h 192.168.1.20 -u kitchen -P secret -v -t "$T/up/lumilang/emit"   # a tap: {"doc":"kitchen","v":"light.toggle"}
```

Send 1 and 0 for on and off: a design's expression reads `true` as no number. Put colours and borders into the design's `classes`;
written on a node itself they are ignored, and `up/lumilang/report` counts them.

Whoever else can log in to the server can read and send on these topics too, unless the server limits them: show a design on the
panel, and read what is tapped and typed there. If others use your server, give the panel a login of its own and limit each login
to its topics; for the panel's that is `disp/<id>/#`.

A design is a screen only: a `script` in it is not run, and the panel's log says so.

## Address

`192.168.1.20`, `broker.local:1884` or `mqtt://…` is not encrypted: others in the same network can read everything, the password too.
That is usual at home, and the panel says so. `mqtts://…` (or port 8883) is encrypted, and the server's certificate must be from a
public authority and carry the name you typed; a certificate you signed yourself is refused. A user name has at most 31 bytes, a
password typed on the panel 63 characters. No user name: no login is sent.

## Topics to the panel

All begin with `disp/<id>/dn/`. "Own server" says whether the panel takes the topic from a server typed as above. It takes the
design's topics and nothing else, subscribed or not: a server you typed may show designs, not run the panel.

| topic | own server | retained | payload | limit |
|---|---|---|---|---|
| `lumilang/doc` | yes | yes | the design; empty clears it | the panel's memory: `up/lumilang/report` says what did not fit |
| `lumilang/state` | yes | yes | all values, a JSON object; replaces the earlier ones | as above |
| `lumilang/patch` | yes | no | the values that changed | as above; not kept: after a restart the panel has the last `state` |
| `lumilang/state/<name>` | yes | yes | the values of one source, read in the design as `<name>.key` | 8 sources, a name of 16 characters, 2048 bytes each |
| `lumilang/theme` | yes | yes | the colours and the look | as above |
| `lumilang/rev` | yes | yes | for a panel that sleeps: whether anything changed | 256 bytes |
| `ctrl` | no | no | a control line: it can press, read and restart the panel | |
| `update` | no | no | installs firmware | |
| `confirm` | no | no | keeps an update on trial | |
| `config/power` | no | yes | how the panel sleeps | |
| `config/time` | no | yes | the time zone | |
| `brightness` | no | no | the backlight | |
| `out/<name>` | no | no | switches an output (a relay) | |
| `claim`, `login` | no | no | Home Assistant's login | |

## Topics from the panel

All begin with `disp/<id>/up/`.

| topic | retained | payload |
|---|---|---|
| `lumilang/emit` | no | a tap or a changed value: `doc`, `v` the name after `emit`, and `value` and `from` where there is one. QoS 0 |
| `lumilang/report` | yes | the last design: `built`, or `refused` and why |
| `lumilang/theme` | yes | the theme in use, or why one was refused |
| `status` | yes | `online`; `sleeping` while it sleeps; `offline` from the server when the panel is gone |
| `announce` | yes | id, screen size in pixels and millimetres, firmware; no user name |
| `device`, `fingerprint` | yes | the parts of the board |
| `health`, `input`, `env`, `power`, `brightness`, `out` | yes | memory and signal, touch, sensors, battery, backlight, outputs |
| `ctrl`, `update`, `confirm` | no | answers to the closed topics, so never to an own server |

## MQTT Explorer

Under `disp` stands one folder a panel, named by its id. Open `up/announce` to see which panel it is, and copy the path from there.
With `up/status` `online` and no design yet, `dn` is empty: publish to `dn/lumilang/doc` with **retain** ticked.

To change or remove the server: Settings, **Forget server**. The language of a design is LumiLang, documented at lumilang.ai.
