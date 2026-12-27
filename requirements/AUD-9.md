# AUD-9 — A board whose speaker is the chip's own DAC into an analogue amplifier plays through the same optional audio layer

## need

Cheap ESP32 display boards (the Hosyond E32R40T, the Sunton ESP32-2432S028R) have no codec: GPIO26, one of the ESP32's two DAC outputs, drives an SC8002B amplifier through an RC filter, on the E32R40T behind an enable line that is active low. A user with such a board gets no sound today, because the audio layer only drives codecs on I2C and I2S. The DAC is 8-bit, so a volume curve made for a codec leaves it near silent.

## accepts

- a wiring's `dac_pin` (line key `adac=GPIO`, 0 none, since no chip has a DAC output on GPIO0) plays through the chip's DAC with no part, I2C or I2S; a line that names a DAC with a codec, a microphone or a bus, or names a GPIO twice, the amplifier's included, is refused whole (host test `components/board_audio/test/test_board_audio.py`, mutants)
- the E32R40T's row is DAC 26 with the amplifier on GPIO 4, low enables; the ESP32-2432S028R's is DAC 26 with no switch (its SC8002B SHUTDOWN is grounded); each row agrees with the DAC and amplifier facts of its `boards/reference/boards/<id>.yaml`, and a codec row has no DAC pin (same test)
- over the fake port the amplifier is off at open and after close, on before the first sample and cut after the DAC stops; nothing is addressed on a bus; capture answers not supported; volume 40 is 18 dB under 100 (same test)
- a 16-bit sample becomes the 8-bit code `(sample + 32768) >> 8` from the left channel (same test)
- the bench app builds for esp32 with the DAC path and for esp32p4 and esp32s3 without it; no default image names the component (lab, sizes in the PR)
- on an E32R40T and a 2432S028R the bench's tone and chime are audible without a click at start or end, and IO4 is high outside a play (glass, not yet run)

## note

Status stays `next` until a board has run it. The ESP32's default DAC clock goes no lower than 19.6 kHz, so the 16 kHz voice rate takes the APLL. A DAC speaker with an I2S microphone would need two data paths and is refused until a board needs it.
