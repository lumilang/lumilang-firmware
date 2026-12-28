# AUD-10 — A board whose speaker amplifier takes I2S itself plays through the same audio layer, with no codec and its enable line on only during a play

## need

Many display boards wire an I2S amplifier (NS4168, MAX98357) straight to the chip: three lines, no codec, sometimes an enable line. A user with such a board gets no sound, because the audio layer drives only codecs on a register bus. Their pins are in the board corpus with vendor citations; one pin written differently in the firmware leaves the board silent.

## accepts

- `acodec=i2s` names a plain I2S output: no bus is needed, unused I2S lines are -1, a line lacking BCLK, LRCLK or the data line a part needs is refused, and so is a GPIO named twice, the enable line included (host test `components/board_audio/test/test_board_audio.py`, mutants must turn it red)
- the rows of jc3248w535, jc8048w550c, esp32_8048s070c and wt32_sc01_plus parse from the `audio` entry of their `boards/reference/boards/<id>.yaml`, in every mutant's run (same test)
- over the fake port, a plain I2S open writes no register and leaves the enable line off; a play switches it on before the first sample and off after the lines stop; volume 40 is 30 dB under 100; capture is refused (same test)
- the bench app links for esp32s3, esp32c3 and esp32p4 (lab; sizes in the PR); no panel, probe or loader build names the component (AUD-1)
- on each board the bench's tone and chime are audible and the enable line is off outside a play (tester test)

## note

Status stays `next` until a board has played. Volume is esp_codec_dev's software scaling, as for the DAC speaker of AUD-9. The amplifier hears one channel or their mix by its own strap; the layer sends the mono samples on both. On jc8048w550c and esp32_8048s070c BCLK is the BOOT strap (IO0) which the panel also reads as its standby key, and LRCLK IO18 is also the touch interrupt on esp32_8048s070c: only a board shows whether audio, key and touch coexist.
