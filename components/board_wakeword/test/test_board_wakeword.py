#!/usr/bin/env python3
# @req AUD-2 @req AUD-3 @req AUD-4
"""board_wakeword on the host: the listener and the privacy gate always, the engine over committed clips on request.

    python3 components/board_wakeword/test/test_board_wakeword.py            the listener over fakes, mutants, the network gate (CI, under 5 s)
    python3 components/board_wakeword/test/test_board_wakeword.py --engine   also the engine over clips/ against golden/clips.tsv (builds TensorFlow Lite Micro:
                                                                             minutes on a cold fetchdep cache, so a lab check, not a PR gate)
    python3 components/board_wakeword/test/test_board_wakeword.py record     rewrite golden/clips.tsv from the engine

The clips are Piper voices (wakeword_clips.py fixtures), not people; the table pins what the engine does with them, reference kernels, no ESP-NN.
Host tier, simulation: it says nothing about a microphone, a room or the P4's kernels.
"""
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
ROOT = COMPONENT.parent.parent
sys.path.insert(0, str(ROOT / "components/board_audio/test"))
sys.path.insert(0, str(HERE))
import test_board_audio as audio_test  # noqa: E402

GOLDEN = HERE / "golden" / "clips.tsv"
LISTENER_SOURCES = [HERE / "test_board_wakeword_listener.c", COMPONENT / "board_wakeword_listener.c", ROOT / "components/board_audio/board_audio_privacy.c"]
ARENA_BYTES = 32768
CUTOFF = 247   # okay_nabu's probability_cutoff 0.97 of 255
LEAD_MS = 1200
LISTENER_MUTANTS = [
    ("board_wakeword_listener.c", "    if (board_audio_privacy_event_allowed(listener->state(listener->context))) {", "    if (1) {"),
    ("board_wakeword_listener.c", "    listener->reset(listener->context);", "    (void) listener->reset;"),
    ("board_wakeword_listener.c", "    if (error != ESP_OK || !listener->detect(", "    if (!listener->detect("),
    ("board_wakeword_listener.c", "    listener->reset(listener->context);   /* the callback", "    if (0) listener->reset(listener->context);   /* the callback"),
]
ENGINE_MUTANTS = [
    ("board_wakeword.cc", "if (sum <= (unsigned) engine->cutoff * (unsigned) engine->window) {", "if (sum <= 1) {"),
    ("board_wakeword.cc", "engine->warmup_left = kWarmupSteps;", "engine->warmup_left = 0;"),
    ("board_wakeword.cc", "uint8_t mean = (uint8_t) (sum / (unsigned) engine->window);", "uint8_t mean = largest;"),
    ("board_wakeword.cc", "int32_t value = ((int32_t) feature * 256 + 333) / 666 - 128;", "int32_t value = ((int32_t) feature * 256 + 333) / 600 - 128;"),
    ("board_wakeword.cc", "engine->quiet_left = engine->quiet_steps;", "engine->quiet_left = 0;"),
]


def run(command):
    return subprocess.run(command, capture_output=True, text=True)


def listener_findings(directory, work):
    """The listener test built over `directory`'s copy of the sources: [] when it passes."""
    program = Path(work) / f"listener-{Path(directory).name}"
    sources = [str(Path(directory) / path.name) if path.parent == COMPONENT else str(path) for path in LISTENER_SOURCES]
    built = run(["cc", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(COMPONENT / "include"), "-I", str(ROOT / "components/board_audio/include"),
                 "-I", str(ROOT / "plugin/host/shim"), "-o", str(program), *sources])
    if built.returncode:
        return [f"listener test does not build: {built.stderr.strip()[:400]}"]
    ran = run([str(program)])
    return [] if ran.returncode == 0 else [f"test_board_wakeword_listener.c: {ran.stdout.strip()[:400]}"]


def mutant_directory(work, index, name, old, new):
    text = (COMPONENT / name).read_text()
    if old not in text:
        return None, f"mutant text not found in {name}: {old}"
    directory = Path(work) / f"mutant{index}"
    directory.mkdir()
    (directory / name).write_text(text.replace(old, new, 1))
    return directory, ""


def listener_mutant(index, work):
    name, old, new = LISTENER_MUTANTS[index]
    directory, problem = mutant_directory(work, index, name, old, new)
    if problem:
        return problem
    return "" if listener_findings(directory, work) else f"a slip in {name} was not caught: {old.strip()} -> {new.strip()}"


def engine_table(engine_source, work, name):
    """The runner's rows over clips/ for an engine source: arena line then 'clip, detections, first ms, peak, ms' per clip."""
    import wakeword_clips
    path, settings = wakeword_clips.model_files("okay_nabu")
    binary = wakeword_clips.runner(Path(work) / name, engine_source)
    clips = sorted((HERE / "clips").glob("*.wav"))
    ran = run([str(binary), path, str(CUTOFF), str(settings["sliding_window_size"]), str(ARENA_BYTES), str(LEAD_MS), *map(str, clips)])
    if ran.returncode:
        return None, ran.stderr.strip()[:300]
    return "\n".join(line.replace(str(HERE / "clips") + "/", "") for line in ran.stdout.splitlines()) + "\n", ""


def engine_findings(engine_source, work, name):
    table, problem = engine_table(engine_source, work, name)
    if table is None:
        return [f"the engine runner failed: {problem}"]
    found = []
    for line in table.splitlines()[1:]:
        clip, detections = line.split("\t")[:2]
        wanted = clip.startswith("pos_")
        if (int(detections) > 0) != wanted:
            found.append(f"{clip}: {detections} detection(s), {'one wanted' if wanted else 'none wanted'}")
    if table != GOLDEN.read_text():
        found.append("the engine's table differs from golden/clips.tsv (python3 components/board_wakeword/test/test_board_wakeword.py record, then read the diff)")
    return found


def engine_mutant(index, work):
    name, old, new = ENGINE_MUTANTS[index]
    directory, problem = mutant_directory(work, 100 + index, name, old, new)
    if problem:
        return problem
    return "" if engine_findings(directory / name, work, f"engine-mutant{index}") else f"a slip in {name} was not caught: {old.strip()} -> {new.strip()}"


def engine_refusals(work):
    """A tensor arena too small for the model is refused, not run."""
    import wakeword_clips
    path, settings = wakeword_clips.model_files("okay_nabu")
    binary = wakeword_clips.runner(Path(work) / "refusal")
    clip = next((HERE / "clips").glob("pos_*.wav"))
    ran = run([str(binary), path, str(CUTOFF), str(settings["sliding_window_size"]), "1000", "0", str(clip)])
    return [] if ran.returncode == 2 and "refused" in ran.stderr else ["an arena of 1000 bytes was not refused"]


def main():
    arguments = sys.argv[1:]
    with tempfile.TemporaryDirectory() as work:
        if arguments == ["record"]:
            table, problem = engine_table(COMPONENT / "board_wakeword.cc", work, "record")
            if table is None:
                raise SystemExit(problem)
            GOLDEN.parent.mkdir(exist_ok=True)
            GOLDEN.write_text(table)
            print(f"wrote {GOLDEN.relative_to(ROOT)}")
            return 0
        failures = listener_findings(COMPONENT, work) + audio_test.check_privacy(COMPONENT) + audio_test.check_interrupts(COMPONENT) + audio_test.check_default_images("board_wakeword")
        with ThreadPoolExecutor(max_workers=4) as pool:
            failures += [text for text in pool.map(lambda index: listener_mutant(index, work), range(len(LISTENER_MUTANTS))) if text]
            if arguments == ["--engine"]:
                failures += engine_findings(COMPONENT / "board_wakeword.cc", work, "engine") + engine_refusals(work)
                failures += [text for text in pool.map(lambda index: engine_mutant(index, work), range(len(ENGINE_MUTANTS))) if text]
    mutants = len(LISTENER_MUTANTS) + (len(ENGINE_MUTANTS) if arguments == ["--engine"] else 0)
    print("\n".join(failures) if failures else f"ok ({mutants} mutants caught)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
