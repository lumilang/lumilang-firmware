# PLG-19 — A Samsung TV is a paired remote, and is woken by broadcast

## need

A Tizen set's four services each have a job: keys (and the only power off) go
over the WebSocket on 8002, which admits a client once the owner accepts an
on-screen prompt and a token is issued; app launch and device info stay on
HTTP on 8001; volume and mute are read back over UPnP. The token is a
credential: kept in NVS, never printed, never in renderer state.

Pairing ends in paired, refused with the TV's reason, closed, or no answer in
thirty seconds, never in silence (DEV-9); the self-signed certificate is
pinned to the pairing (PLG-21). A standby set has no IP stack awake, so power
on is a Wake-on-LAN broadcast, a capability of its own (`wol`), shown as
"waking" until it answers on 8001; the MAC is kept in NVS.

## accepts

- pairing against the mock TV is legible on the glass from the tap to the outcome, the token is kept across a reboot, and a key after the reboot reaches the TV with no second prompt
- a navigation key and the power key reach the mock over the paired channel, the level shown is the one read back over UPnP, and silence after the power key reads as switched off
- the token appears in no log line, no console output and no state given to the renderer
- the name the TV gives itself is shown as text, a quote or backslash included, adds nothing to the screen's state, and a long one is cut between letters
- the certificate seen when the token was issued is pinned with it; a TV showing a different one is refused before the token is sent and the screen says so; a set that once answered on 8002 is not asked in the clear
- the `wol` capability's manifest names broadcast as what it does, and the plugin requires it by name
- a wake sends a magic packet that a listener at the TV's last address receives well-formed, and the screen says waking until the TV answers, then on
- with no MAC known the wake is not offered and the screen says why
- booted with the TV off, the panel shows a note and does not reboot
- the key table, the messages on the wire, the replies read, the token's lifecycle (issued, kept, presented on reconnect, forgotten when the TV refuses it) and the magic packet's bytes are asked on a host with no board; the reference's conformance suite passes against the mock the plugin is tested on, and the result is in the plugin's provenance
- the channel's first message and the device-info reply are read with json-stream (PLG-59), not cJSON: a reply that is not one well-formed JSON document, or nests deeper than 16, decides nothing and keeps no token

## note

Verified against `mock_tv.py` in the emulator: the reference suite passes 48
of 48, with host tests in `plugin/test/test_samsung_proto.c`,
`test_wol_frame.c` and `test_ws_wire.c`. The mock has no Deny, and SLIRP
carries no broadcast, so a sleeping TV across a real switch is unproven.
Closed against real hardware 2026-09-10: board `disp/admin` found no TVs, and
a live MQTT session showed SSDP working (26 responders, PLG-45) and the real
TV answering `GET :8001/api/v2/` with 1,276 bytes that `cap_https_get()`
refused against `tv_info()`'s 1,024-byte buffer; the mock's fixture is about
727 bytes, which is why 48 of 48 never caught it. The 727 and 1,276 are the
same TV, so a bigger buffer is headroom over one measurement; a chunked
`cap_https` would remove the ceiling and is a shared capability's contract to
change, filed separately. Reopen if the TV answers larger.

In no shipped or store set since 2026-12-25 (owner decision): unfit to ship until reworked.
