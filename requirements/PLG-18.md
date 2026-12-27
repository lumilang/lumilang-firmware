# PLG-18 — A Sonos zone can be watched and driven from the panel

## need

The first plugin to talk to a real product rather than a specification, which differed everywhere it matters (captures in OWNER/reference-implementations, sonos/): a Sonos answers SSDP as ZonePlayer:1 and drops a quarter of replies while playing; its friendlyName is an IP address and the room is in DeviceProperties; a grouped member reports its coordinator's UUID as TrackURI, so the coordinator comes from the zone group topology; metadata is escaped DIDL-Lite; a fault is an HTTP 500; radio art is progressive JPEG.

What is generic (search, description, SOAP with a detected fault, tag and unescape) is the upnp.av library's under PLG-3, forced to 2.0 by this; what is Sonos (search target, room name, coordinator, relative volume, art rules) stays in the plugin. With no image node or JPEG decoder yet, no art is drawn; when there is one, the size budget (PLG-15) comes first, the SOF marker second.

## accepts

- against mock_sonos.py the remote shows the zone name from GetZoneAttributes, the track title, artist and album from GetPositionInfo, the transport state and the volume, and refreshes them without a tap at least every 2 s
- play/pause, next, previous and volume up/down each arrive at the mock as the matching AVTransport or SetRelativeVolume action and the screen reflects the answer, not the intent; volume never goes through GetVolume-then-SetVolume
- a zone grouped under another shows the coordinator's track and transport state and keeps its own volume
- a SOAP fault names its UPnP error code on screen and in a structured serial line, and changes nothing else
- with the speaker unreachable, or absent from the segment at boot, the panel keeps drawing, the last values stay with their age, and the boot counter does not move (PLG-16)
- album art over the size budget or in a kind the panel cannot decode is named on screen as such rather than drawn wrong or fetched again every poll
- the UI task never blocks on the network: every socket round trip is on a worker task the app starts on open and dismisses on stop
