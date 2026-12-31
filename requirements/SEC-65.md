# SEC-65 — A certificate's dates are judged by the panel's clock once it is known, and a panel whose clock is not known still connects

## need

The TLS library of the panel compared nothing with a certificate's dates: one that had expired, or was not yet valid, was
taken where its chain and name were right. A panel starts without the time, and some networks give it none, so the dates
cannot simply be switched on: a panel that refused every certificate until it knew the time would stay off the network
exactly where nothing can tell it.

## accepts

- once the clock is known (answered by NTP or the server, not only read from a clock chip, and not before 2026-01-01) a connection that checks the public authorities refuses a certificate outside its dates (`panel/test/test_tls_dates.py`: real handshakes; `--before` fails the same cases)
- a message of the server that arrives in several records is joined in a buffer of its own size, up to what the largest single record needs; a larger one, or no memory for it, ends that connection, and the panel tries again as after any other (`panel/test/test_tls_receive.py`)
- with no clock yet, or one from before that date, the same certificates are taken on chain and name as before, and nothing waits for the clock (the same test)
- a time only a clock chip held is not known: a stale chip time never makes a valid certificate look not yet valid (the same test); a time that outlives a restart is unknown until NTP or the server answers in that boot (`qemu_cert_dates.py`, step 6)
- a known clock that is wrong refuses what is outside its dates and takes it again once the clock is right, with no restart (the same test)
- a connection that sets its own authorities and no hook (the fleet's broker) is judged the same way: its dates once the clock is known, none before (`tls_dates.c`; the same test: `own authorities, no hook`)
- a pinned certificate and a guest's first exchange judge no date: the pin or the exchange is what they trust (`mqtt_link_tls.c`; review)
- a firmware image is fetched with every date flag dropped, whatever the clock, here and in the chain-load installer, since it is signed (`panel_ota.c`, `chain_fetch.c`; `test_ota_receive.c` builds it)
- mbedTLS's two chain-verify calls go through one function, by the linker's wrap, which judges the dates for the bundle's own hook and for no hook, and for no other (`panel/main/CMakeLists.txt`, `tls_dates.c`)
- a link whose certificate lapsed leaves a way out at the glass: Forget server is offered for an install link's or a typed WebSocket as for a LAN join, taken only by a press by hand (SEC-63); the panel then keeps no server, and one on another network is paired by typing its address (`test_mqtt_link_join.c`; `qemu_cert_dates.py`)
- a person's own `mqtts://` broker refused by the dates alone says so on the glass as an install link's server does, with Forget server offered (`test_mqtt_link_seek.c`: `own_broker_lapsed`)
- a refusal by the dates asks NTP again at once, at most every five minutes, and loosens nothing (`test_tls_dates.c`; `qemu_cert_dates.py`)
- the refusal says why in English and German: dates show the panel's date; a change names Forget; any other says the server could not be proved and advises no Forget; fitting 240 px round and 320x240 (`test_lumilang_remote_certificate.c`, `test_mqtt_link_seek.c`: `lapsed_certificate`; the render of the setup screen)
- on the emulator, a certificate that expired and was renewed is taken again by the panel by itself, with no restart and no touch, and a clock answered wrongly is refused with the right words and corrected by the right time (`panel/test/qemu_cert_dates.py`)
- the flash and static RAM it costs, per chip, are in the pull request (CI's size report)

## note

Recorded 2026-12-29, found in review. Not held: a handshake made before the clock is known is not judged, and a
connection kept open is not judged again when the clock arrives. The clock comes from unauthenticated NTP and the server's
time, so a clock moved by someone on the path can make the panel refuse a certificate, or take one inside its life with the
clock set back, but never one it would not take with no dates at all. Not tried on a board.
