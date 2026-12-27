# OTA-18 — An owner chooses the update channel in Settings, and changing it never changes the signing key or installs an older image

## need

A panel follows one update stream. Moving it between the production stream and the development stream took a USB cable, so an owner who wanted a development build, or wanted to leave it, could not do it on the panel. The choice has to be the owner's, made at the glass with its consequences said first. It must give nobody else a way to make it, must not change which key the panel trusts, and must not install an older build.

## accepts

- an image built with the channel option has a Settings row, Firmware channel, showing Production or Development; an image built without it has no row, no channel code and no development manifest address (equal linked sizes, `tools/imagebudget.py`)
- the channel applies only while updates come from the firmware site (OTA-3's source) and is kept while they come from elsewhere (`plugin/host/scenarios/settings-source.yml`)
- the sheet is shown from its top, where the confirm and a switch's note are, when either appears or the confirm closes; a switch with neither leaves it where it was scrolled (`plugin/host/scenarios/settings-channel.yml`)
- a switch to Development asks first, in words saying the build is unreviewed, can restart the panel, can be updated and read by its developer with the network names in its log, and that going back keeps the newer build until a release passes it and an older one needs USB; a switch to Production asks nothing (`plugin/host/scenarios/settings-channel.yml`)
- the Development switch is confirmed only on the panel's own settings document: a document from elsewhere, a remote word and an agent controlling the panel (DEV-41) cannot confirm it, and `FOLLOW` takes `stable` and never `dev` (`panel/test/test_control_lapse.c`, `settings-channel.yml`, `panel/test/qemu_ota_channel.py`)
- a channel is stored as a name, never an address: the manifest read is the one compiled in for that name, an `ota/url` pin still wins, and `store_url_ok` is unchanged (`panel/test/test_store_url.c`)
- a new channel is stored only after its manifest names an image for this panel's own key and chip; otherwise the old channel stays and the panel says why (`panel/test/test_ota_manifest.c`, `qemu_ota_channel.py`)
- a switch changes no key and no floor: a key-B image is refused after it, a build below the kept floor or older than the running one is not installed, and entering Development erases the push approval (`qemu_ota_channel.py`)
- an install that rolls back on a panel whose owner chose Development returns it to Production, and the Updates page says the last try failed (`qemu_ota_channel.py`)
- a pinned panel's row says pinned and a tap asks first, naming the address; confirming on the panel's own sheet switches to Production and erases `ota/url` only once Production names an image for this panel, cancel keeps the pin, and a foreign document, remote word or agent control (DEV-41) cannot confirm (`settings-channel-pinned.yml`, `qemu_ota_channel.py`)
- `up/announce` and `up/health` carry the channel as `ch` (`plugin/plugins/mqtt-link/test_mqtt_link.c`)

## note

2026-11-18: the owner accepted the exposure of development images (the push receiver and its broker credential, the log sink, unreviewed builds, the one-way floor) for a panel whose owner switches the channel in Settings (DEC-303). The consent text on the Development confirm names each of them. Production has no published manifest yet (display-fleet#1050, OTA-7: release channels dev, alpha, beta, stable in the store): until it has, a switch to Production finds nothing for this panel and keeps the old channel. Panel side of display-fleet#1051 (Panel: follow a release channel, honour rollout/halt/boards, never reinstall a rolled-back image). Reopen when a production flavour drops the channel option, or when signed control (SEC-8) lets a remote word confirm.
