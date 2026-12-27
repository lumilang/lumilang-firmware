# OTA-16 — No firmware update changes the outcome of a configuration a verdict kept

## need

A panel the owner confirmed must come back from a firmware update exactly as
it ran: same display, same keys, same Wi-Fi and broker link, no question
asked. The check that asks once for an unseen configuration compares a digest
of the configuration's setup line; any new setup field, or a changed default,
changes that line for every stored configuration, so an update looked like a
new, unconfirmed install. The digest is now re-stamped on the first boot of
a different firmware when nothing is on trial, and an install marker (probe
handover or USB flash) still asks.

## accepts

- a setup field added at any default, or a FREE-class field changed (HW-143), leaves the digest of a stored configuration unchanged (`panel/test/test_setup_door.c`: the TRMNL setup line, loaded with the loader's defaults, renders the line it was stored with)
- the first boot of a firmware other than the one that stamped `setuprvt/kfw`, with a `kept` digest, nothing on trial and no `fresh` marker, re-stamps `kept` and `kfw` and goes straight to run: no trial, no restart, `panel_confirm_wake()` not called
- a configuration whose digest differs on the same firmware (a changed pin) still goes on trial once, and so does a probe or USB install (`fresh`) of a different firmware
- an update boot while a trial is pending leaves the trial as it was
- the previous image's own NVS (`panel/test/fixtures/trmnl_before_2482.tsv`, the TRMNL line and a key press) booted by the current code with the real loader keeps its configuration, opens no trial and renders the line that image wrote; CI runs it (`panel/test/test_update_keeps_config.c`), so a FIELDS change that moves a stored digest fails the gate
- each rule has a mutant in `panel/test/test_screen_confirm.c` that fails when the rule is removed; glass: a boot log of an update over the air of a kept e-paper panel to run (none yet)
