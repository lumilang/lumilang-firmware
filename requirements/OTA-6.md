# OTA-6 — A panel can be restarted from a distance, and cannot be rolled back by accident

## need

A panel on a wall could be rebooted only from beside it: the control channel
(LAB-13) had no restart verb, so the only remote reset was an OTA install, two
megabytes to cause a reboot (PLG-37 names the gap).

What makes it more than a verb is probation: until a new slot is confirmed
(OTA-1, OTA-4), any reset boots the slot it replaced, so a reboot verb is also
a remote rollback trigger, and a board rolled back by accident needs somebody
present. An image that comes up without the network stays unconfirmed
indefinitely, exactly when a reboot is most wanted. Two guards: the verb takes
the board's own id as payload so a mistyped id reboots nobody, and during
probation the override is a sentence that reports what is given up. The
acknowledgement is required too: a reboot whose reply never arrives looks like
a crash.

## accepts

- a running panel can be restarted over the control channel it already carries, with one verb, the same `@@` replies and the same refusals on a console, in the emulator and over a broker
- the verb names the board it restarts: a line naming another board, or naming none, restarts nothing and answers with which board it actually reached
- while the running image is on probation the verb refuses and says that a restart would roll this board back to the image before it, and the refusal names the way through
- the way through is a sentence somebody has to mean rather than a flag typed by habit, and taking it reports what is being given up - which image is being abandoned, and that it will not come back
- the acknowledgement carries the reason for the restart and is flushed and given time to be delivered before the reset, sized for a broker rather than for a UART, and it is not silenced by the channel's quiet prefix
- nothing about the restart is persisted: it is a reset, so the image, the composed set, the OTA hold and the per-board push approval come back exactly as flash holds them
- a board on the fleet's own set answers the verb over `disp/<id>/dn/ctrl` and comes back, with the boot log to say so
- the acknowledgement is observed arriving on `disp/<id>/up/ctrl` before the board goes down, on a real board rather than in the emulator
- a restart ordered while a battery panel sleeps runs at its next wake, if the broker keeps its session, and is refused on probation as before (not built or tested here: it needs a broker that keeps the session)

## note

Proven on QEMU (esp32c3, `espsim run launcher`): a line naming no board or
another board is refused (answering with this board's name); `RESTARTED` is
not `RESTART`; an unrecognised trailing word or one after the override is
refused; the quiet `!` prefix silences nothing; the accepted form answers
`@@OK RESTART <id>` and `@@RESTART {...}`, reboots (`RTC_SW_CPU_RST`) and
answers `ALIVE`. The probation branch was exercised with the predicate forced
true, since QEMU never reads pending-verify. Cost on a real esp32s3 link: 32 B
of `.bss` and 1,622 B of flash. Unmet, needing glass: that a real panel comes
back, and that the acknowledgement reaches `disp/<id>/up/ctrl` before the
radio dies; the 1500 ms settle follows the existing restart paths, not a
measurement here. A `glass:` line and those two lines move this to `done`.

