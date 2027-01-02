# FMT-31 — The panel's own screens are packed into one FMT-14 bundle and read piece by piece as they are parsed; no document's decoded text is held whole

## need

The firmware's own screens (the board-settings check, the network picker and its password page, and the documents in
the system layers: the navigation bar, the console strip, the FPS graph, the gesture handle, the settings sheet) are
LumiLang documents. Stored deflated they take about a third of their text in flash, in the bundle FMT-14 already
defines, read by the engine's own inflate (figures in the note). On a board without PSRAM an inflated text beside the parse and
the build is the largest block of all: the pairing screen's is 32 KB of a 64 KB peak. So no document is held whole as
decoded text, whatever brings it. The navigation bar stays plain text in flash: a decoder borrows memory, and a bar
that fails to load leaves the panel without back and home.

## accepts

- each built-in screen document is a `.lumi.json` file in `panel/main/screens/`; no document text is a C literal in `panel/main`
- the image build packs every such file but the navigation bar's (`sys_nav`), minified and deflated, into one FMT-14 bundle compiled into the image, and compiles the navigation bar's minified text in as a plain C string; a file that is not JSON fails the build naming it
- a packed document is decoded through a 4 KB window straight into its parse, whatever brings it: a built-in screen, a server (FMT-34), an app's view; its whole decoded text stands nowhere but in the files `panel/test/test_builtin_docs.py` lists, each with its reason, and that test fails on another call that unpacks one whole
- one helper, `builtin_document()`, names a built-in screen for any lumilang load (screen, layer, overlay); one already up takes its new state and is not read again; a missing entry or a failed read is logged with its name and reason, the screen up stays, and no memory is answered as no memory
- a system layer's document (`sys_nav`, `sys_console`, `sys_fps`, `sys_gesture`, `sys_settings`) is loaded into the layer of its name: the navigation bar from its plain text in flash, the others poured; a load refused for any reason closes its layer; a later change of what the layer shows is a state patch that reads nothing
- the decoder borrows LVGL's pool, on LVGL's own task only, else the heap above its reserve, and gives it back before the build
- a host test reads every entry back from the packed bundle, and the navigation bar's plain text from the C it compiles to, equal to its minified file but for the blanks around an expression's operators, finds every `sys.` verb a document emits defined in `panel/main`, and the console document's line count equal to `net_console.c`'s
- a host test loads the pairing screen from its text and in pieces: the same tree in every state, at a lower peak of memory
- the layer test loads the navigation bar into its layer while the bundle holds no entry for it
- the board-settings check draws the same pixels from the bundle as from the literal (13 shots), and the network screens load unchanged; the console and FPS graph keep their layer tests, a screen swap included, and the navigation scenarios meet what they met with the literal

## note

Plain text in flash is no copy in memory: the navigation bar, a plugin's view written as a C string and the three
screens shown after a failure stay as they are. Whole decoded texts left: a stored Python app's script and document
(joined for the interpreter), the question before an app's code runs (completed in its text), and the display test and
display options, which C writes.

Measured 2026-11-14 over the nine documents [host]: as C literals 9,195 B; zlib level 9 per entry 3,675 B, in an
FMT-14 bundle 4,503 B (828 B of index, names and digests); raw deflate with a shared 1 KiB dictionary 3,037 B
plus the dictionary, so a dictionary does not pay at this size; one solid stream 2,119 B, but every load would
inflate all nine. The image figures per chip are in the PR.
