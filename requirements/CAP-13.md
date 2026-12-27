# CAP-13 — Drawing work that a board's hardware can do stays reachable by that hardware, and size work never weakens it

## need

Some boards draw faster than the CPU can: Espressif PPA and 2D-DMA, NXP PXP and VGLite, ST DMA2D, Renesas Dave2D, and the SIMD and vector blend paths (the P4 and S3 PIE, Helium, NEON). LVGL reaches them as draw units that take a draw task (fill, border, image or blit, label or glyph, arc, layer blend). LumiLang's own rasteriser draws some kinds itself; a path that a unit could take but that LumiLang replaces with a CPU-only one is hardware lost without anyone seeing it, and no gate counts it. The engine keeps every such route reachable, or adds a hardware-capable one in the same change. It keeps the neighbouring capabilities too: two software draw units drawing the same pixels, RGB888 (CAP-11), and a specialised rasteriser per processor. A size cut, including `-Os` and a profile flag, never touches a path kept for these.

## accepts

- no change replaces a draw kind that a hardware unit can take (fill, border, image or blit, label or glyph, arc, layer blend) with a CPU-only path unless a hardware-capable route for that kind stays or is added in the same change
- a configuration with two software draw units draws the same pixels as one unit, and stays buildable
- RGB888 stays drawable (CAP-11)
- the rasteriser may be specialised per processor behind a documented flag when the portable path stays and the pixels are identical, or the difference is named
- a path kept for the above is never made smaller or slower by size work: `-Os`, a profile flag or a Kconfig cut leaves it as it is
- a pull request that changes a draw path states in its body, for each changed draw kind, which hardware route it keeps (a unit, or none exists on any supported board, with the board list); the reviewer judges that line until a check can read it
- (not yet observed) a CI check or the review checklist holds the line above; cheapest real step: the pull request step fails a change to a draw path's files (`lumilang/engine/lumilang_*raster*`, `lumilang_paint*`, `lumilang_shadow*`, `lumilang_line_draw*`, `lumilang_image*`, `patches/lvgl`, LVGL draw Kconfig) whose body has no `hw-route:` line
- the known-gaps list below, from the audit in `reports/hw-accel-audit/`, names for each entry a draw kind, its file and the change that made it; an issue for each is still to be opened

## note

Decided 2026-11-24 (DEC-338); reopens if a supported board gains nothing from a unit. No check exists yet. Mechanism: `rast_direct()` writes the layer buffer only while `LV_USE_OS` is 0, so no draw task exists and two draw units or an asynchronous unit cannot take LumiLang's spans. Known gaps, ranked, with causes and routes in `reports/hw-accel-audit/REPORT.txt`: 1 paint kernel `lumilang_paint.inc` #4367; 2 polygon, stroke, path rasteriser `lumilang_poly_raster.inc` #1786; 3 boxes and borders left to LVGL, options off; 3b OS 0; 4 shadow `lumilang_shadow.inc` #3608; 5 image copy `lumilang_cache.inc`; 6 arcs `lumilang_arc.inc` #4476; 7 glyphs `lumilang_text.inc`; 8 3D `lumilang_scene3d.inc`; 9 bar cut `lumilang_bar.inc` #4372; 10 display copy `board_io_dsi.c` #4298. Options off: `LV_USE_PPA`, P4 `LV_USE_DRAW_SW_ASM`, `LUMILANG_LV_NO_*`.
