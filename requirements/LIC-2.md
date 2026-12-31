# LIC-2 — Every dependency the firmware build reads is listed with its pin, licence, source and reason, generated from its manifests

## need

The maintainer decided on 2026-10-07 to document every dependency and de-vendor what can be, narrowed to the panel firmware. An image links ESP-IDF, registry
components, fetched pins and committed fonts under MIT, BSD, Apache-2.0 and
OFL-1.1, and each asks for its notice to travel with the binary. A list kept
by hand drifts the day a manifest changes; one generated from the manifests,
and refused when it is stale, does not.

## accepts

- `panel/DEPENDENCIES.md` and `panel/sbom.cdx.json` (CycloneDX 1.5) are
  git-ignored (CI-42) and written by `python3 tools/depinventory.py write` from every
  `idf_component.yml`, pin file and `*.patch` under `panel/`,
  `plugin/caps/`, `plugin/plugins/` and `probe/`, joined with
  `dependencies.yml` for licence (SPDX), source and why
- `depinventory.py check`, in CI's `validate` job and the pre-push hook, fails when a registry component, pin or patch is on one side only; a pin
  lacks `license`, `source` or `why`; a toolchain pin is no longer stated
  where `dependencies.yml` reads it; or a binary or byte-array source
  file (a converted font or picture) is covered by no `assets` entry
- `check` also fails when a start-up table in `components/board_io` (a command or byte table, or a header with inline
  values) is in no `asset` entry's `holds`, is in two, or is named there and gone; `docs/licences.md` says which board uses which.
  It reads file-level tables of the three element types in use; another type, or a table inside a function, is not seen
- the generated file flags each licence that is copyleft, not an SPDX open
  licence, or unknown, and says which notices what ships carries
- `depinventory.py selftest` shows each failure caught on a scratch tree

## note

Registry components float within their constraints: no `dependencies.lock`
is committed (#1831), so the inventory records the constraint, not the
resolved version. Resolved on 2026-10-07 for esp32s3, esp32c3 and esp32p4:
lvgl 9.6.0~1, esp_hosted 3.0.9, cjson 1.7.19~2, wasm-micro-runtime 2.4.0~1.

The firmware tree holds no third-party source (REG-7). What is committed is
generated data: `lumilang/engine/theme/hearth_*.c` (Figtree and Young Serif,
OFL-1.1) and `lumilang/engine/theme/icons_*.c` (Phosphor, MIT), lv_font_conv
output. Decision, 2026-10-07: kept until #1830 generates them at build time,
because that needs fontTools instancing and lv_font_conv in the firmware
build and a byte-for-byte parity check, a change of its own; their notices
travel in the notices file LIC-3 asks for.
