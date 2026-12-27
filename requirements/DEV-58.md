# DEV-58 — Every lab's dev-signed build embeds the key that signs the dev manifest, so it confirms on a board

## need

A board takes an image signed by the key it trusts, the dev key for a dev board, and confirms it only once
the manifest it follows verifies against the public key the image embeds (OTA-4). The dev manifest is
signed with the release key, and every lab holds only the dev key (the ota-dev-key secret), so a lab
build that embeds its own signing key never verifies the manifest and rolls back after 10 minutes.
The release key's public half is in every published release image's signature block, so a lab can
embed it without any private key leaving the cluster's secret store.

## accepts

- plugc, in a lab, signing with the key the dev manifest's `dev` row names, embeds the public key read from the signature block of that manifest's `release` image, and only after that key verifies the manifest's signature line (test_plug_verify.py)
- a build signed with any other key, outside a lab, or without a signing key embeds what it did before; a manifest that cannot be read or does not verify leaves the signing key embedded and says so in the build log (test_plug_verify.py)
- on QEMU esp32s3, a lab-style build signed with a throwaway dev key, against an origin whose manifest is signed with a throwaway release key, installs a newer build from that manifest and confirms it; the same image refuses a manifest the dev key signed (qemu_ota_https.py --only lab)
- otaflash refuses a signed lab image whose bytes do not hold the dev manifest signer's public key, and has no flag that pushes it anyway (test_otaflash.py)

## note

2026-11-27: three pushes from lab images rolled back on real boards for this reason. Every lab and
tinylab template mounts the same ota-dev-key secret; its digest equals the dev manifest's dev row, so
signing was never the fault, only the embedded key. Status `next`: host-tested and run on QEMU esp32s3 (`qemu_ota_https.py --only lab`); not yet seen on a board.
