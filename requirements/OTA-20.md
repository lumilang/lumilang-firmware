# OTA-20 — An installed image is final once it has drawn, whatever the update store answers, and a person can confirm it by hand

## need

A person installs a panel from the page, sees the home screen and sets up Wi-Fi. No restart after that may undo it: neither
the one the panel makes for setup (Wi-Fi, display settings, any configuration applied) nor a power cycle. Probation rolled
an image back at any reset until the update store answered a manifest, so a store that answered 404, or a restart before
the network existed, left a working board on probation and the next reset booted the probe, dark and offline. Probation is
for an update pushed over the air, where nobody is at the board. There a session the broker accepted shows the image
draws, runs and reaches a network as much as the store does, and the owner can say by hand that it works.

## accepts

- an image the probe handed over (`setuprvt/fresh`, a person at the cable) is kept at its first drawn frame: a power cycle or a restart the panel makes (the sheet's Restart, a Wi-Fi join) boots it, not the probe (`qemu_install_final.py` cycle, restart; both fail on main)
- an update is kept once the loop ran 60 s and a broker session was accepted when the store answers 404, a manifest that fails its signature or nothing (`test_ota_probation.c`, `qemu_install_final.py` owner, badsig); a lab image needs no broker session, since it confirms through the dev manifest it verifies (DEV-58)
- inside that minute, or with no network, an update is still rolled back at the deadline (OTA-4; `qemu_install_final.py` early, offline)
- `confirm` on the serial door and the owner-only `dn/confirm` confirm by hand and answer `confirmed <version>` or `already confirmed`; a lab or the dev MCP account cannot write the topic, `dn/ctrl` has no such verb, and RESTART's refusal names CONFIRM (`qemu_install_final.py` confirm, `test_mqtt_link_confirm.c`; the broker's ACL is kept outside this repository)
- the address `follow` writes for a published set is one the store publishes and the panel accepts (`tools/test_store.py`)

## note

Decided 2026-11-24 by the maintainer. Widens OTA-4's health check, which was the update origin alone; a board with no
mqtt-link plugin still needs its origin to answer, or no credentials, as before. A sleeping panel keeps PWR-5's rule.
The handover image is confirmed before any broker or store is asked: an image that draws but cannot reach a network is
kept, and the owner's way to a board that needs recovery is the page's flash, not a rollback. Since DEV-58
(display-fleet#4803) a lab build embeds the dev manifest's signer and confirms through that verified manifest, and
DEV-55 (display-fleet#4711) refuses a lab push that could not, so lab pushes no longer need the broker session; it
stays for a store that answers 404 or nothing, such as a pinned set the store no longer publishes or a store that is down.
