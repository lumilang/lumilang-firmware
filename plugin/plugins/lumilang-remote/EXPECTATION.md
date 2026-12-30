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
| no address yet | `wifi` | Joining Wi-Fi… | |
| address lost | `wifi-off` | No Wi-Fi | out of reach, retrying |
| broker not answered | `home-assistant` | Connecting to Home Assistant… | |
| up, nothing heard from Home Assistant | `home-assistant` | Waiting for approval | where to add the panel |
| up, heard, no document | `check-network-outline` | Nothing to show yet | where to give it a screen |
| refused | `alert-circle` | Home Assistant refused this panel, or for its certificate: The connection is not trusted | the reason, then how to pair again or reinstall |
| failed | `alert-circle` | Can't reach Home Assistant | the error, then restart |

From a cold start the panel's boot screen (UI-210) stands in for "Joining Wi-Fi…" and "Connecting to Home Assistant…"
until it gives way: 15 s without a network, 15 s with one and no answer, or a tap. This page shows from then on.

Nothing on it is a target, except the Pair key, which opens the panel's own pairing screen (PROV-2), and on the two `up` rows: there a "Try the
demo" key opens a local demo (PLG-106) - a thermostat, a light, an energy
flow and the panel's clock - under a banner reading "Demo" and the status
title, which taps back to the status page; the status page comes back by
itself when the status changes, and a document replaces it all.

A refusal that lasts half a minute takes the server's document off the glass for this screen (SEC-40); a connection
later asks for the document again.

**A live picture** - a link whose query names `stand=N` - leaves the glass for the image's plain box when no new frame
and no "unchanged" answer has confirmed it for N seconds: the server failing, out of reach, or the link ended. It comes
back with the next frame. A link without it keeps its last picture.

**Its age**: for such a link held by the state key `<key>`, `<key>.secondsSinceUpdate` is a key of its own, the whole
seconds since the last new frame or "unchanged" answer, -1 before the first. It is there for every key the document
reads, on any node and page, `/<key>.secondsSinceUpdate` inside a component, and counts on while the server or the camera
is unreachable or the link is taken away. A picture that is not on the glass is asked after at 16 x 16 pixels every five
seconds or as the server says, and nothing is drawn for it. A document that reads none costs no fetch and no redraw. The browser host (`tools/websim`) provides the same key.

**A new screen from the server** takes the glass by itself only from the home
screen or a panel nobody has touched for a minute (PLG-94). Anywhere else
the app in use stays and the server is told it was held; the screen is there
when Remote screen is opened.
