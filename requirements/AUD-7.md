# AUD-7 — A board whose only microphone is a PDM part captures through the audio layer, and a switched microphone is unpowered outside capture

## need

The Seeed reTerminal Sticky and E1001 carry one PDM microphone wired to the chip, with no codec, no register bus and a load switch on its supply. A user of such a board needs the same capture, privacy mute and listening sign as a codec board. A microphone with its own switch is the one place where "off" can mean unpowered, so it is powered only while capture runs.

## accepts

- each board's row comes from a vendor document cited beside it, and equals the line `apdm=CLK,DIN amicpow=GPIO:LEVEL` and the `microphone` entry of its `boards/reference/boards/<id>.yaml`; a PDM line with a codec, bus or I2S key, a pin named twice, or a switch with no microphone is refused whole (host test `components/board_audio/test/test_board_audio.py`, mutants must turn it red)
- over a fake port, the switch is driven off at open and close; capture lights the sign, then powers the microphone, then starts the decoder in one 16 kHz slot, and stops in the reverse order; a mute cuts power; a board without a switch never has one called; playback is refused (same test)
- the bench app with the PDM path links for esp32s3 and esp32p4 against ESP-IDF; no panel, probe or loader build names the component (lab; sizes in the PR)
- on each board the bench app's levels rise with sound, the switch pin is at its off level outside capture, and the first samples after power are usable (glass, not yet run)

## note

Status stays `next` until a board has run it. The PDM decoder and its filter are the chip's (ESP-IDF `i2s_pdm`, port 0); the host test shows what the layer asks of the port, not what the microphone delivers. The Elecrow CrowPanel Advanced 10.1's V1.0-V1.3 have a PDM microphone too (its reference file), but the board's one id carries V2.0's ES8311 row; a revision check is needed before V1.x can capture.
