# MEA-20 — The pixel accelerators have one fixed benchmark set and a ledger that reads each merged step against the one before

## need

A change to a pixel kernel or to the rows it is fed is judged on a few documents measured by hand, and the
numbers of one change cannot be read against the next. One command has to measure the same documents the same
way and add a row to a ledger in the repository, so every step shows what it moved and what it made slower,
while the counters it needs never reach a shipped image.

## accepts

- `tools/pixelbench.py run` measures the 7 blend documents, the 102 further documents of lvbase's band and the 4 three-dimensional documents at 480x480 and 320x240, and records per document and size the instructions of build, first draw and step, and the frame hash [QEMU esp32s3]
- the draw is split by counters into rows made, scalar mix, kernel body, kernel head and tail, kernel set-up and row placement
- `tools/pixelbench.py row` appends one row to benchmarks/pixel-ledger.jsonl and `chart` writes benchmarks/pixel-ledger.md, each row against the one before with every slower row named; the first rows are marked as carried when they come from an earlier measurement
- the counters are compiled only under CONFIG_PAINT_METER, which only tools/psramtrace/bench.sdkconfig sets: `tools/pixelbench.py check` fails when any other file sets it, and the loaded sections of the esp32s3-4mb and esp32c3-4mb launcher images with the flag off hold the same bytes as main's [chip build]
- the counters store nothing on any board and are not built for one
- the bench's own flush work (a hash of every flushed byte and the copy into its shadow frame) is wound out of each window's instructions and reported on its own; an empty screen's first draw grows by less than one instruction per extra flushed pixel from 320x240 to 480x480 (`tools/pixelbench.py flushcheck`) [QEMU esp32s3]

## note

Instructions are the ICOUNT register under QEMU, exact on the esp32s3 and not a time: no cache, PSRAM or DMA is modelled. Host callgrind and flash per chip
come from tools/lvbase.py's store and tools/imagebudget.py when given.
