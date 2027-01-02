# What the remote screen looks like

<!-- @req PLG-94 -->

The screen is the server's: whatever document it last published fills the
glass, drawn as its author wrote it. This file covers only what the panel
draws itself.

**Before a document arrives**, and after the retained one is cleared: one
setup screen, centred on the theme background - an icon in a soft circle,
a title saying where the link is, a muted line with the reason and what to
do, and the panel's id in the caption role. The same layout for every
state, so they read as one family (WEB-16). A round panel has room for the
title and the line alone: no icon and no id there.

| link | icon | title | line |
|---|---|---|---|
| no broker kept, no address | `wifi` | Waiting for Wi-Fi | a network is chosen in Settings, opened by a swipe down from the top edge |
| no broker kept, a network | `home-assistant` | Not paired yet | tap Pair, then enter the code in Home Assistant under Displays, Panels; a **Pair** key under it |
| no address yet | `wifi` | Joining Wi-Fi… | a network is chosen in Settings, opened by a swipe down from the top edge |
| address lost | `wifi-off` | No Wi-Fi | out of reach, retrying |
| broker not answered | `home-assistant` | Connecting to Home Assistant… | whether Home Assistant is running; the panel keeps trying |
| up, nothing heard from Home Assistant | `home-assistant` | Waiting for approval | where to add the panel |
| up, heard, no document | `check-network-outline` | Nothing to show yet | where to give it a screen |
| up, the last document refused by the renderer | `alert-circle` | This screen could not be shown | give the panel another one |
| refused | `alert-circle` | Home Assistant refused this panel, or for its certificate: The connection is not trusted | the reason, then how to pair again or reinstall |
| failed | `alert-circle` | Can't reach Home Assistant | the error, then restart |

**A person's own MQTT server** (UI-216, `docs/mqtt.md`) has words of its own, in English and German, on the same layout:

| link | title | line |
|---|---|---|
| no broker kept, a network | No MQTT server yet | a **Set up** key under it opens the address field |
| broker not answered | Connecting to MQTT… | the address it tries; a **Change** key |
| up, no document | Waiting for a design | the whole topic to publish to, and "not encrypted" where that is so |
| up, the last document refused | This design could not be shown | the topic that says why |
| refused | Refused by the server | wrong user name or password; a **Change** key |

The home screen has a tile for each way, **Home Assistant** and **MQTT**, and both open this app; once a server is kept
only its own tile is left (PLG-196). Another server: Settings, Forget server.

From a cold start the panel's boot screen (UI-210) stands in for "Joining Wi-Fi…" and "Connecting to Home Assistant…",
and for the first 5 s of a connection for the `up` rows, until it gives way: 15 s without a network, 15 s with one and
no screen, or a tap. This page shows from then on.

Nothing on it is a target, except the Pair key, which opens the panel's own pairing screen (PROV-2), and on the last two `up` rows: there a "Try the
demo" key opens a local demo (PLG-106) - a thermostat, a light, an energy
flow and the panel's clock - under a banner reading "Demo" and the status
title, which taps back to the status page; the status page comes back by
itself when the status changes, and a document replaces it all.

A refusal that lasts half a minute takes the server's document off the glass for this screen (SEC-40); a connection
later asks for the document again.

**A new screen from the server** takes the glass by itself only from the home
screen or a panel nobody has touched for a minute (PLG-94). Anywhere else
the app in use stays and the server is told it was held; the screen is there
when the app is opened.
