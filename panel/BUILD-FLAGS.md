# LVGL build flags

One flag per piece of LVGL a build may drop. A flag is named by what it keeps and is on in every shipped image; a profile is a
list of flags turned off (`panel/sdkconfig.lvgl-<name>`). `PANEL_LVGL_PROFILE=<name>` selects one in `plugin/plugc.py` and in the
host harness, and on the host `PANEL_LVGL_<FLAG>=0` turns one flag off. `tools/lvgl_flags_check.py check` fails on a flag without an
entry here and an entry without a flag; a `planned` entry is a name reserved for a pending change and is no flag yet (UI-180).

Costs are LVGL flash [chip link, lab, set launcher + lumilang-remote + mqtt-link]: `tools/lvglcensus.py measure`'s total (code and read-only
data of LVGL's input sections in `panel.map`) of an image built with the flag alone off, against the default image of the same commit
(0b4b8a65 plus this change; a base-commit default image has the identical per-module census). A level of the default image's LVGL
is esp32c3-4mb 98,297 B and esp32s3-4mb 133,824 B. The savings of the flags are not additive: the byte-swapped draw code holds copies of the blend-mode and recolour arms, so the swap flag and those two overlap.

## Profile default

- **Turns off:** nothing; every flag on, as every shipped image is built.
- **Selected by:** `PANEL_LVGL_PROFILE` unset or `default`.

## Profile size-floor

- **Turns off:** every flag below that lists it.
- **Costs:** LVGL flash [chip link, lab] against the default image: esp32c3-4mb 98,297 → 85,538 B (−12,759 B, −12.98 % of the default image's LVGL), esp32s3-4mb 133,824 → 110,767 B (−23,057 B, −17.23 %); the per-module census equals the one of the small image built from the base commit (`PANEL_LVGL_SMALL=1`) on both chips; these figures predate `PANEL_LVGL_IMAGE_CACHE` joining the profile and `PANEL_LVGL_SWAP_RGB565` (alone off: esp32c3-4mb −9,310 B, esp32s3-4mb −16,469 B, [chip link, lab, base d5c46b21]) and are not remeasured with them.
- **Selected by:** `PANEL_LVGL_PROFILE=size-floor`; the smallest working LVGL, to show how small LumiLang plus LVGL can be. No shipped image is one, and a document that needs a dropped capability is refused there.

## PANEL_LVGL_BLEND_MODES

- **Keeps:** the additive, subtractive, multiply and difference blend modes of pictures and shapes (the normal mode is always kept).
- **Default:** on.
- **Off in:** size-floor.
- **Needed by:** no board and no LumiLang document today; a later document feature that blends, or a runtime picture asking for a mode.
- **Costs:** LVGL flash with this flag alone off, [chip link, lab] against the default image: esp32c3-4mb −5,022 B (−5.11 % of the default image's LVGL), esp32s3-4mb −9,999 B (−7.47 %); esp32-4mb and esp32p4 not measured.
- **Held by:** `panel/test/test_lvgl_paths.c` (the cases labelled BLEND_MODES, run by `panel/test/test_lvgl_patches.py`), and `panel/test/test_lvgl_flags.py` fails unless the build with this flag off cuts exactly those.
- **Requirement:** UI-171, UI-176, UI-180.

## PANEL_LVGL_PREMULTIPLIED

- **Keeps:** blending into a premultiplied ARGB8888 layer.
- **Default:** on.
- **Off in:** size-floor.
- **Needed by:** no board and no LumiLang document today; a later layer that LVGL composes in premultiplied form.
- **Costs:** LVGL flash with this flag alone off, [chip link, lab] against the default image: esp32c3-4mb −3,454 B (−3.51 % of the default image's LVGL), esp32s3-4mb −8,332 B (−6.23 %); esp32-4mb and esp32p4 not measured.
- **Held by:** `panel/test/test_lvgl_paths.c` (the cases labelled PREMULTIPLIED) and `panel/test/test_lvgl_flags.py`.
- **Requirement:** UI-171, UI-176, UI-180.

## PANEL_LVGL_A8_TARGET

- **Keeps:** blending into an A8 layer (a one-byte mask).
- **Default:** on.
- **Off in:** size-floor.
- **Needed by:** no board and no LumiLang document today; a later mask layer.
- **Costs:** LVGL flash with this flag alone off, [chip link, lab] against the default image: esp32c3-4mb −1,088 B (−1.11 % of the default image's LVGL), esp32s3-4mb −1,420 B (−1.06 %); esp32-4mb and esp32p4 not measured.
- **Held by:** `panel/test/test_lvgl_paths.c` (the cases labelled A8_TARGET) and `panel/test/test_lvgl_flags.py`.
- **Requirement:** UI-171, UI-176, UI-180.

## PANEL_LVGL_RECOLOUR

- **Keeps:** a picture's recolour (a tint over the whole picture) and colour key; an A8 mask drawn in a colour is not this flag.
- **Default:** on.
- **Off in:** size-floor.
- **Needed by:** no board and no LumiLang document today (LumiLang's image `tint` colours an A8 mask only); a later picture feature.
- **Costs:** LVGL flash with this flag alone off, [chip link, lab] against the default image: esp32c3-4mb −3,193 B (−3.25 % of the default image's LVGL), esp32s3-4mb −3,310 B (−2.47 %); esp32-4mb and esp32p4 not measured.
- **Held by:** `panel/test/test_lvgl_paths.c` (the cases labelled RECOLOUR) and `panel/test/test_lvgl_flags.py`.
- **Requirement:** UI-171, UI-176, UI-180.

## PANEL_LVGL_SWAP_RGB565

- **Keeps:** the byte-swapped RGB565 draw code (LVGL's `RGB565_SWAPPED` blenders and transform rows), for panels whose bus takes the high byte first.
- **Default:** on.
- **Off in:** size-floor.
- **Needed by:** boards that set `swap_bytes` (none today); a build with the flag off refuses such a board at start, with a log line.
- **Costs:** LVGL flash with this flag alone off, [chip link, lab] against the default image: esp32c3-4mb −9,310 B (−9.47 % of the default image's LVGL), esp32s3-4mb −16,469 B (−12.31 %); esp32-4mb and esp32p4 not measured.
- **Held by:** `panel/test/test_lvgl_paths.c` (the cases onto the byte-swapped display, labelled SWAP_RGB565; a blend-mode or recolour case onto it carries two labels and fails when either flag is off) and `panel/test/test_lvgl_flags.py`.
- **Requirement:** HW-193, UI-180.

## PANEL_LVGL_IMAGE_CACHE

- **Keeps:** LVGL's image and image-header caches (created with size 0 today, so they store nothing; LumiLang's own cache holds pictures).
- **Default:** on.
- **Off in:** size-floor.
- **Needed by:** a build that decodes pictures from a file or a compressed source at draw time, or that sets a cache size above 0 (that build fails to compile with the flag off); palette pictures (I1, I2, I4), which LVGL expands on every draw, until LumiLang caches them too.
- **Costs:** LumiLang plus LVGL code with this flag off, [chip link, CI size report, main 67ff6c29 to 6389312b, measured on the earlier form that cut it in every image, not remeasured for this flag]: esp32c3-4mb -2,232 B, esp32s3-4mb -1,823 B, esp32-4mb -1,741 B, esp32p4 -2,268 B.
- **Held by:** `lumilang/test_image.py` (119 renders, with the flag off too, so every format and a fetched picture draw the same pixels); no `test_lvgl_paths` case carries it, because nothing it cuts changes a drawn pixel, and `panel/test/test_lvgl_flags.py` checks that every case still draws with it off.
- **Requirement:** UI-174, UI-180.

## PANEL_LVGL_L8_TARGET

- **Keeps:** blending into an L8 (one-byte grey) target.
- **Status:** planned, not yet a switch; refused for default builds in display-fleet#4414 and checked in every shipped image by display-fleet#4421.
- **Needed by:** one-colour and e-paper panels.
- **Requirement:** UI-180.

## PANEL_OVERSCROLL

- **Keeps:** the LumiLang scroll option `overscroll: bounce`: an elastic end and a coasting flick on a scroller that does not snap, and its pull to refresh, `on.pull` (UI-207). Not an LVGL flag (`PANEL_LVGL_*` above).
- **Default:** on, set 0 by `plugin/targets.json` for esp32c3-4mb, esp32s3-4mb, esp32s3-4mb-quad and esp32-4mb.
- **Needed by:** a document that states `overscroll: bounce` or `on.pull`; with the flag off it scrolls as `clamp`, the key's default, and never pulls.
- **Costs:** LumiLang plus LVGL code, [chip link, CI size report of display-fleet#5114, main f1fb3e2c to head 4393e681]: with the option in esp32s3 +104 B, esp32p4 +192 B; with it off esp32c3-4mb, esp32s3-4mb and esp32s3-4mb-quad +0 B, esp32-4mb +4 B; every image +50 B rodata (two vocabulary words).
- **Held by:** `lumilang/test_scroll_elastic.py`, `lumilang/test_scroll_pull.py`.
- **Requirement:** UI-198, UI-207.
