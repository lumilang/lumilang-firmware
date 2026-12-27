#!/usr/bin/env python3
# @req AUD-1 @req AUD-3 @req AUD-9 @req AUD-7 @req AUD-10
"""board_audio on the host: the portable half, and the layer over fakes with esp_codec_dev's own drivers.

    python3 components/board_audio/test/test_board_audio.py          run every check
    python3 components/board_audio/test/test_board_audio.py record   rewrite golden/*.trace from the code
    python3 components/board_audio/test/test_board_audio.py --without-reference   no catalogue rows and no mutants, several of which
                                                                       only those rows catch: the catalogue lives in lumilang-boards,
                                                                       whose CI runs every check against a pinned firmware

test_board_audio.c: the board rows and their tolerant id lookup, the `a...=` line grammar, the tone, the chime, the TDM pick, the 48 to 16 kHz step.
test_board_audio_core.c: board_audio.c over a recorded I2C bus, a fake I2S port and a fake amplifier; the ES8388, ES8311 and ES7210 drivers are esp_codec_dev
1.5.11 (deps/esp-codec-dev.json, the release the firmware takes), compiled for the host; a DAC or plain I2S row plays through the fake port with no part addressed. golden/NAME.trace is the register writes and port events of one
scenario per board kind (Tab5, one ES8311, ES8311 beside ES7210), in order. The Tab5's row is held to the codec and echo_canceller entries of
boards/m5stack-tab5.yml, every other row to its board's audio facts in boards/reference/boards/,
each PDM row to its file's microphone entry. AUD-3's gate: no source of the component reaches the network or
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

GOLDEN = HERE / "golden"
SCENARIOS = ("tab5", "es8311", "es8311_es7210")
REFERENCE = ROOT / "boards/reference/boards"
WITHOUT_REFERENCE = "--without-reference" in sys.argv[1:]
SOURCES = ["test/test_board_audio.c", "test/test_board_audio_core.c", "board_audio_config.c", "board_audio_samples.c", "board_audio_privacy.c", "board_audio.c"]
CODEC_SOURCES = ["esp_codec_dev.c", "esp_codec_dev_vol.c", "esp_codec_dev_if.c", "audio_codec_sw_vol.c", "device/es8388/es8388.c", "device/es8311/es8311.c", "device/es7210/es7210.c"]
SANITIZER_FLAGS = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
INTERRUPTS = re.compile(r"CRITICAL|portDISABLE_INTERRUPTS|portMUX|spinlock|esp_intr_|IRAM_ATTR|DRAM_ATTR")
NETWORK = re.compile(r"lwip|esp_http|esp-mqtt|mqtt_client|esp_wifi|esp_netif|esp_websocket|esp_tls|sys/socket|nvs_flash|esp_vfs|fopen|esp_partition")
MUTANTS = [
    ("board_audio_config.c", 'if (board_io_id_equal(BOARDS[row].board, board_id))', 'if (!strcmp(BOARDS[row].board, board_id))'),
    ("board_audio_config.c", ".slot_left = 0, .slot_right = 2, .slot_reference = 1", ".slot_left = 0, .slot_right = 1, .slot_reference = 2"),
    ("board_audio_config.c", ".codec_address = 0x10", ".codec_address = 0x11"),
    ("board_audio_config.c", "if (!clocked && !seen[KEY_DAC] && !seen[KEY_PDM])", "if (0)"),
    ("board_audio_config.c", "{\"seeed_reterminal_sticky\", PDM_ROW(19, 20, 38, 1)}", "{\"seeed_reterminal_sticky\", PDM_ROW(20, 19, 38, 1)}"),
    ("board_audio_config.c", "if (pins[first] >= 0 && pins[first] == pins[second])", "if (pins[first] == pins[second])"),
    ("board_audio_config.c", "return seen[KEY_MICROPHONE_POWER] && !seen[KEY_PDM] ?", "return 0 ?"),
    ("board_audio_config.c", " && !*after && !board_audio_microphone_is_pdm(wiring);", " && !*after;"),
    ("board_audio_config.c", "int amplifier_gpio = wiring->amplifier_expander_address ? -1 : wiring->amplifier_pin;", "int amplifier_gpio = -1;"),
    ("board_audio_config.c", "if (seen[KEY_PDM] && (wired || seen[KEY_SLOT_MAP])) {", "if (seen[KEY_PDM] && seen[KEY_SLOT_MAP]) {"),
    ("board_audio.c", "error = error != ESP_OK ? error : microphone_power_set(audio, false);", "(void) 0;"),
    ("board_audio.c", "        error = microphone_power_set(audio, true);", "        error = ESP_OK;"),
    ("board_audio.c", "        esp_codec_dev_close(audio->microphones);\n        microphone_power_set(audio, false);", "        esp_codec_dev_close(audio->microphones);"),
    ("board_audio.c", "        indicate(audio, true);   /* before the ADC runs, so the screen never lags the microphones */\n        error = microphone_power_set(audio, true);",
     "        error = microphone_power_set(audio, true);\n        indicate(audio, true);"),
    ("board_audio_config.c", "                return \"a GPIO is named twice\";", "                continue;"),
    ("board_audio_config.c", "if (seen[KEY_DAC] && (wired || seen[KEY_PDM]))", "if (0)"),
    ("board_audio_config.c", ".dac_pin = 26, GPIO_AMPLIFIER(4, 0)", ".dac_pin = 26, GPIO_AMPLIFIER(4, 1)"),
    ("board_audio_config.c", ".dac_pin = 26, .amplifier_pin = -1", ".dac_pin = 25, .amplifier_pin = -1"),
    ("board_audio_samples.c", "+ 32768) >> 8)", ") >> 8)"),
    ("board_audio.c", "    if (dac || plain) {", "    if (plain) {"),
    ("board_audio.c", "    if (dac || plain) {", "    if (dac) {"),
    ("board_audio.c", "bool dac = wiring->dac_pin > 0,", "bool dac = wiring->dac_pin >= 0,"),
    ("board_audio.c", "if (!audio->speaker || !dac) {", "if (!audio->speaker) {"),
    ("board_audio_config.c", '{"jc3248w535", PLAIN_I2S(42, 2, 41)}', '{"jc3248w535", PLAIN_I2S(2, 42, 41)}'),
    ("board_audio_config.c", '{"esp32_8048s070c", PLAIN_I2S(0, 18, 17)}', '{"esp32_8048s070c", PLAIN_I2S(0, 17, 18)}'),
    ("board_audio_config.c", "(registers || (clocked && seen[KEY_AMPLIFIER_EXPANDER]))", "registers"),
    ("board_audio_config.c", "!*after && strcmp(wiring->codec, BOARD_AUDIO_PLAIN_I2S);", "!*after;"),
    ("board_audio_config.c", "wiring->dac_pin ? wiring->dac_pin : -1, amplifier_gpio}", "amplifier_gpio}"),
    ("board_audio_config.c", "    if (clocked\n        && (wiring->i2s[1] < 0", "    if ((wiring->i2s[1] < 0"),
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
    ("board_audio.c", ".use_mclk = wiring->i2s[0] >= 0", ".use_mclk = true"),
    ("board_audio.c", ".no_dac_ref = wiring->slot_reference < 0", ".no_dac_ref = false"),
    ("board_audio.c", "    if (audio->adc_part != audio->codec_part) {\n        audio_codec_delete_codec_if(audio->adc_part);\n    }",
     "    audio_codec_delete_codec_if(audio->adc_part);"),
    ("board_audio.c", "        audio->adc_part = audio->codec_part;   /* deleted once, as the codec's */", "        audio->adc_part = NULL;"),
    ("board_audio_config.c", "PANEL_BUS_PINS(48), GPIO_AMPLIFIER(11, 1), UNSWITCHED_AT_16KHZ}},\n    {\"jc4880p433\"",
     "PANEL_BUS_PINS(48), GPIO_AMPLIFIER(11, 0), UNSWITCHED_AT_16KHZ}},\n    {\"jc4880p433\""),
    ("board_audio_config.c", "#define UNSWITCHED_AT_16KHZ .microphone_power_pin = -1,", "#define UNSWITCHED_AT_16KHZ .microphone_power_pin = 0,"),
    ("board_audio_config.c", ".i2c = {8, 7}, .i2s = {12, 13, 15, 16, 14}", ".i2c = {8, 7}, .i2s = {12, 13, 16, 15, 14}"),
    ("board_audio_config.c", "#define ES8311_MICROPHONE .microphone = \"es8311\", .microphone_address = 0x18", "#define ES8311_MICROPHONE .microphone = \"es8311\", .microphone_address = 0x19"),
    ("board_audio_config.c", "return seen[KEY_AMPLIFIER_CHIP] && !seen[KEY_AMPLIFIER_EXPANDER] ?", "return 0 ?"),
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
    compiled = run(["cc", "-c", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *SANITIZER_FLAGS, "-DCONFIG_CODEC_ES8388_SUPPORT=1", "-DCONFIG_CODEC_ES8311_SUPPORT=1",
                    "-DCONFIG_CODEC_ES7210_SUPPORT=1",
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
    problems += reference_row_problems(program)
    for name in SCENARIOS:
        traced = run([str(program), "trace", name])
        if traced.returncode:
            problems.append(f"the {name} trace scenario failed: {(traced.stdout + traced.stderr).strip()[:300]}")
        elif traced.stdout != (GOLDEN / f"{name}.trace").read_text():
            problems.append(f"the codec trace differs from golden/{name}.trace (python3 components/board_audio/test/test_board_audio.py record, then read the diff)")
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


def audio_problems(audio, keys):
    """The codec and I2S lines against the catalogue's `audio:` block."""
    problems = []
    codec = keys.get("acodec", "").split("@")[0]
    if audio.get("codec") and audio["codec"].lower() != codec:
        problems.append(f"codec {codec}, the catalogue says {audio['codec']}")
    dac = audio.get("dac", audio.get("speaker"))   # an analogue speaker on the chip's DAC, `speaker` as harvested
    if str(dac) != keys.get("adac", "None"):
        problems.append(f"DAC {keys.get('adac')}, the catalogue says {dac}")
    pins = dict(zip(("mclk", "bclk", "ws", "dout", "din"), map(int, keys.get("ai2s", "-1,-1,-1,-1,-1").split(","))))
    return problems + [f"I2S {name} {pins[name]}, the catalogue says {gpio}" for name, gpio in (audio.get("i2s") or {}).items() if pins.get(name) != gpio]


def amplifier_problems(entry, keys):
    """The amplifier switch against the catalogue's GPIO enable or expander `amp_enable` role."""
    amplifier = (entry.get("audio") or {}).get("amp") or {}
    problems = []
    if isinstance(amplifier.get("enable"), int):
        stated = f"{amplifier['enable']}:{0 if amplifier.get('active') == 'low' else 1}"
        problems += [] if keys.get("aampg") == stated else [f"amplifier {keys.get('aampg') or keys.get('aamp')}, the catalogue says GPIO:level {stated}"]
    for expander in entry.get("expanders") or []:
        role = (expander.get("roles") or {}).get("amp_enable")
        stated = role and f"{expander['addr']}:{role['pin']}:{0 if role.get('active') == 'low' else 1}"
        if role and (keys.get("aamp") != stated or keys.get("aampc", "") not in expander.get("chip", "").lower()):
            problems.append(f"amplifier {keys.get('aampc')} {keys.get('aamp')}, the catalogue says {expander.get('chip')} {stated}")
    return problems


def pdm_line(microphone):
    """The setup-line text of a reference file's PDM microphone entry."""
    line = f"apdm={microphone['clk']},{microphone['data']} arate=16000"
    return line + (f" amicpow={microphone['enable']}:{int(microphone['enable_level'] == 'high')}" if "enable" in microphone else "")


def row_problems(board, keys):
    """Where a row's `a...=` keys disagree with its board's audio, amplifier and I2C facts in the reference catalogue."""
    entry = yaml.safe_load((REFERENCE / f"{board}.yaml").read_text())
    if "apdm" in keys:
        microphone = entry.get("microphone") or {}
        stated = pdm_line(microphone) if microphone.get("kind") == "pdm" else "no PDM microphone entry"
        return [] if " ".join(f"{key}={value}" for key, value in keys.items()) == stated else [f"PDM row {keys}, the catalogue says {stated}"]
    problems = audio_problems(entry.get("audio") or {}, keys) + amplifier_problems(entry, keys)
    buses = [(bus.get("sda"), bus.get("scl")) for bus in entry.get("i2c") or []]
    if buses and "abus" in keys and tuple(map(int, keys["abus"].split(","))) not in buses:
        problems.append(f"I2C {keys['abus']}, the catalogue's buses are {buses}")
    return problems


def reference_row_problems(program):
    """Every row but the Tab5's is a catalogue board's, and agrees with the audio, expander and I2C facts the catalogue states for it."""
    problems = []
    if WITHOUT_REFERENCE:
        return problems
    for line in run([str(program), "rows"]).stdout.splitlines():
        board, _, text = line.partition(" ")
        keys = dict(word.split("=", 1) for word in text.split())
        if board == "m5stack-tab5":
            continue
        if not (REFERENCE / f"{board}.yaml").exists():
            problems.append(f"{board}: no such board in boards/reference/boards/")
            continue
        problems += [f"{board}: {problem}" for problem in row_problems(board, keys)]
    return problems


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
    GOLDEN.mkdir(exist_ok=True)
    for name in SCENARIOS:
        (GOLDEN / f"{name}.trace").write_text(run([str(program), "trace", name]).stdout)
        print(f"wrote {(GOLDEN / name).relative_to(ROOT)}.trace")


def main():
    with tempfile.TemporaryDirectory() as work:
        library = codec_library(work)
        if sys.argv[1:] == ["record"]:
            record(work, library)
            return 0
        mutants = [] if WITHOUT_REFERENCE else check_mutants(work, library)
        failures = findings(work, library) + check_board_file(work, library) + check_privacy() + check_interrupts() + check_default_images() + mutants
    caught = "no mutants: run without the catalogue" if WITHOUT_REFERENCE else f"{len(MUTANTS)} mutants caught"
    print("\n".join(failures) if failures else f"ok ({caught})")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
