# DEV-27 — A panel whose display task stops making progress resets itself within seconds, and says why after the reset

## need

A panel whose display task stops making progress, in a wait that never ends or a loop that never returns, freezes the screen, the touch and the control channel while the network side may stay up. Only a reset recovers it, and every minute before it is a minute of dead glass. A watchdog timeout stretched for another purpose turned one such stall on a Tab5 into several minutes of silence before the reset.

## accepts

- The display task (LVGL, the control channel, the plugin ticks) completes a pass of its loop at least every 30 s; a panel whose task does not is reset by the timer's hardware stage, whatever the task is executing
- The task watchdog's timeout is that 30 s: no other feature stretches it, and no operation on the display task blocks longer without saying it is alive (an e-paper's BUSY wait, host-tested)
- After the reset, up/health names it: reset is the task-watchdog reason, fault.cause is "ui stalled", and the fault record holds the task and the address where it was stuck
- up/health carries the longest pass of that loop, since boot and over the last full minute and this one, so the timeout can be tightened from figures the boards report
- Every panel image has it: every target and plugin set, dev and release. `app_main` starts it with no build option, Kconfig gate or plugin able to leave it out
- The watchdog runs before the first screen is built, so a boot's first screen is held to the same 30 s (`panel/test/qemu_watchdog.py --only first`, QEMU esp32c3)
- Proved in QEMU as far as QEMU can: a display task blocked in a wait, and one spinning, are each overdue after 30 s and the watchdog's own expiry path resets with the cause "ui stalled"; QEMU delivers no timer-group interrupt (esp32c3 and esp32s3), so the hardware reset is proved only on glass
- A panel that sleeps passes the check from its ordinary loop, which a check and a transfer run beside (there is no separate lean path), and a transfer that reports nothing for two minutes is let go with its sleep lease (a real build; the stall rule has no host test)

## note

2026-10-20: the timeout is 30 s, not 15 s, until the figures above come back from real boards (Tab5, e-paper, others); tighten it then. The maintainer decided that the five-minute liveness reset guards an agent's control only and never plain operation (DEV-41). The earlier design armed it at boot and fed it by the log client, so a silent broker restarted an untouched panel. Its 300 s timeout was never needed by a long operation: the task watchdog has one timeout, and the liveness user rode on it. Nothing on the display task runs longer than 30 s today (updates, scans and fetches run on their own tasks) except an e-paper's wait for BUSY, up to 35 s on a tri-colour panel, which feeds the watchdog as it waits; display-fleet#2618, display-fleet#2676.
