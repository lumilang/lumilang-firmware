#!/usr/bin/env python3
# @req AUD-1 @req AUD-3
"""board_audio on the host: the portable half, and the layer over fakes with esp_codec_dev's own drivers.

    python3 components/board_audio/test/test_board_audio.py          run every check
    python3 components/board_audio/test/test_board_audio.py record   rewrite golden/tab5.trace from the code

test_board_audio.c: the board row and its tolerant id lookup, the `a...=` line grammar, the tone, the chime, the TDM pick, the 48 to 16 kHz step.
test_board_audio_core.c: board_audio.c over a recorded I2C bus, a fake I2S port and a fake amplifier; the ES8388 and ES7210 drivers are esp_codec_dev
1.5.11 (deps/esp-codec-dev.json, the release the firmware takes), compiled for the host. golden/tab5.trace is the register writes and port events of one
scenario, in order. The row is held to the codec and echo_canceller entries of boards/m5stack-tab5.yml. AUD-3's gate: no source of the component reaches the network or
storage, and a planted network header is caught. Mutants: each slip put into a copy of the sources must turn a check red.
Host tier: the trace shows what the code sends a part, not what a part does with it; sound, samples and timing are for the board.
"""
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
ROOT = COMPONENT.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import fetchdep  # noqa: E402

GOLDEN = HERE / "golden" / "tab5.trace"
SOURCES = ["test/test_board_audio.c", "test/test_board_audio_core.c", "board_audio_config.c", "board_audio_samples.c", "board_audio_privacy.c", "board_audio.c"]
CODEC_SOURCES = ["esp_codec_dev.c", "esp_codec_dev_vol.c", "esp_codec_dev_if.c", "audio_codec_sw_vol.c", "device/es8388/es8388.c", "device/es7210/es7210.c"]
SANITIZER_FLAGS = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
INTERRUPTS = re.compile(r"CRITICAL|portDISABLE_INTERRUPTS|portMUX|spinlock|esp_intr_|IRAM_ATTR|DRAM_ATTR")
NETWORK = re.compile(r"lwip|esp_http|esp-mqtt|mqtt_client|esp_wifi|esp_netif|esp_websocket|esp_tls|sys/socket|nvs_flash|esp_vfs|fopen|esp_partition")
MUTANTS = [
    ("board_audio_config.c", 'if (board_io_id_equal(BOARDS[row].board, board_id))', 'if (!strcmp(BOARDS[row].board, board_id))'),
    ("board_audio_config.c", ".slot_left = 0, .slot_right = 2, .slot_reference = 1", ".slot_left = 0, .slot_right = 1, .slot_reference = 2"),
    ("board_audio_config.c", ".codec_address = 0x10", ".codec_address = 0x11"),
    ("board_audio_config.c", "if (!seen[KEY_CODEC] && !seen[KEY_MICROPHONE])", "if (0)"),
    ("board_audio_config.c", "return \"a GPIO is named twice\";", "continue;"),
    ("board_audio_samples.c", "float envelope = index < fade", "float envelope = 1.0f; (void) fade; float unused = index < fade"),
    ("board_audio_samples.c", "(float) cycles / (float) rate_hz)", "(float) index * hz / (float) rate_hz)"),
    ("board_audio_samples.c", "if (++downsampler->phase < 3)", "if (++downsampler->phase < 2)"),
    ("board_audio.c", "esp_err_t error = amplifier_set(audio, false);", "esp_err_t error = ESP_OK;"),
    ("board_audio.c", "        indicate(audio, true);", "        (void) indicate;"),
    ("board_audio.c", "error = amplifier_set(audio, true);", "error = ESP_OK;"),
    ("board_audio.c", "    board_audio_capture_stop(audio);\n    audio->platform.lock", "    audio->platform.lock"),
    ("board_audio.c", "if (!audio->choices.allowed || audio->choices.muted) {\n        error", "if (audio->choices.muted) {\n        error"),
    ("board_audio.c", "if (!choices.allowed || choices.muted) {\n        board_audio_capture_stop(audio);", "if (0) {\n        board_audio_capture_stop(audio);"),
    ("board_audio.c", "if (changed && audio->store.save) {", "if (audio->store.save) {"),
    ("board_audio.c", "        esp_codec_dev_close(audio->microphones);\n    } else if (audio->microphones) {", "    } else if (audio->microphones) {"),
    ("board_audio_privacy.c", "    default:\n        return (board_audio_privacy_saved_t) {.allowed = false, .muted = true};", "    default:\n        return stored;"),
    ("board_audio_privacy.c", "return state == BOARD_AUDIO_PRIVACY_IDLE ||", "return state == BOARD_AUDIO_PRIVACY_MUTED || state == BOARD_AUDIO_PRIVACY_IDLE ||"),
    ("board_audio_config.c", "wiring->allowed_at_start = value[0] == '1';", "wiring->allowed_at_start = 1;"),
    ("board_audio.c", ".channel_mask = (uint16_t) ((1u << slots) - 1u)", ".channel_mask = 0"),
    ("board_audio.c", "bool resume = audio->capturing;", "bool resume = true;"),
    ("board_audio.c", "    audio->platform.close(audio->platform.context);\n    free(audio->mono_fast);", "    free(audio->mono_fast);"),
    ("board_audio.c", "#define MICROPHONE_GAIN_DECIBELS 30.0f", "#define MICROPHONE_GAIN_DECIBELS 24.0f"),
]


def run(command):
    return subprocess.run(command, capture_output=True, text=True)


def codec_library(work):
    """esp_codec_dev's objects, compiled once into `work`; the drivers need <stdlib.h> that ESP-IDF's headers bring in."""
    source = fetchdep.source_dir(COMPONENT / "deps" / "esp-codec-dev.json")
    includes = [f"-I{source / sub}" for sub in ("include", "interface", "device/include", "device/priv_include")]
    objects = []
    for name in CODEC_SOURCES:
        target = Path(work) / (Path(name).stem + ".o")
        build = run(["cc", "-c", "-O1", "-w", "-include", "stdlib.h", "-include", "string.h", *includes, f"-I{ROOT / 'plugin/host/shim'}", "-o", str(target),
                     str(source / name)])
        if build.returncode:
            raise SystemExit(f"esp_codec_dev did not compile: {build.stderr.strip()[-600:]}")
        objects.append(str(target))
    return objects, includes


def compile_object(source, target, includes):
    compiled = run(["cc", "-c", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *SANITIZER_FLAGS, "-DCONFIG_CODEC_ES8388_SUPPORT=1", "-DCONFIG_CODEC_ES7210_SUPPORT=1",
                    "-I", str(COMPONENT / "include"), "-I", str(HERE), "-I", str(ROOT / "components/board_io/include"), "-I", str(ROOT / "plugin/host/shim"), *includes,
                    "-o", str(target), str(source)])
    return "" if not compiled.returncode else compiled.stderr


def build(work, library, replaced=None, output=None):
    """The test program over the component, objects kept in `work`. `replaced` is (source name, a copy of it) compiled instead, into `output`."""
    objects, includes = library
    linked = []
    for name in [*SOURCES, "../board_io/board_io_power.c"]:
        swapped = replaced and replaced[0] == name
        source, target = (replaced[1], Path(output) / "swapped.o") if swapped else (COMPONENT / name, Path(work) / f"{Path(name).stem}.o")
        errors = "" if target.exists() and not swapped else compile_object(source, target, includes)
        if errors:
            return None, errors
        linked.append(str(target))
    program = Path(output or work) / "test_board_audio"
    linked_ok = run(["cc", *SANITIZER_FLAGS, "-o", str(program), *linked, *objects, "-lm"])
    return (program, "") if not linked_ok.returncode else (None, linked_ok.stderr)


def findings(work, library, replaced=None, output=None):
    """Every way the program disagrees: its own checks, then the trace against the golden file."""
    program, errors = build(work, library, replaced, output)
    if not program:
        return [f"does not build: {errors.strip()[:600]}"]
    ran = run([str(program)])
    problems = [] if ran.returncode == 0 else [f"test_board_audio.c: {(ran.stdout + ran.stderr).strip()[:600]}"]
    traced = run([str(program), "trace"])
    if traced.returncode:
        problems.append(f"the trace scenario failed: {(traced.stdout + traced.stderr).strip()[:300]}")
    elif traced.stdout != GOLDEN.read_text():
        problems.append("the codec trace differs from golden/tab5.trace (python3 components/board_audio/test/test_board_audio.py record, then read the diff)")
    return problems


def board_line(board):
    """The setup-line text of the board file's codec and echo_canceller entries."""
    parts = {part["name"]: part for part in board["peripherals"]}
    codec, adc = parts["codec"], parts["echo_canceller"]
    pins = board[codec["bus"]]["pins"]
    slots = [adc["slots"][name] for name in ("left", "right", "reference", "headset")]
    i2s = [codec["i2s"][name] for name in ("mclk", "bclk", "lrclk", "dout", "din")]
    enable = codec["enable"]
    return (f"acodec={codec['part']}@{codec['addr']} amic={adc['part']}@{adc['addr']}/{adc['slots']['count']} amicmap={','.join(map(str, slots))} "
            f"abus={pins['sda']},{pins['scl']} ai2s={','.join(map(str, i2s))} aamp={enable['expander']}:{enable['pin']}:{int(enable['level'] == 'high')}")


def check_board_file(work, library):
    """The row is the board file's: the entries, as a line, parse to the same wiring; both parts share the bus the line names."""
    board = yaml.safe_load((ROOT / "boards/m5stack-tab5.yml").read_text())
    parts = {part["name"]: part for part in board["peripherals"]}
    found = [] if parts["codec"]["bus"] == parts["echo_canceller"]["bus"] else ["boards/m5stack-tab5.yml: the codec and the ADC are on different buses"]
    program, errors = build(work, library)
    if not program:
        return found + [f"does not build: {errors.strip()[:300]}"]
    compared = run([str(program), "row-equals-line", board_line(board)])
    return found + ([f"boards/m5stack-tab5.yml: {compared.stdout.strip()}"] if compared.returncode else [])


def component_lines(component):
    """(file name, stripped line) over the component's own sources, headers and build file."""
    paths = [*component.glob("*.c"), *component.glob("*.cc"), *(component / "include").glob("*.h"), component / "CMakeLists.txt"]
    return [(path.name, line.strip()) for path in paths for line in path.read_text().splitlines()]


def check_privacy(component=COMPONENT):
    """AUD-3: no network, no storage in the component, and the gate sees one when planted."""
    found = [f"{name}: {line}" for name, line in component_lines(component) if NETWORK.search(line)]
    problems = ["the audio component reaches the network or storage: " + "; ".join(found)] if found else []
    if not NETWORK.search('#include "esp_http_client.h"') or not NETWORK.search("REQUIRES lwip"):
        problems.append("the privacy gate does not see a network include")
    return problems


def check_interrupts(component=COMPONENT):
    """AUD-5: the component masks no interrupt and owns none, and the gate sees one when planted."""
    found = [f"{name}: {line}" for name, line in component_lines(component) if INTERRUPTS.search(line)]
    problems = ["the audio component masks or registers an interrupt: " + "; ".join(found)] if found else []
    if not INTERRUPTS.search("portENTER_CRITICAL(&lock);") or not INTERRUPTS.search("void IRAM_ATTR isr(void *context)"):
        problems.append("the interrupt gate does not see a critical section or an IRAM handler")
    return problems


def check_default_images(component="board_audio"):
    """AUD-1: no panel, probe or loader build names the component."""
    named = [str(path.relative_to(ROOT)) for tree in ("panel", "probe", "loader") for path in (ROOT / tree).rglob("CMakeLists.txt")
             if component in path.read_text() and not {"sets", "build"} & set(path.parts)]   # build: a step's scratch copy of the tree
    return [f"a default image names {component}: {', '.join(named)}"] if named else []


def mutant_caught(index, work, library):
    """The failure text if the slip is not caught, else ''."""
    name, old, new = MUTANTS[index]
    text = (COMPONENT / name).read_text()
    if old not in text:
        return f"mutant text not found in {name}: {old}"
    directory = Path(work) / f"mutant{index}"
    directory.mkdir()
    (directory / Path(name).name).write_text(text.replace(old, new, 1))
    found = findings(work, library, (name, directory / Path(name).name), directory)
    return "" if found else f"a slip in {name} was not caught: {old} -> {new}"


def check_mutants(work, library):
    """Mutants build one changed object each and run four at a time."""
    with ThreadPoolExecutor(max_workers=4) as pool:
        return [text for text in pool.map(lambda index: mutant_caught(index, work, library), range(len(MUTANTS))) if text]


def record(work, library):
    program, errors = build(work, library)
    if not program:
        raise SystemExit(errors)
    GOLDEN.parent.mkdir(exist_ok=True)
    GOLDEN.write_text(run([str(program), "trace"]).stdout)
    print(f"wrote {GOLDEN.relative_to(ROOT)}")


def main():
    with tempfile.TemporaryDirectory() as work:
        library = codec_library(work)
        if sys.argv[1:] == ["record"]:
            record(work, library)
            return 0
        failures = findings(work, library) + check_board_file(work, library) + check_privacy() + check_interrupts() + check_default_images() + check_mutants(work, library)
    print("\n".join(failures) if failures else f"ok ({len(MUTANTS)} mutants caught)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
