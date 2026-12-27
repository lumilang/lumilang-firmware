# WEB-27 — The install page tells a person whose panel joined Wi-Fi but never reached Home Assistant which step failed, and what to do

## need

Wi-Fi joined and no link is the commonest dead end, and today the page can only say "waiting". The panel
already knows which step it stopped at (DEV-30 names it); the page shows that word, a check mark for each
stage passed, and the one repair that stage has.

## accepts

- the page shows Wi-Fi, address, port, upgrade and login as stages with a mark for each the panel passed, from the console line and `up/health`'s `t` and `tried`, never from a guess (not built)
- each failed stage names its repair with the HA setting's name: no route (not the same network or VLAN: join the panel's Wi-Fi to the network Home Assistant is on), no answer on the port (the integration is not loaded or HA is down; open Displays in Home Assistant)
- upgrade refused with a status (a reverse proxy drops WebSocket: allow Upgrade or use the second address) and login refused (the link expired or the panel was deleted: add it again with the code it shows) name theirs too (not built)
- a repair that changes an address is a `setup` line the page offers to send over the serial door without erasing Wi-Fi (WEB-16's door; `tools/test_page.js`)
- nothing the diagnosis shows or logs carries the secret or the claim (WEB-16)

