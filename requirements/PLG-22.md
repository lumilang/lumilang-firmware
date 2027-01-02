# PLG-22 — A plugin can hold a WebSocket, verified by default or pinned to its peer

## need

Two devices speak WebSocket, and each would otherwise carry its own framing
and handshake. The `websocket` capability owns the wire: a plugin opens a
channel to a host and path, sends and receives text, and closes it; the path
is never logged, because callers put credentials in it.

The harder half is trust. A caller naming no trust mode gets what `tls` gives,
the bundle and host name, so leaving a pin out cannot open an unauthenticated
channel. The peers this was built for present self-made certificates no bundle
can vouch for, and turning verification off would look encrypted while being
plaintext. For them the caller names one of two modes: pinned (refused before
the upgrade unless the peer shows the pinned certificate) or trust on first
use (accepted once, fingerprint handed back to pin). First use is never
inferred from a missing pin.

## accepts

- the capability manifest exposes exactly open, send, recv and close, and a plugin using it includes no TLS or socket header of its own
- a TLS open that names no trust mode runs esp_tls with the certificate bundle and the host-name check and installs no verifier of its own; the host test shows a self-signed or wrong-host verdict is kept in that mode
- in pinned mode a peer presenting a different certificate is refused before any request is sent and the caller learns why; a pinned open with no valid pin is refused without connecting
- a certificate is accepted on first use only when the caller names that mode (the C enum), and then its fingerprint is handed back; nothing is logged that the caller put in the path
- a host-side test shows the frame layout and the decision for each mode, and fails if verification is loosened

## note

The verify callback runs with mbedTLS's check forced to VERIFY_REQUIRED by
esp_tls and replaces the chain verdict with the pin verdict at depth 0, so a
build that dropped it would fail closed. The default mode (display-fleet#922)
is proved by the host test and an esp32s3 link; no tier has run a handshake
against a peer the bundle refuses. `cap_ws.c` had never been linked into a
real esp32 build before 2026-09-08 (only the TV remote required `websocket`; it left the tree 2027-01-02).
Two mbedtls v4 issues, invisible to host tests: `mbedtls/sha256.h` moved to
`mbedtls/private/sha256.h` (fixed by updating the include); and esp32s3's
hardware-SHA config `#undef`s `MBEDTLS_SHA1_C`, routing SHA-1 through the PSA
driver, so `mbedtls_sha1()` compiles to nothing and every caller is an
undefined reference at link. SHA-256 is unaffected, so only the handshake's
`Sec-WebSocket-Accept` migrated, to `psa_hash_compute(PSA_ALG_SHA_1, ...)`;
`panel_ota_mqtt.c` hit the same split for SHA-256 and `psa_crypto_init()` runs
at boot.
