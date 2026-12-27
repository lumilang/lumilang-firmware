# SEC-14 — A panel announces itself by BLE for five minutes after a boot, for one day after setup, and never again once it is on the cloud

## need

A person with a phone should find an unclaimed panel without typing its address, but a radio that is on for years is an attack surface and costs memory. So the claim window is short, ends on its own, carries no secret and never carries Wi-Fi credentials, and a panel without network time never opens it.

## accepts

- the advertisement holds only a service UUID, a model byte, flags and 4 bytes of the key fingerprint (payload test); no key, `pop` or code appears in it
- no window opens while time is not valid; a window opens only while `cloud_ok` is 0 and `t0 <= max(now, t_hi) < t0 + 1 day`, lasts a stated time from boot or from time becoming valid, and a late sync shortens it (host test, fake clock)
- 1000 reboots give no window after `t0 + 1 day`, and each boot's window is no longer than the stated time (host test)
- a clock step backwards does not extend the day, a step forwards ends it, and `t_hi` is written at most once per stated interval (host test)
- `cloud_ok` is set only when `mqtt-link` completes TLS with the client certificate and the broker answers CONNACK 0; Wi-Fi up, a finished enrolment call and a certificate in NVS do not set it, and after it no boot opens BLE (host test on the link's fake)
- a signed claim tears BLE down before any TLS starts (host test)
- the register function (the Settings sheet's "Register this panel" entry on the glass, reached by the panel's own input; no button-only path exists) sets `reg_next`, restarts and opens one window, and is offered only for a key that is not bound (host test)
- one connection at a time, an idle timeout, and a stated number of failed proofs close the window with a cool-down (host test)
- no BLE endpoint accepts or returns Wi-Fi credentials or `keep` data (endpoint-list test)
- factory reset erases `t0`, `t_hi`, `cloud_ok` and `reg_next` with the key, so the next key starts with no cloud connection and a new day (fake-NVS host test)
- the build states the flash and static RAM BLE adds on esp32c3 and esp32s3 from a real build (MEA-1)

## note

Numbers (concept T15, a product decision): 5 minutes per boot, one wall-clock day from the first claim screen, 10 minutes between `t_hi` writes, QR shown for the whole window, register from the glass; the connection limits (30 s idle, 3 failed proofs, 60 s cool-down) are proposals. The claim is gated by the QR nonce (SEC-11, no confirmation tap, decided), so the short window and its end at the first cloud connection carry real weight: do not lengthen them. Not testable now: BLE cost on a board (experiment E4, real C3 and S3); if E4 fails on heap or resident cost, the internet path alone ships and no BLE in v1. The owner reopens a lapsed window from the glass with a fresh QR (decided 2026-10-04). The LAN claim (PROV-2) uses the same window machine, with 5 minutes per boot and no day limit when no network time exists.

