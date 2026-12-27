# OTA-2 — Secure and safe firmware updates

## need

Automatic updates are only defensible if a panel can tell a genuine image from any other and survive a bad one. Secure: the device must verify that an image is one we published, not merely that it arrived over TLS from a host with a valid certificate; a compromised publishing account serves a perfect TLS connection. Signed images with the public key held in the device (ESP-IDF secure boot v2 signing, or an equivalent) close this, with refusal of an image older than the running one so a known-vulnerable build cannot be replayed.

Safe: a bad image must cost a reboot, not a site visit. An image is on probation until it has proved it can still be updated (OTA-4), and the bootloader returns to the last good slot otherwise.

## accepts

- an image whose signature does not verify against a key held on the device is refused before it is made bootable; the running image and boot slot untouched
- an image older than the running version is refused, and so is a signed image whose build number is below the highest one this panel has confirmed or is running; the number is read from the image's signed app description, the floor survives reboots and rollbacks in NVS, and no eFuse is written
- on a chain-load board the loader holds the image it fetches to the same floor, against the app it replaces, before erasing the app slot; the app raises the floor to its own number before handing over
- a published update image carries a build number; publishing one without it is refused
- a signed build numbered at or below the newest image the published update manifest names is refused before signing; an unreadable manifest refuses the build naming the error, and only a site that never published one (404) lets it through
- a panel whose image embeds a public key checks a fetched manifest's signature before parsing any of it; an unsigned manifest, one signed by another key, or one changed after signing is refused, nothing is downloaded, and its ETag is not kept, so a 304 only ever repeats a verified verdict
- an image that fails its health check is rolled back without intervention
- the health check is OTA-4's: the image confirms only once the update origin it follows has answered, and the UI loop has run a minute
- a failed or interrupted download leaves the running image untouched
- the update path is documented well enough that a vendor shipping this firmware can point it at their own key and their own manifest
- every publish holds the same app bytes twice, one signed with the release key (added by the publishing job alone, CI-58) and one with the dev key; a board trusts the key its USB-flashed image carries, so over the air a release board takes only release-signed images and a dev board only dev-signed ones
- a channel manifest names one image per key, and a board installs the one signed by the key it trusts; a manifest with none for that key is refused before anything is downloaded

## note

One key per board: without hardware secure boot, IDF v6.1 checks only a new
image's first signature block against the running image's first
(secure_boot_signatures_app.c:234-260), so a dual-signed image does not make
a board trust two keys. Hence two images per build, not two signatures.

The build number is CI's run number in `esp_app_desc_t.secure_version`, which only eFuse anti-rollback reads;
that is not used, its writes being irreversible per chip. Erasing NVS by hand lowers the floor to the running image's.

Renaming or re-creating the release workflow restarts the run number; plugc reads the published floor
(`PLUG_BUILD_FLOOR`) before signing, so CI fails instead (OWNER/display-fleet#3068).

The manifest's last line (OWNER/display-fleet#2953) is `sig <hex>`: RSA PKCS#1 v1.5 / SHA-256 of the bytes
before it, by the release key the image embeds (PLG-108); an older panel parses the JSON and ignores it.
