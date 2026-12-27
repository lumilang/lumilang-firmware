# MEA-10 — One frame's time, split into its phases, is measured on the glass and on the host in one format

## need

A gain under about 15 % cannot be resolved on the glass today: its figures are averages over active and rest
windows or counters that hold the worst value since boot, and the same plain cell read 87.0, 96.9 and 105.8 ms
in one session and the plain hud cell 122.8 ms in one session and about 263 ms in another on one image. A person
or an agent has to be able to say "apply this state change to this screen, draw exactly one frame, tell me its
time by phase", on the board and in the host harness, and get a figure that repeats and a line the two tiers
share, so kernel work, a second core and a cost estimate rest on numbers that hold.

## accepts

- the control verb `FRAME <patch> [back=<patch>] [repeat=N] [warm=W] [flush=on|off] [undo=on|off]` of a lab image waits for an idle panel (no frame in 250 ms, refresh timer paused, no animation; err busy after 5 s), applies the patch through lumilang_patch(), forces one synchronous refresh, and answers one `@@FRAME` line on up/ctrl
- the line carries per case the phases patch, layout, draw, tasks, wait, flush_call and other, which add up to the total, with render, the vsync gate, the tail to flush done and the frame, as median, min, max and the full list, in cycles and ms
- the line carries the painted pixels, the dirty areas, the bands, the draw tasks queued, the busy time of each core, the heap minimum and the LVGL pool maximum before and after, and the image's version string and commit
- every stamp is taken on the chip: no broker round trip is in a figure
- with `flush=off` the verb answers a render that wrote nothing to the panel and waited for no frame end; the same case with flush on is longer by the flush figures
- a frame that drew no pixel is reported as drew 0, never as 0 ms
- the host harness's `host_render --frame '<patch>' --repeat N` in a build with the switch prints the same keys in ns, and under callgrind each phase carries its instruction count (`python3 tools/framebench.py host`, which needs the private module)
- the same case 30 times in a row on one image on the Tab5 gives min, median, max and standard deviation in cycles and percent of the median, and the median of 10 forced frames repeats within 3 % between two sessions of that image, or the report names the cause of the difference or states the floor [glass]
- hypothesis: the P4's cycle counter counts at the CPU clock in this image without being switched on (the run's own cycles-per-microsecond check says so)
- hypothesis: the first copy of each refresh waiting for a DSI frame end (HW-182) is the main cause of the plain cell's spread, and flush=off removes it from render figures

## note

The code that measures lives in lumilang/private-devtools (private-devtools/debug/framebench); the firmware carries only the stamp seams of MEA-12.
