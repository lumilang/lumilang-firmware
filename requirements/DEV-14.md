# DEV-14 — An approved development board can be flashed over the debug broker, and that is a hole nobody may ship

## need

DEV-12's `dn/ota` trigger worked on a real board, yet the board could not update: the HTTPS fetch's TLS context did not fit (display-fleet#149). So the image comes down the board's existing MQTT connection, written to flash as it arrives. That is a second update path: only the broker password and a publisher-supplied digest stand between a publish and a running image, and a digest proves the transfer was intact, not who wrote it. Two gates keep it a development tool: a build flag, so a production image has no receiver, and a per-board approval that is persistent, revocable, inspectable and default-deny. All of it carries the PROD-BLOCKER token.

## accepts

- an image built without PANEL_MQTT_OTA (a flag separate from PANEL_MQTT_URI) carries no receiver, subscribes to no push topic and holds no state for one; the gate is build-time, checked on the link
- inside that flag a pushed image is refused unless this board was approved as a deployment target, default deny; the approval is persistent in NVS (namespace `ota`, key `push_ok`) and survives reboot and update
- `dn/ota/revoke` erases the approval without a cable and drops a transfer in flight; `dn/ota/approve` carries the device's own id, and one for another board is refused on its up/ota
- `up/health` carries `ota_push` (`absent` without a receiver, `unapproved`, `approved`), firmware version, chip target and `up_ms` since this image started, near zero after a restart
- every topic lies inside the `disp/%u/dn/#` and `disp/%u/up/#` grants: the ACL is unchanged and writing needs the `server` credential
- no CI-built firmware image carries the flag, a broker or a credential; only a lab build that never publishes sets them; `release: blocks` stops it reaching production
- the image is never buffered: bytes reach flash through esp_ota_write() as they arrive, a payload over the receive buffer is written from several events, the resident cost is a fixed struct printed at boot, and a chunk not starting where the last ended (gap, QoS 1 repeat) aborts
- nothing is booted unverified: chip target, header and app descriptor, byte count and a SHA-256 of the whole image against the header's digest are checked before esp_ota_set_boot_partition(); the image is on probation and nothing here calls esp_ota_mark_app_valid_cancel_rollback()
- a push is refused, saying so on up/ota, when the board is not approved, an install is under way (`panel_ota_claim()` is a test-and-set), a header is malformed, a chunk is out of order or the digest mismatches; the unapproved refusal precedes any claim, open or erase
- `tools/otaflash.py <id>` resolves the chip, composes, builds, pushes and waits; `--approve` enrols and `--revoke` removes a board; it exits 0 only when health after the commit names the image sent (version, ELF digest as `build`; without `build`, version and uptime, saying so) (test_otaflash.py)
- the push runs in a full lab with the credential from its template's `mosquitto-creds` secret (optional); credentials are per device, none in the repository, a manifest or any output
- the push is paced by the device: the receiver publishes its offset at least every 32 KB and the pusher holds a bounded window; a five-minute compose still sends the header to a broker dropping silent connections after 90 s
- an image below the minimum flashable set (`plugin/flashable.json`, read by otaflash and never copied: a plugin role plus capabilities the composer enforces, never plugin ids) is not installed remotely; `otaflash` asks PLUGLIST first and refuses when the running set or `--image` bytes cannot be checked; only `--i-can-power-cycle-this-board` overrides, printing what is given up
- an image built with a signing key (a CI or lab build with a key) refuses a push its running key did not sign, before esp_ota_set_boot_partition(); `up/health` carries `ota_key` and otaflash pushes only an image signed by that key
- before an image uploads or publishes, `tools/releasecheck.py` refuses a receiver define or function, a broker URI or credential, its topic, a dev host, `MQTT_DEBUG` or a broker ACL account (`selftest`); a read GitHub refuses over a request limit is asked again for 20 minutes at most, and an ACL left unread fails the check
- KNOWINGLY UNMET, one reason this entry is `gap`: an image built without a key checks no signature, and the transport is plaintext with a broker password, so anyone reading the wire can run code on the device; the approval is a fleet control, not authentication

## note

Decided 2026-09-04: no broker change; the push at `disp/<id>/dn/ota/`, the approval and the reports on up/ota sit inside existing grants. DEV-12's trigger is deliberately not gated by the approval, as it starts the HTTPS path whose safety is its own. The receiver writes from the MQTT callback, not a writer task (about 11 KB of the 48 KB). A lab mounts the broker secret whole: its accounts are one bench device and the labs. Reopen when OTA-2 lands. Stale since 2026-10-16: mbedtls_ssl_setup() takes 2,980 B with dynamic buffers (esp32c3 QEMU).
