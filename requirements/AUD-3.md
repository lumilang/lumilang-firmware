# AUD-3 — Audio never leaves the device unless the user turns streaming on, the screen shows when a microphone listens, and the user can mute it

## need

A microphone in a living room is the most sensitive thing this project can ship. The maintainer decided on 2026-10-20 that audio stays on the device by default: no streaming and no recording unless the user switches it on, a visible sign while a microphone is live, and a mute. Published images carry no debug capability that dumps audio or levels.

## accepts

- no source of the audio component reaches the network or storage, and a planted network include is caught (host test `components/board_audio/test/test_board_audio.py`)
- after open the microphones are off until the user allows them (setup key `aon=1` or a saved choice): the driver's stop sequence has run, nothing is read, no sign is lit, and capture_start refuses (same test, over a fake I2S port, with mutants that must turn it red)
- the sign hook runs before the ADC runs and after it stops, also through a play's pause; a mute or switching off ends capture, and a play does not bring the microphones back (same test)
- allow and mute are saved when they change and restored at boot; a store that cannot be read leaves microphones off and muted (same test)
- the state is off, muted, idle or listening; a wake event may leave the device only in idle or listening, as a word and a score that is not retained; the state is the retained payload (same test)
- the screen shows the state on every page, and the user allows and mutes from the touch screen and Home Assistant, the saved choices in the panel's NVS (later slices)
- a detection is published as one event on `disp/<device id>/up/...`, never audio, never `disp/admin`, and nothing is sent while muted (a later slice)
- a streaming or recording feature, when asked for, needs its own requirement naming the opt-in, the sign and the retention; none exists in a published image, and no audio dump or level stream is in one

## note

Software mute only on the Tab5: the schematic gives the microphones no switch the firmware does not own. The register must also require the indicator on the screen (a LumiLang state a plugin shows; plugins never call `lv_*`). Spike 2026-10-20: reports/tab5-voice/spike.md section 5.
