# AUD-5 — Capture and inference run beside the display without a cyan band or a missed frame

## need

The Tab5's DSI scan-out, the CPU and the PPA share the PSRAM bus, and the cyan flashes on this board are not understood. A microphone feature that adds a steady DMA stream and a periodic inference must not make them worse, and the engine's task and arena must be sized from a boot, not a guess.

## accepts

- the audio and wake word components mask no interrupt and register none, so only another part's flash window or cache sync delays capture, and capture delays nobody's (host test, a planted case caught)
- built with the I2S interrupt kept in IRAM (`CONFIG_I2S_ISR_IRAM_SAFE`, what a cache-safe DSI interrupt needs of capture) the wake word bench links and its I2S handler sits in IRAM; the IRAM it costs is stated (lab link; figure in the PR)
- the model's weights are read from flash-mapped rodata and the arena and tensors from internal RAM, so the engine adds no steady PSRAM traffic (lab link: symbol addresses; the bench logs the heap)
- capture stops before an OTA's first flash write and starts after its last (a panel slice)
- with capture and inference running, ten minutes of full-screen updates show no cyan flash and the longest frame interval stays at or under its value with capture off (tester test on a development panel build with the voice components and the frame-interval diagnostic)
- the listener task's stack and the arena are the sizes a boot measured, with the high-water mark in the log (tester test display-fleet#2790)

## note

No default image links the voice components (AUD-1), so the coexistence test waits for a development switch that does. Capture is 16 kHz x 4 slots x 2 B = 128 KB/s of DMA, 0.12 % of the 106.5 MB/s scan-out [calc]. The P4's PIE kernels needed 8 KiB of task stack in ESPHome's micro_wake_word; the listener uses 8 KiB until a boot says otherwise. Mechanisms and the diagnostic: reports/tab5-freeze/cyan-revisit.md sections 2 and 6.
