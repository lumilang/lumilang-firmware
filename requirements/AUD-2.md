# AUD-2 — A wake word is found on the device by a model of about 60 KB, and only the detection leaves the engine

## need

A tester wants the Tab5 to react to a spoken word with no cloud service and no account. The engine has to fit beside the display, run offline on 16 kHz audio, take its model as a file, and say only that the word was heard, never keep or return the audio. Its licence and the model's must allow shipping in this repository's images, and a custom word must be trainable without a fee.

## accepts

- over the committed Piper clips the engine detects the word in each `pos_` clip and in no `near_` or `neg_` clip, with the arena and peaks of `components/board_wakeword/test/golden/clips.tsv`, and 5 slips in it turn the test red (host, simulation; `test_board_wakeword.py --engine`, a lab check)
- on the full synthesised set `wakeword_clips.py run` detects at least 85 % of the clean word clips and nothing in 30 minutes or more of speech and noise (cutoff 247: 55 of 64, none in 0.67 h; spike 56 of 64, none in 1.0 h; host, simulation; lab, needs Piper)
- the engine's largest window mean is within 3 of 255 of ai-edge-litert with pymicro-features (`wakeword_clips.py reference`; spike: 2); it takes caller memory for the tensors and returns scores, never samples
- the listener hands a detection to its callback only while microphones are allowed and unmuted, and resets the detector after every detection (host test, fake source and detector, mutants)
- the engine, the front end and the model are Apache-2.0 and listed in `dependencies.yml` (`tools/depinventory.py check`); an esp32p4 build of the bench app links them (lab; flash and RAM in the PR)
- the panel arms the listener as a voice wake source once the wake-source registry's setup line and display-off slices land (display-fleet#2813)
- on a Tab5 the bench app hears "okay nabu" five times in five at 1 m and the near-miss words rarely (a glass test; counts kept)

## note

Engine chosen in the spike (reports/tab5-voice/spike.md): microWakeWord on TensorFlow Lite Micro. ESP-SR's WakeNet is the alternative with echo cancelling (AUD-4); its licence and paid custom words need a decision. Status stays `next` until a board has run it.
