# LIC-3 — Every published firmware image carries a third-party notices file generated from its SBOM

## need

The licences of what ships in an image (LIC-2's inventory) ask for notices
to travel with the binary: the BSD clauses for binary redistribution,
Apache-2.0 §4(a), OFL-1.1 §2, CC-BY-4.0 for FontAwesome's symbols in
LVGL's Montserrat, MPL-2.0 for the CA bundle. Images reach the dev store
and Pages with none.

## accepts

- each image the store and Pages publish has a NOTICES file beside it,
  generated from `panel/sbom.cdx.json` with each shipping component's
  copyright and licence text
- CI fails when a shipping component maps to no line in it, as WEB-18's
  LICENSES test does for the virtual panel

## note

Found by the licence review of #1828 (LIC-2), 2026-10-07. Issue #1829.
