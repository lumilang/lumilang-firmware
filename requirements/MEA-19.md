# MEA-19 — A glass benchmark writes a timeline of what it sent and heard, and says when the board went silent and came back

## need

When a board crashes during or after a benchmark, nobody can say which command came last, when the board
stopped answering, or what its internal RAM was; the broker log had to be searched afterwards. The bench tool
has to keep that record itself, from what it already sends and what the board already publishes, without
adding a message to the board or a round trip to a measured window.

## accepts

- a run of tools/framebench.py writes OUT/timeline.jsonl: each command sent (time, topic, size, verb), each answer with its latency, each health report (up_ms, reset, version, heap_int, heap_int_min), each status and crash record, and a summary last
- with nothing live for max(10 s, 2.5 health intervals) (150 s at the 60 s default) the tool writes when the board went silent, the last command and the last heap_int_min, sends nothing more, keeps listening, and records the reset reason, uptime and crash record on return, or that it did not return
- the timeline only listens, on a second connection: on the QEMU esp32s3 bench sequence the median answer latency with and without it differs by less than the spread without it, and the image built from the branch is byte for byte main's [QEMU]
- on QEMU esp32s3 a board whose emulator is stopped mid-run gets a timeline naming the last command, the silence and no return, and one restarted by a planted fault gets the silence, reset reason, uptime and crash record [QEMU]
- the timeline stores nothing on any board and sends nothing a board keeps

## note

Not shown on glass: no board of the owner's was touched. The board has no reboot counter by design (ctrl_channel.c's health comment); a
restart is an up_ms that falls or a reset reason that changes. Broker connects are seen through the board's
retained status topic, not the broker's log.
