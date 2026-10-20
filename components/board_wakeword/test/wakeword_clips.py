#!/usr/bin/env python3
# @req AUD-2
"""Wake-word accuracy on synthesised clips, host tier: no microphone, no room, no real speaker.

    python3 components/board_wakeword/test/wakeword_clips.py fixtures [DIR] [--voices DIR]
    python3 components/board_wakeword/test/wakeword_clips.py generate DIR [--voices DIR] [--minutes N]
    python3 components/board_wakeword/test/wakeword_clips.py run DIR [--cutoffs 200,235,247]
    python3 components/board_wakeword/test/wakeword_clips.py reference FILE.wav... [--model okay_nabu]

`reference` runs the same clips through ai-edge-litert and pymicro-features (pip install ai-edge-litert pymicro-features), the stack Home Assistant's
own wake-word runs, and prints its largest window mean beside the engine's: the two must agree to a few counts, or the C++ wrapper is not the reference.
`fixtures` writes the few clips test_board_wakeword.py commits (clips/); `generate` speaks the wake word, near-miss words, sentences and noise with Piper (pip install piper-tts; voices from
`python3 -m piper.download_voices`), mixes the wake word into noise at set SNRs and writes 16 kHz mono WAVs. `run` builds the host
engine (TensorFlow Lite Micro reference kernels, pins in ../deps), feeds every clip as a stream and prints the table the report quotes.
Synthesised voices are not people: a number here is an upper bound on what a real room gives. Texts come from /usr/share/common-licenses.
"""
import argparse
import hashlib
import json
import random
import re
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
ROOT = COMPONENT.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import fetchdep  # noqa: E402
RATE = 16000
WORD = ["okay nabu", "Okay, Nabu.", "ok nabu", "Okay Nabu!"]
NEAR = ["okay nava", "okay navy", "hey nabu", "okay babu", "okay naboo", "okay noodle", "okay cabana", "okay google", "hey jarvis",
        "okay computer", "okay nabu nabu not", "OK, a boo", "okay mabu", "okay nabi"]
NOISE_RATIOS = [None, 20, 10, 5]   # dB of the word over the noise; None is no noise beyond the room tone


def speech_clips(voices_directory, texts, voices, seed):
    """(voice name, text, 16 kHz float samples) for each text spoken by each (voice, speaker, length_scale)."""
    import numpy
    from piper import PiperVoice, SynthesisConfig
    from scipy.signal import resample_poly
    generator = random.Random(seed)
    for name, speakers in voices:
        voice = PiperVoice.load(str(Path(voices_directory) / f"{name}.onnx"))
        for text in texts:
            speaker = generator.choice(speakers) if speakers else None
            scale = generator.choice([0.85, 1.0, 1.15])
            config = SynthesisConfig(speaker_id=speaker, length_scale=scale)
            chunks = [chunk.audio_float_array for chunk in voice.synthesize(text, config)]
            audio = numpy.concatenate(chunks) if chunks else numpy.zeros(1, dtype=numpy.float32)
            yield f"{name}-s{speaker}-x{scale}", text, resample_poly(audio, RATE, voice.config.sample_rate).astype(numpy.float32)


def noise_of(kind, seconds, generator):
    import numpy
    count = int(seconds * RATE) + 1
    white = generator.standard_normal(count)
    if kind == "white":
        out = white
    elif kind == "pink":
        spectrum = numpy.fft.rfft(white)
        spectrum /= numpy.sqrt(numpy.maximum(numpy.arange(len(spectrum)), 1))
        out = numpy.fft.irfft(spectrum, count)
    elif kind == "hum":
        time = numpy.arange(count) / RATE
        out = sum(numpy.sin(2 * numpy.pi * 50 * harmonic * time + harmonic) / harmonic for harmonic in range(1, 8)) + 0.05 * white
    elif kind == "clatter":
        out = numpy.zeros(count)
        for _ in range(int(seconds * 3)):
            start = generator.integers(0, count - 2000)
            length = generator.integers(200, 2000)
            out[start:start + length] += white[:length] * numpy.exp(-numpy.arange(length) / (length / 4)) * generator.uniform(1, 5)
    elif kind == "tones":
        out = numpy.zeros(count)
        for start in range(0, count - 4000, 4000):
            out[start:start + 4000] = numpy.sin(2 * numpy.pi * generator.choice([262, 330, 392, 440, 523, 659]) * numpy.arange(4000) / RATE) * numpy.hanning(4000)
    else:
        raise ValueError(kind)
    return out / (numpy.sqrt(numpy.mean(out ** 2)) + 1e-9)


def level_of(signal):
    import numpy
    return float(numpy.sqrt(numpy.mean(numpy.square(signal)))) + 1e-9


def write_wave(path, signal):
    import numpy
    samples_16 = numpy.clip(signal * 32767, -32768, 32767).astype("<i2")
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(RATE)
        out.writeframes(samples_16.tobytes())


def with_room(speech, generator, noise_decibels=None, noise_kind="pink", level=0.1):
    """The speech at about `level` RMS between a second of room tone and a second after, over noise at noise_decibels when given."""
    import numpy
    speech = speech / level_of(speech) * level
    total = numpy.concatenate([numpy.zeros(RATE * 3 // 2), speech, numpy.zeros(RATE)])
    floor = noise_of("pink", len(total) / RATE, generator)[:len(total)] * level * 0.01
    if noise_decibels is not None:
        floor = floor + noise_of(noise_kind, len(total) / RATE, generator)[:len(total)] * level / (10 ** (noise_decibels / 20))
    return numpy.clip(total + floor, -1, 1)


def sentences(count, generator):
    text = " ".join(path.read_text(errors="ignore") for path in sorted(Path("/usr/share/common-licenses").glob("*")) if path.is_file())
    found = [re.sub(r"\s+", " ", match).strip() for match in re.findall(r"[A-Z][^.;:]{40,160}\.", text)]
    generator.shuffle(found)
    return found[:count]


# name, voice, speaker, length scale, text, (SNR in dB over pink noise) or None. Piper draws noise on every run, so a regenerated clip differs: the committed bytes are the fixtures.
# Each ends 0.4 s after the word and the host runner adds the room before it; the *_edge clips and near_okay_noodle sit within 3 of the cutoff.
FIXTURES = [
    ("pos_lessac", "en_US-lessac-medium", None, 1.0, "okay nabu", None),
    ("pos_ryan", "en_US-ryan-high", None, 1.0, "Okay, Nabu.", None),
    ("pos_alan", "en_GB-alan-medium", None, 1.0, "okay nabu", None),
    ("pos_libritts", "en_US-libritts_r-medium", 37, 1.0, "Okay Nabu!", None),
    ("pos_libritts_edge", "en_US-libritts_r-medium", 74, 1.15, "ok nabu", None),
    ("pos_noise10", "en_US-lessac-medium", None, 1.0, "okay nabu", 10),
    ("pos_alan_edge", "en_GB-alan-medium", None, 1.15, "ok nabu", None),
    ("near_hey_nabu", "en_US-lessac-medium", None, 1.0, "hey nabu", None),
    ("near_hey_jarvis", "en_US-lessac-medium", None, 1.0, "hey jarvis", None),
    ("near_okay_noodle", "en_US-lessac-medium", None, 1.0, "okay noodle", None),
    ("neg_sentence", "en_US-lessac-medium", None, 1.0, "This program is distributed in the hope that it will be useful.", None),
]


def fixtures(args):
    import numpy
    from piper import PiperVoice, SynthesisConfig
    from scipy.signal import resample_poly
    out = Path(args.directory)
    out.mkdir(parents=True, exist_ok=True)
    generator = numpy.random.default_rng(1)
    for name, voice_name, speaker, scale, text, noise_decibels in FIXTURES:
        voice = PiperVoice.load(str(Path(args.voices) / f"{voice_name}.onnx"))
        chunks = [chunk.audio_float_array for chunk in voice.synthesize(text, SynthesisConfig(speaker_id=speaker, length_scale=scale))]
        speech = resample_poly(numpy.concatenate(chunks), RATE, voice.config.sample_rate).astype(numpy.float32)
        speech = numpy.concatenate([speech / level_of(speech) * 0.1, numpy.zeros(RATE * 2 // 5)])
        if noise_decibels is not None:
            speech = speech + noise_of("pink", len(speech) / RATE, generator)[:len(speech)] * 0.1 / (10 ** (noise_decibels / 20))
        write_wave(out / f"{name}.wav", numpy.clip(speech, -1, 1))
    print(f"{len(FIXTURES)} clips in {out}")


def generate(args):
    import numpy
    out = Path(args.directory)
    voices = [("en_US-libritts_r-medium", list(range(0, 900, 37))[:16]), ("en_US-lessac-medium", None), ("en_US-ryan-high", None),
              ("en_GB-alan-medium", None)]
    generator = numpy.random.default_rng(1)
    text_generator = random.Random(1)
    for sub in ("pos", "near", "speech", "noise", "echo"):
        (out / sub).mkdir(parents=True, exist_ok=True)
    manifest = []
    for voice, text, speech in speech_clips(args.voices, WORD * 4, voices, 1):
        index = len(manifest)
        for noise_ratio in NOISE_RATIOS:
            for kind in ("pink", "clatter") if noise_ratio is not None else ("pink",):
                name = f"pos/{index:03d}_{voice}_snr{noise_ratio}_{kind}.wav"
                write_wave(out / name, with_room(speech, generator, noise_ratio, kind))
                manifest.append({"file": name, "class": "pos", "text": text, "noise_over_decibels": noise_ratio, "noise": kind})
    for voice, text, speech in speech_clips(args.voices, NEAR, voices, 2):
        name = f"near/{len(manifest):03d}_{voice}_{re.sub('[^a-z]+', '_', text.lower())}.wav"
        write_wave(out / name, with_room(speech, generator))
        manifest.append({"file": name, "class": "near", "text": text})
    # Speech streams: sentences spoken back to back, `minutes` of them in files of about five minutes.
    seconds, stream, number = 0.0, [], 0
    for _voice, _text, speech in speech_clips(args.voices, sentences(int(args.minutes * 60 / 5.5) + 50, text_generator), voices * 400, 3):
        stream.append(speech / level_of(speech) * 0.1)
        stream.append(numpy.zeros(int(RATE * text_generator.uniform(0.2, 0.9))))
        seconds += sum(len(piece) for piece in stream[-2:]) / RATE
        if seconds >= 300:
            name = f"speech/stream_{number:02d}.wav"
            write_wave(out / name, numpy.concatenate(stream))
            manifest.append({"file": name, "class": "speech", "seconds": seconds})
            seconds, stream, number = 0.0, [], number + 1
        if number * 300 >= args.minutes * 60:
            break
    for kind in ("white", "pink", "hum", "clatter", "tones"):
        for level in (0.03, 0.1, 0.3):
            name = f"noise/{kind}_{level}.wav"
            write_wave(out / name, noise_of(kind, 120, generator) * level)
            manifest.append({"file": name, "class": "noise", "seconds": 120})
    # The device's own voice over a spoken wake word, no echo path and no cancellation: the best case for the playback, the worst for the word.
    playback_voice = next(speech_clips(args.voices, [sentences(1, text_generator)[0] + " " + sentences(2, text_generator)[1]], voices[1:2], 5))[2]
    for voice, text, speech in speech_clips(args.voices, WORD * 2, voices[:2], 4):
        base = with_room(speech, generator, None)
        for playback_level in (-20, -10, 0):
            playback = numpy.resize(playback_voice, len(base)) / level_of(playback_voice) * 0.1 * 10 ** (playback_level / 20)
            name = f"echo/{len(manifest):03d}_{voice}_playback{playback_level}dB.wav"
            write_wave(out / name, numpy.clip(base + playback, -1, 1))
            manifest.append({"file": name, "class": "echo", "text": text, "playback_db": playback_level})
    (out / "manifest.json").write_text(json.dumps(manifest, indent=1))
    print(f"{len(manifest)} clips in {out}")


def library():
    """libtflm.a: TensorFlow Lite Micro with reference kernels and the front end, built once per pin and kept in fetchdep's cache."""
    inference_source, features = (fetchdep.source_dir(COMPONENT / "deps" / pin) for pin in ("esp-tflite-micro.json", "micro-speech-features.json"))
    key = hashlib.sha256(f"{inference_source}{features}{(HERE / 'host/Makefile').read_text()}".encode()).hexdigest()[:12]
    cached = fetchdep.cached(f"board-wakeword-tflm-{key}", lambda directory: subprocess.check_call(
        ["make", "-s", "-j4", "-C", str(HERE / "host"), "lib", f"TFLM={inference_source}", f"FEATURES={features}", f"BUILD={directory}"]))
    return cached / "libtflm.a", inference_source, features


def runner(output, engine=COMPONENT / "board_wakeword.cc"):
    """The clip runner linked over `engine` (the real source, or a copy with a slip), written to `output`."""
    archive, inference_source, features = library()
    subprocess.check_call(["make", "-s", "-C", str(HERE / "host"), "runner", f"TFLM={inference_source}", f"FEATURES={features}", f"LIB={archive}", f"ENGINE={engine}",
                           f"OUT={output}"])
    return output


def model_files(model):
    """The model's path and its manifest's numbers."""
    base = fetchdep.source_dir(COMPONENT / "deps" / "wake-word-models.json") / "models" / "v2" / model
    return str(base) + ".tflite", json.loads(Path(str(base) + ".json").read_text())["micro"]


def host_engine(model):
    """The built clip runner and the model's manifest numbers."""
    build = runner(Path(tempfile.mkdtemp()) / "wakeword_clips")
    path, settings = model_files(model)
    return build, path, settings


def collect(args, binary, model, settings):
    """{cutoff: rows} from one engine run per cutoff over every clip, plus the arena the model took."""
    manifest = json.loads((Path(args.directory) / "manifest.json").read_text())
    kinds = {entry["file"]: entry for entry in manifest}
    files = [str(Path(args.directory) / entry["file"]) for entry in manifest]
    arena = int(settings["tensor_arena_size"]) + 8192
    results, arena_used = {}, 0
    for cutoff in [int(value) for value in args.cutoffs.split(",")]:
        text = subprocess.check_output([binary, model, str(cutoff), str(settings["sliding_window_size"]), str(arena), "0", *files], text=True)
        for line in text.splitlines():
            fields = line.split("\t")
            if fields[0] == "arena_used":
                arena_used = int(fields[1])
                continue
            entry = kinds[str(Path(fields[0]).relative_to(args.directory))]
            results.setdefault(cutoff, []).append({**entry, "detections": int(fields[1]), "first_ms": int(fields[2]), "peak": int(fields[3]), "ms": int(fields[4])})
    return results, arena_used


def detected(rows):
    return sum(1 for row in rows if row["detections"])


def print_cutoff(cutoff, rows):
    print(f"\ncutoff {cutoff}/255")
    for kind in ("pos", "near", "echo", "speech", "noise"):
        subset = [row for row in rows if row["class"] == kind]
        if not subset:
            continue
        hours = sum(row["ms"] for row in subset) / 3.6e6
        print(f"  {kind:7} clips {len(subset):4}  with a detection {detected(subset):4}  detections {sum(row['detections'] for row in subset):4}  audio {hours:6.2f} h")
        cells = [("noise_over_decibels", NOISE_RATIOS)] if kind == "pos" else [("playback_db", (-20, -10, 0))] if kind == "echo" else []
        for key, values in cells:
            for value in values:
                cell = [row for row in subset if row[key] == value]
                print(f"          {key} {str(value):>4}: {detected(cell)}/{len(cell)} detected")


def run(args):
    binary, model, settings = host_engine(args.model)
    results, arena_used = collect(args, binary, model, settings)
    print(json.dumps({"arena_used": arena_used, "model": args.model, "micro": settings}))
    for cutoff, rows in results.items():
        print_cutoff(cutoff, rows)
    if args.json:
        Path(args.json).write_text(json.dumps(results, indent=1))


def reference_peak(model_path, settings, wave_path):
    """The largest window mean (0-255) ai-edge-litert and pymicro-features give a clip, warm-up and window as the engine's."""
    import numpy
    from ai_edge_litert.interpreter import Interpreter
    from pymicro_features import MicroFrontend
    with wave.open(str(wave_path), "rb") as clip:
        samples_16 = clip.readframes(clip.getnframes())
    interpreter = Interpreter(model_path=str(model_path))
    interpreter.allocate_tensors()
    source, sink = interpreter.get_input_details()[0], interpreter.get_output_details()[0]
    stride, scale, zero_point = source["shape"][1], *source["quantization"]
    frontend, slices, scores, peak, steps = MicroFrontend(), [], [], 0, 0
    for at in range(0, len(samples_16) - 319, 320):   # 10 ms
        features = frontend.process_samples(samples_16[at:at + 320]).features
        if len(features) != 40:
            continue
        slices.append(numpy.clip(numpy.round(numpy.array(features) / scale + zero_point), -128, 127).astype(numpy.int8))
        if len(slices) < stride:
            continue
        interpreter.set_tensor(source["index"], numpy.stack(slices)[None])
        interpreter.invoke()
        slices.clear()
        scores = (scores + [int(interpreter.get_tensor(sink["index"])[0][0])])[-settings["sliding_window_size"]:]
        steps += 1
        if steps > 33:
            peak = max(peak, sum(scores) // settings["sliding_window_size"])
    return peak


def reference(args):
    binary, model, settings = host_engine(args.model)
    arena = int(settings["tensor_arena_size"]) + 8192
    text = subprocess.check_output([binary, model, "255", str(settings["sliding_window_size"]), str(arena), "0", *args.files], text=True)
    worst = 0
    for line in text.splitlines()[1:]:
        fields = line.split("\t")
        ours, theirs = int(fields[3]), reference_peak(model, settings, fields[0])
        worst = max(worst, abs(ours - theirs))
        print(f"{Path(fields[0]).name:60} engine {ours:3}  reference {theirs:3}")
    print(f"largest difference {worst} of 255")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    fixtures_parser = sub.add_parser("fixtures")
    fixtures_parser.add_argument("directory", nargs="?", default=str(HERE / "clips"))
    fixtures_parser.add_argument("--voices", default="/tmp/voices", help="directory of Piper .onnx voices")
    fixtures_parser.set_defaults(handler=fixtures)
    generate_parser = sub.add_parser("generate")
    generate_parser.add_argument("directory")
    generate_parser.add_argument("--voices", default="/tmp/voices", help="directory of Piper .onnx voices")
    generate_parser.add_argument("--minutes", type=float, default=30, help="minutes of speech streams")
    generate_parser.set_defaults(handler=generate)
    runner = sub.add_parser("run")
    runner.add_argument("directory")
    runner.add_argument("--model", default="okay_nabu")
    runner.add_argument("--cutoffs", default="200,235,247")
    runner.add_argument("--json")
    runner.set_defaults(handler=run)
    check = sub.add_parser("reference")
    check.add_argument("files", nargs="+")
    check.add_argument("--model", default="okay_nabu")
    check.set_defaults(handler=reference)
    args = parser.parse_args()
    args.handler(args)


if __name__ == "__main__":
    main()
