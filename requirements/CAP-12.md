# CAP-12 — A shipped image keeps LVGL's L8 blend path, checked in its configuration, its link and a drawn e-paper frame

## need

E-paper is supported, and its board draws through LVGL's L8 blenders (UI-96). The maintainer ruled that L8 may be off only in the
small test image (the smallest working build, display-fleet#4389); display-fleet#4414 tried to switch it off in the 4 MB
classes and the P4 and was closed on that ruling. Nothing in CI said so, and the flash ceiling (CI-53) pays for the code the
whole time, so a cleanup could drop it unseen. Three checks fail when a shipped image loses it, each saying e-paper is supported.

## accepts

- `python3 tools/l8check.py config` reads, for each class `plugin/targets.json` publishes, the fragments `plugc.py` hands its build and fails one that turns `CONFIG_LV_DRAW_SW_SUPPORT_L8` off; `EXCEPTIONS` names the only classes allowed, each with a reason, and holds `esp32c3-4mb` (no PSRAM, where the e-paper frame lives) until the small test image has a chip image of its own
- `python3 tools/l8check.py link --built FILE` fails an image CI built whose `panel.map` links neither `lv_draw_sw_blend_color_to_l8` nor `lv_draw_sw_blend_image_to_l8`, whatever its configuration says; `selftest` shows each rule refuse
- `python3 lumilang/test_colour_format.py` draws a document through the e-paper L8 frame (`--color l8` and `--color epd`) and fails a frame whose hash is not `lumilang/epaper_l8_golden.json`'s
- the three fail on the 4 MB S3 image with `CONFIG_LV_DRAW_SW_SUPPORT_L8=n` and pass on main
- (not yet observed) the first pull request that touches an image's configuration runs the checks green on CI

## note

`esp32c3-4mb` already turns L8 off on main (sdkconfig.esp32c3-4mb); it is excepted, not decided. Whether the class keeps the exception is open.
