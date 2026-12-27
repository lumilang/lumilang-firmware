# OTA-23 — A broken update transfer is retried with no app started

## need

An update is the only way back from a bad image on a wall, and it shares internal RAM with the apps the panel runs. A
development board whose apps left about 18 KB free could not be updated: its transfers stopped with the AES accelerator
unable to allocate. A transfer the apps' RAM broke must get another chance with that RAM free, without a cable, and
without giving up OTA-4's probation and rollback.

## accepts

- Scope: panels with a two-slot table (the 16 MB esp32s3 and esp32p4 images). The chain-load images (OTA-11:
  esp32c3-4mb, esp32s3-4mb, esp32s3-4mb-quad, esp32-4mb) leave it out (`PANEL_OTA_RECEIVE=0` from the table's name in
  panel/main/CMakeLists.txt); a manifest fetch that fails before any image byte restarts nothing. Both stay open in
  lumilang/lumilang-firmware#15.
- A push whose broker session drops mid-way, or a store download that fails in transfer (not a refusal the server sent, such as a 404), restarts the panel into a boot that starts no app and receives the next attempt; `tools/otaflash.py` sends a push once more when the panel says so (`tools/test_otaflash.py`).
- That boot fetches from where the broken transfer did: after a server's offer (OTA-24) it asks for that offer, twice at
  most, and never the store, and a panel its server managed stays managed although no broker word reaches it
  (`panel/test/test_ota_receive.c`).
- That boot shows the update screen of OTA-14 from its start and ends by a restart into the normal boot after a failure or 120 s without progress (`panel/test/test_ota_screen.py`); it is never entered on probation or on a sleeping panel, and nothing of it is kept in flash: one RTC record, cleared by a power-on.
- A version gets at most two such restarts per power-on, and a newer version its own, four in all (`panel/test/test_ota_probation.c`, `redcheck_ota_probation.py`).
- A download that never finished costs no try: a try counts once the image is whole, before it boots, so a version the
  store failed to serve, power cycles between, still installs once served (`panel/test/qemu_ota_https.py --only
  outage`). A download cut three times restarts into that boot at the first cut and the version is kept once whole
  (`--only cut`).
- On QEMU esp32s3 without PSRAM, with free internal RAM cut into holes smaller than a TLS record: a push installs after
  one restart and is kept although its apps take the RAM back; after a power cycle a push with the RAM free installs
  with no restart; an image from before never installs it (`panel/test/qemu_ota_starved.py`, `--expect-fail`,
  `--rounds 30`).

## note

2026-12-19: carried from display-fleet#4946 as a redesign. That PR kept an image only with a free 4 KB DMA block, counted each failed download as a try and left the receive-only boot by the power-on clock; its break test found that three store 404s refused a version for good, that apps taking the RAM back rolled every image back, and that one QEMU run in ten went quiet after 100 %.
