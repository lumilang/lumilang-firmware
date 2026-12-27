# DEV-6 — Boot to a usable screen with no server

## need

A display that needs the server to draw anything shows nothing when the
server is down — which is exactly when someone is looking at it. The
last good screen is stored on the device and restored before connecting.

## accepts

- cold boot with the server unreachable renders the cached screen
- the cache survives power loss

## note

 Panel does boot to a usable screen with no server, but for a reason that makes this requirement moot rather than met, and the difference matters because the mechanism is what the accepts lines measure. Panel's view is compiled into the image, so a cold boot with nothing reachable renders whatever the composed set carries. There is no cached screen, because no screen ever arrived over a link, and nothing is stored to survive power loss: NVS holds configuration, Wi-Fi credentials, the OTA channel and the store URL (`panel_config.c`, `panel_wifi.c`, `panel_ota.c`, `panel_store.c`) and no widget tree. The property panel does hold, never showing a blank panel whatever failed, is DEV-9, anchored in `lumilang.c`, `plug_empty.c` and CI, and itself `gap`. This entry becomes real again when a server pushes screens, the same moment PRO-1 does.

