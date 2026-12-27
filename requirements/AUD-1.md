# AUD-1 — A board with a codec, microphones and a speaker amplifier plays and captures sound through one optional audio layer that no default image links

## need

The M5Stack Tab5 has an ES8388 codec, an ES7210 four-channel ADC with two microphones and a loopback channel, and a speaker amplifier switched by an expander pin. Nothing in the firmware drives them. A voice feature needs capture and playback, but a board without them must not pay for the code, and no image may leave an amplifier or a microphone running by default. The wiring is spread over a pin map, a schematic and two vendor sources, and one wrong pin leaves the board silent or the amplifier on. Most other boards with a speaker (Guition's ESP32-P4 panels, Waveshare's ESP32-S3 and ESP32-P4 touch panels, Seeed's reTerminal D1001, Elecrow's CrowPanel 10.1 V2.0, Freenove's FNK0104S) carry an ES8311 codec instead, often as their only microphone too, with the amplifier enable on a GPIO or an expander line; a user with such a board needs the same layer to drive it.

## accepts

- a board's audio wiring is one row by board_io's id lookup, or one line of `a...=` keys that parses to the same row or is refused whole with the reason; every row's line gives the row back (host test `components/board_audio/test/test_board_audio.py`, mutants must turn it red)
- the Tab5's row equals its `codec` and `echo_canceller` entries; every other row agrees with the codec, I2S, amplifier and I2C facts of its board in `boards/reference/boards/`, and a row for a board not there is refused (same test)
- over esp_codec_dev 1.5.11's ES8388, ES8311 and ES7210 drivers and a recorded I2C bus, open, a play, a capture, a play during capture, a mute and close write the registers of `components/board_audio/test/golden/{tab5,es8311,es8311_es7210}.trace` in order: the Tab5, one ES8311 for speaker and microphone (opened once, in both directions), an ES8311 beside an ES7210 (same test)
- an ES8311 clocks from MCLK when its row wires one and from BCLK otherwise; its microphone is the left slot of a two-slot frame, captured in plain stereo I2S, which every chip's I2S has; an amplifier enable sits on a GPIO, a PI4IOE5V6408, a TCA9554 or a TCA9535-map expander line (same test; the expander kinds are board_io's)
- the amplifier is off before any part is touched, on only while the DAC runs, off after close; capture is off after open; a play pauses capture and resumes it only if it ran unmuted; a part that does not answer fails the open and leaves nothing on (same test, fake port)
- the test tone and the chime fill the length and level asked, fade without a click and are the same however they are cut into pieces (same test)
- no panel, probe or loader build names the component; esp32p4 and esp32s3 builds of its bench app link against ESP-IDF (lab; sizes in the PR)
- on a Tab5 the bench app's tone and chime are audible, the amplifier pin is low outside a play, and every capture slot returns samples (tester test display-fleet#2790; boot log kept)

## note

Status stays `next` until a board has run it. The ES8311 rows have not run on a board: sound, the microphone's level and the amplifier's polarity on glass are open for each. The codec registers are esp_codec_dev's: the host test shows what the layer sends a part, not what a part does with it. Slice plan: reports/tab5-voice/spike.md.
