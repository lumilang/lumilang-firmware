# FMT-31 — The panel's own screen documents are packed deflated into one FMT-14 bundle at build time and inflated one at a time at load

## need

The firmware's own screens (the board-settings check, the network picker and its password page, and the
documents in the system layers: the navigation bar, the console strip, the FPS graph, the
gesture handle, the settings sheet) are LumiLang documents compiled in as C string literals: 9,195 B of flash per
chip for the first nine. Stored deflated they take about a third. FMT-14 already defines a bundle with a
per-entry deflate codec read by the ROM's tinfl, so the firmware's documents use that format and reader rather
than one of their own (design and figures: the bundle design study, section B; the comparison of
storage forms is in this entry's note). The navigation bar stays plain text: an inflate borrows about 11 KB of
heap, and a bar that fails to load leaves the panel without back and home.

## accepts

- each built-in screen document is a `.lumi.json` file in `panel/main/screens/`; no document text is a C literal in `panel/main`
- the image build packs every such file but the navigation bar's (`sys_nav`), minified and deflated, into one FMT-14 bundle compiled into the image, and compiles the navigation bar's minified text in as a plain C string; a file that is not JSON fails the build naming it
- one helper, `builtin_doc()`, opens that bundle with the port's ops and returns one entry's text inflated into a heap buffer the caller frees; a missing entry or a failed read is logged with the entry's name and the reader's reason, and the caller leaves the glass as it is
- a system layer's document (`sys_nav`, `sys_console`, `sys_fps`, `sys_gesture`, `sys_settings`) is loaded into the layer of its name by `builtin_layer_load()`: the navigation bar from its plain text, with no inflate or heap copy, the others inflated through `builtin_doc()` and freed once parsed; a later change of what the layer shows is a state patch that inflates nothing
- a host test reads every entry back from the packed bundle, and the navigation bar's plain text from the C it compiles to, equal to its minified file, finds every `sys.` verb a document emits defined in `panel/main`, and the console document's line count equal to `net_console.c`'s
- the layer test loads the navigation bar into its layer while the bundle holds no entry for it
- the board-settings check draws the same pixels from the bundle as from the literal (13 shots), and the network screens load unchanged; the console and FPS graph keep their layer tests, a screen swap included, and the navigation scenarios meet what they met with the literal

- an image with no PSRAM (`CONFIG_SPIRAM` off) compiles the settings sheet (`sys_settings`) as plain text too, so opening it
  inflates nothing and holds no 11.4 KB copy while it builds; its bytes are flash (host test of `screenpack --plain`)

## note

Measured 2026-11-14 over the nine documents [host]: as C literals 9,195 B; zlib level 9 per entry 3,675 B, in an
FMT-14 bundle 4,503 B (828 B of index, names and digests); raw deflate with a shared 1 KiB dictionary 3,037 B
plus the dictionary, so a dictionary does not pay at this size; one solid stream 2,119 B, but every load would
inflate all nine. The image figures per chip are in the PR.
