# LAB-17 — A headless lab runs the panel's UI loop, not just its boot

## need

A tinylab booted `panel` to `@@READY` and answered `ALIVE` but gave no
`@@MEM`, `@@INFO` or widget tree, and no plugin `tick()` ran after the first
pass (display-fleet#505). A full lab did all of it: `ALIVE` is answered inline
on the console task, the other verbs by the loop that runs `plug_tick()`, so
the guest was alive and its UI loop was not.

The cause: the display driver waits on a bit that only a host display refresh
clears, and QEMU with no display backend never refreshes, so such a guest
hangs for ever. A headless tier that cannot service the display cannot claim
to run anything after the first frame. The lab skill said a tinylab proves the
image "boots and answers over the serial control channel", naming a deferred
verb as evidence, so a headless boot was accepted as proof of work it could
not witness.

## accepts

- `SIM_DISPLAY=none` runs QEMU with `-display sdl` and `SDL_VIDEODRIVER=dummy`, and clears `DISPLAY` from the child's environment so an inherited one cannot silently turn a headless run back into an X run
- a tinylab — no X server, no `Xvfb`, no `xdpyinfo`, no `python3-xlib` in the image — boots the panel and then answers `MEM` with `@@MEM`, `INFO` with `@@INFO`, `HEALTH` with `@@HEALTH`, returns a widget tree for `espsim tree --json`, and calls a plugin's `tick()` repeatedly, all on the same image that a `-display none` boot answers only `ALIVE` on
- `espsim send MEM` and `espsim send HEALTH` print the answer they receive; both were missing from the reply pattern, so each printed "espsim: no reply" over an `@@MEM`/`@@HEALTH` line sitting in the serial log
- a start-up failure while headless names SDL's dummy driver as what is required, and says plainly that `-display none` is not the fallback
- `espsim wait-boot` — and therefore `espsim run`, and every caller of either — sends `MEM` after `@@READY` and fails if it goes unanswered, naming the UI loop rather than reporting "no reply"; `SIM_NO_LOOP_CHECK=1` skips it
- that gate fires on the defect itself: `SIM_QEMU_ARGS="-display none"` puts a boot back into #505's configuration (QEMU takes the last `-display`), and `wait-boot` refuses it instead of printing "booted"
- what the tier cannot do is unchanged: `espsim shot`, `desktop`, `frame` and the VNC bridge still refuse, and a full lab is still what has pixels

## note

A regression, not a limitation: the vendored display driver carried a patch
deleting the busy-wait, and display-fleet#467 replaced it with the unpatched
managed package. Restoring the patch was rejected as a mask. The fix gives
QEMU a refresh with SDL's dummy video driver, which has no window and needs
nothing a tinylab lacks. Over 10 s QEMU used 10.40 s of CPU with `-display
none` and 2.97 s with the dummy driver, at 3.5 MB more RSS. `wait-boot` now
proves the loop on every boot, not in one test case, using `MEM` (deferred,
same loop body as `plug_tick()`, nothing a set leaves out can fail it) at the
cost of one round trip; `ALIVE` cannot be the probe. Filed separately: with
the upstream wait back, a QEMU-tier frame is refresh-bound at about 30 Hz, not
the 6.9 ms `board_qemu.c` records.

