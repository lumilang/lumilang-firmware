# DEV-7 — Restore state alongside layout

## need

A restored screen with no values is structurally right and semantically
blank — every bound label reads LVGL's placeholder. Values the server
marks as safe to keep are restored with the layout; everything else
comes back as the server's declared default, never as a stale reading.

## accepts

- no widget shows LVGL's default placeholder after a cold boot
- the device never presents unconfirmed values as live
- persisting state does not exceed the flash endurance budget

## note

`ui-client/` was deleted on 2026-09-04 and this entry's only marker went
with it — a marker that said in its own words *"the layout is restored
here, the values are not"*, which is what made `gap` the right status.

Panel has neither half. It persists no widget state at all, so there is
nothing to restore alongside a layout, nothing to distinguish a server's
declared default from a stale reading, and nothing spending the flash
endurance budget the third `accepts` line bounds. That is downstream of
DEV-6: a device whose screen is compiled into its image has no restore
step to attach values to.

`gap` is no longer available for it, and not merely because the marker
went. `gap` means code exists, is annotated, and knowingly misses an
`accepts` line; with the code gone, `next` — accepted and scheduled, not
started — is the honest reading. The issue stays open.
