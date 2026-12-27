# CAP-8 — Every shipped image links only the LVGL its callers need, and what it links is measured per module and only rises with a named reason

## need

LVGL takes about 260 KB of every esp32c3 image's flash and 317 KB of esp32s3's
(2026-10-22), and nothing said how much of it the panel and LumiLang call. A census
found 13 KB linked that no caller outside LVGL reaches (13,038 B on esp32c3, 13,157 B on
esp32s3): the default theme's type checks name the textarea and line classes, which pull
in textarea, keyboard, buttonmatrix and most of the line widget. The
owner decided on 2026-10-22 that images link as little LVGL as possible and that LVGL use
is measured and tracked. A growth is fine when it buys something; it is named in the
change that makes it, and LVGL code no caller reaches is switched off, patched out
(UI-92 holds the LVGL patches), or kept with a stated reason.

## accepts

- `tools/lvglcensus.py measure` reports, per image, the LVGL flash linked per module from the image's link map, every linked LVGL byte in exactly one module, and the bytes of each module a linked section outside LVGL reaches through relocations, a reference from LVGL code into another module's class descriptor not followed
- a merged string or constant section counts at its own size before the linker merges it, never the whole pool the map shows on its first member
- the panel job runs `tools/lvglcensus.py check` on every image it builds, main included, from the link maps and objects that build left, with no build of its own
- `benchmarks/lvgl-usage.json` holds each image's LVGL total and every module; a figure above it by any byte fails, naming it, until the change records it with `record` (cause or `unknown`, change, main commit, date), a raise past 256 B also needs a `Budget:` line; one below it, or a module no longer linked, only warns and the scheduled run records it
- a module that links bytes no caller outside LVGL reaches fails unless `benchmarks/lvgl-usage.json` lists it under `dead` for that image with a reason; the check names the LVGL sections that pull it in and the switch that would drop it, where one exists
- `benchmarks/lvgl-usage.json` lists under `refused` the module of every LVGL widget or monitor the panel has replaced, with a reason; `check` fails any image that links a byte of one and names the callers or sections that pulled it in; this replaces the panel job's per-widget `panel.map` greps
- `tools/lvglcensus.py selftest` breaks each rule and is refused, before every check, and shows that a saving warns and that growth in another module next to it still fails
- LVGL's RGB888 draw code (`lv_draw_sw_blend_to_rgb888.c`, the RGB888 arms of the other blenders and of the transform) is linked only at a 24-bit or 32-bit depth: `panel/main/Kconfig.projbuild` defaults its support off below 24 bits, `plugin/host/lv_target_config.h` sets none, and the host's 24-bit and 32-bit reference builds (`ref_lv_config`) turn it on
- textarea, keyboard and buttonmatrix, which no panel, plugin or LumiLang code creates, are switched off in every image (`panel/sdkconfig.defaults`), and `plugin/host/lv_target_config.h`, which `plugin/host/lvconf.py check` re-derives from a built set, sets none of them
- with the OBJECTS guard no shipped image compiles LVGL's object system (`LV_OBJECT_SOURCES`, panel/main/CMakeLists.txt), so a call into it fails the link; `panel/test/test_lvgl_objects_cut.py` builds the host LVGL the same way and is refused one lv_obj_create() call, which links against the host LVGL with objects

## note

2026-10-22: the method is the LVGL usage census of that day. Textarea, keyboard and buttonmatrix
are switched off (the Wi-Fi password field is LumiLang's own input), and so is the line widget (UI-31).
Related: CAP-7 holds the image's totals, this the LVGL inside them.

2026-11-11: patch 0028 guards the software line stroker (LumiLang strokes its own lines); lvglcmp's scale reference arm keeps it.

2026-11-13 (display-fleet#4109): premultiplied ARGB8888 stays on though nothing uses it: without it picture documents drew up to 2.95 % slower on the host, for 8,792 to 23,058 B of flash a chip. Reopen when that draw no longer depends on it.

2026-11-20: RGB888 draw support follows the colour depth, off at 16 bits (every board's): its reason, the horizontal gradient's colour map, ended when UI-170's paint kernel took every gradient. A 24-bit board sets its depth; the lvglcmp raw tier sets it for LVGL's own gradients.
