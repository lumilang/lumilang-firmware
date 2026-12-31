# LIC-3 — Every published firmware image carries a third-party notices file generated from its SBOM

## need

The licences of what ships in an image (LIC-2's inventory) ask for notices
to travel with the binary: the BSD clauses for binary redistribution,
Apache-2.0 §4(a), OFL-1.1 §2, CC-BY-4.0 for FontAwesome's symbols in
LVGL's Montserrat, MPL-2.0 for the CA bundle. Images reach the dev store
and Pages with none.

## accepts

- every firmware release, and the setup page made from it, carries `LICENSES/third-party.txt`: each library
  `dependencies.yml` says ships, with its copyright and licence text (`tools/thirdparty_notices.py write`)
- `tools/test_release_notices.py`, in CI, fails when a shipping library has no section in it, a section names none, or
  the version of a pin or of ESP-IDF moved; a release without the file is not laid out
- each section has a copyright line or says that none is stated; a registry component floats, so a new version of one is not
  noticed: the file is written again with each ESP-IDF or pin change
- `NOTICE` and the engine's hold start-up tables, fonts and icons; the file does not repeat them

## note

Found by the licence review of #1828 (LIC-2), 2026-10-07. Issue #1829.
