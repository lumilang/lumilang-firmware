# PLG-46 — A plugin module is received over MQTT and streamed into PluginFS

## need

PLG-41 built the runtime-visible half of "a board runs code its image does not
contain" (marking a module pushed, its origin, the hold) and stays `gap` until
something calls them for a real pushed module. PLG-43 and PLG-44 built where
the bytes go, an allocator and a real flash backend, but no receiver. Nothing
between a publish and a module on flash existed.

This requirement is the shape of the existing MQTT firmware push applied to
one plugin's bytes: chunked, offset-checked, digest verified, behind its own
build flag and the same per-board approval for unsigned code (namespace "ota",
key "push_ok"), landing in PluginFS's write session. It is the receiver only.
Running the bytes (mapping them into the WASM host) is a later piece in the
order module host (PLG-12), this, then a loader; the accepted-when stops at
bytes verified, on flash, with provenance recorded.

## accepts

- disp/<id>/dn/plug/{begin,data,end} is subscribed only on a build that defines PANEL_MQTT_PLUG, structurally absent otherwise (no panel_plug_mqtt_bind body in the image) - the same shape DEV-14 uses for panel_ota_mqtt.c
- a begin refused unless panel_ota_mqtt_approval() answers "approved" - the same per-board NVS state firmware push already reads, not a second enrollment step: a board not approved to receive firmware is not approved to receive a plugin module either
- begin names a plugin id, a byte count and a sha256; data chunks carry the same four-byte offset prefix panel_ota_mqtt.c already uses (panel_ota_mqtt_hex32() decodes the header field for both), so a duplicate or reordered QoS 1 delivery is refused rather than silently misplaced
- a successful transfer is exactly one pluginfs_write_begin()/write_chunk()x N/write_end() session against the real esp_partition_* backend (PLG-44); write_end()'s own digest check is what finalizes it, so this file adds no second verification of the same bytes
- a begin whose declared size cannot be placed is refused before a single byte is written: the receiver refuses on anything but PLUGINFS_OK from the write begin, whose answer is a real contiguous-block search (first-fit over the occupancy bitmap, one defrag retry), not a total-free-bytes guess; a refused begin leaves no partial write, flash wear or dirty entry
- a begin with no matching end - a dropped connection, a reboot mid-transfer - leaves nothing installed: pluginfs_write_end() was never called, so the dirty entry pluginfs_write_begin() committed is exactly what PluginFS's own boot-time reclaim scan (pluginfs_mount()) already frees; an explicit dn/plug/end abort, or a live disconnect (panel_plug_mqtt_reset()), frees it immediately instead of waiting for the next boot
- a chunk that would carry the transfer past the size begin declared, or a chunk pluginfs_write_chunk() itself refuses (PLUGINFS_ERR_NOSPACE included - the partition genuinely has no room even after PluginFS's own defrag), aborts the session and says why rather than writing a partial file and continuing
- nothing here buffers a whole module in RAM - PLG-15's budget is untouched by this file beyond one fixed-size session struct
- on a target with no `storage` partition the receiver still subscribes and answers, and every begin is refused by name, never a crash for lack of a partition
- on write_end() success, an id the image's linked set carries is marked pushed and the update watch is held, as PLG-41 asked; an id it does not carry is still written, for a future loader, and the receiver says so rather than raising an error
- every pluginfs_err_t this file can receive (PLG-16: a plugin has no unhandled failure path) has a named refusal on disp/<id>/up/plug, not a silent drop

## note

Deliberately calls nothing that makes a pushed module run (see need). Proven
on a real esp32s3 link plus a QEMU boot of the subscription, the approval gate
and the no-partition refusal; the write path was a build claim only.
2026-09-10: LAB-15 gave QEMU's esp32c3 build a real `storage` partition
(closing display-fleet#412), so PLG-44's flash self-test runs there, but
nobody has pushed a real module through `espsim`'s MQTT path end to end.
Status stays `gap` until that run, tracked as display-fleet#472 together with
PLG-50's matching load-side note (its `reload()` wiring is host-tier only).
The digest glue is shared with the PluginFS self-test. Plugin dependency
declaration (`requires:`) is an open design question; this receiver accepts
whatever fits and a later install-time or load-time gate is separate work.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
