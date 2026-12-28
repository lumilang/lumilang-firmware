# SEC-10 — A display's identity is a key made on the display that never leaves it

## need

A credential the server mints is a secret two parties hold. A key made on the panel and never read back leaves a stolen server, a log or a plugin with nothing to steal; a stolen flash dump is one device's loss, not the fleet's.

## accepts

- no header or function of the identity capability returns private-key bytes (a header check in `test_boundaries.py`); a plugin's import surface lists none
- neither the serial door, a `keep` dump nor any log line prints private-key bytes (as `test_mqtt_link_claim.c` does for the claim); on a QEMU boot of esp32c3 and esp32s3 no console line holds the key read back from the emulated flash, in hex or base64
- the key survives reboot, OTA and a USB re-flash, and is destroyed by factory reset (host test on a fake NVS: no key byte survives)
- the key lives outside the namespaces `keep` can reach (host test)
- signing refuses a label outside the fixed list, and the serial door's `ident sign` accepts only the enrollment label
- the `ident` namespace holds `key`, `self`, `cert`, `t0`, `t_hi`, `cloud_ok` and `reg_next` outside `kp.*`, factory reset erases all of it, and a USB re-flash keeps it (fake-NVS host test)
- the capability header is implementable with a key that is never in RAM: no key-load function, the TLS hook abstract, proven by a host fake whose key lives behind a callback
- mqtt-link has the key and its self-signed certificate made on the plug worker once the link is up and the clock valid, or as the next line says; a panel that has both makes nothing, and a key that cannot be read for any reason but its absence is never replaced (host test)
- a panel with no clock (no internet) makes key, id and `self` after 6 asks 5 s apart (`cap_ident_make_without_clock()`): `self` starts at the floor, 2026-01-01, the clock stays unset, and a request, an issued certificate and mTLS still refuse; time arriving later changes none of the three (host test)
- the panel's id is the first 128 bits of SHA-256 over its DER SubjectPublicKeyInfo, as 32 lowercase hex digits: a known key gives its known id (host test; the vector is shared with lumilang-fleet-api's); the MAC is never the id, and no `ident` code reads it
- before the first link there is no key and no id: `cap_ident_make()` refuses without `cap_tcp_up()` and valid time, `cap_ident_id()` answers `ESP_ERR_NOT_FOUND`, the serial door's `ident state` prints `"id":null` and up/health `ident` says `none`; nothing stands in for the id (host test)
- the self-signed certificate `self` holds our public key, names `CN=<id>` as subject and issuer and no MAC, is valid from the time it was made to 99991231235959Z (RFC 5280 4.1.2.5), and `openssl verify` accepts its signature from a QEMU boot of esp32c3 and esp32s3; a `self` naming anything else is made again for the same key (host test)
- on those boots the key is made once after the link, and a reboot shows the same id and certificate and makes none
- an enrolment service refuses an id already enrolled with a different public key and lets the same key enrol again or renew (lumilang-fleet-api's test); the panel records the refusal (`cap_ident_id_taken()`) as one log line naming the id and `id-taken` in up/health across reboots, and makes no request again until `ident reset` makes a new key and id (host test)
- the serial door's `ident cert` prints the self-signed certificate and nothing of the key; `self` does not make a panel `certified`, so mqtt-link's credential is unchanged by it (host test)

## note

Registered 2026-10-04:
one key for TLS client auth and later SEC-8's signing, under distinct labels.
2026-10-07: the key and a self-signed bootstrap certificate are made once
online; the CSR is derived on demand, not stored, and `self` is kept apart
from the issued `cert` that turns mqtt-link to mTLS. 2026-10-08: the identity
is made after Wi-Fi connects and is not the MAC. `cap_ident_make()` refuses
without a link, as true randomness needs RF or SAR ADC entropy. The id is
SHA-256 of the key truncated to 128 bits (32 hex), derived on every read, so a
copied id fails mTLS without the key. At rest the key is plain NVS; HMAC-eFuse
NVS encryption is the cheapest real step (the maintainer's decision, with flash
encryption). 2026-10-10: MQTT topics use the device id, the friendly name is
announced in `up/announce`, and a skipped cloud enrolment still leaves the key
and id.

