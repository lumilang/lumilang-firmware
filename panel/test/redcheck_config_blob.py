#!/usr/bin/env python3
"""Show test_config_blob failing when a rule of the configuration blob is broken.

    python3 panel/test/redcheck_config_blob.py [--help]

Each mutant breaks one rule in a copy of panel/main/panel_config.c under a temporary directory, builds test_config_blob.c
against it (PANEL_CONFIG_SOURCE) and expects it red. NOT RED, BROKEN MUTATION, or a test not green on the unbroken tree
exits non-zero. The tree is never written. Needs cc. @req DEV-46 @req DEV-21
"""

import subprocess
import sys
import tempfile
from pathlib import Path

TEST = Path(__file__).resolve().parent
SOURCE = TEST.parent / "main" / "panel_config.c"
HOST = TEST.parent.parent / "plugin" / "host"
BOARD_IO = TEST.parent.parent / "components" / "board_io"

# (rule, old text, new text): old occurs once in panel_config.c.
MUTANTS = [
    ("the keys go before the blob is written", "    result = sink ? blob_write(handle, sink) : ESP_OK;",
     "    result = drop_per_key(handle, keep);\n    result = sink ? blob_write(handle, sink) : ESP_OK;"),
    ("a blob is trusted without reading it back", "if (result == ESP_OK && (size != sink->length || memcmp(back, sink->bytes, size))) {",
     "if (0) {"),
    ("the CRC is not checked", "if (crc32_of(blob + BLOB_HEADER, size - BLOB_HEADER) != little_endian(blob + 3, 4)) {", "if (0) {"),
    ("an unknown version is read", "if (size >= 1 && blob[0] != BLOB_VERSION) {", "if (0) {"),
    ("the keys go while the image is on probation", "if (result == ESP_OK && !panel_ota_unconfirmed()) {", "if (result == ESP_OK) {"),
    ("id is not erased first", 'esp_err_t result = nvs_erase_key(handle, "id");', "esp_err_t result = ESP_OK;"),
    ("an unreadable blob does not fall back to panelprev", "esp_err_t previous = read_ns(PREV_NS, out);",
     "esp_err_t previous = got + 0 * read_ns(PREV_NS, out);"),
    ("a setup line over an unreadable blob empties panelprev", "return unreadable_blob(got) ? ESP_OK : erase_ns(PREV_NS);",
     "return erase_ns(PREV_NS);"),
    ("restore does not swap", "esp_err_t result = has == ESP_OK ? store_ns(PREV_NS, current) : erase_ns(PREV_NS);",
     "esp_err_t result = has == ESP_OK ? ESP_OK : erase_ns(PREV_NS);"),
    ("the move writes a key the old image never wrote", "    nvs_release_iterator(cursor);\n    return whole &&",
     "    nvs_release_iterator(cursor);\n    record_integer(sink, \"k0\", -1);\n    return whole &&"),
    ("NVS that cannot start aborts", "    s_nvs_error = answer;\n", "    if (answer != ESP_OK) {\n        abort();\n    }\n    s_nvs_error = answer;\n"),
    ("any answer erases NVS", "return answer == ESP_ERR_NVS_NO_FREE_PAGES || answer == ESP_ERR_NVS_NEW_VERSION_FOUND;", "return answer != ESP_OK;"),
    ("no second start after the erase", "esp_err_t again = erased == ESP_OK ? nvs_flash_init() : erased;", "esp_err_t again = erased;"),
    ("the erase is not remembered", "            remember_erase(answer, whole);\n", "            (void) remember_erase;\n"),
    ("a refused erase report is dropped", "!send(LINES[s_erased_why == ESP_ERR_NVS_NEW_VERSION_FOUND][s_erase_kept])", "!(send(LINES[0][0]) || 1)"),
    ("Wi-Fi and identity are not written back", "            whole = carry_in(carried) && whole;\n", "            whole = whole && carry_in(NULL);\n"),
    ("nothing is read before the erase", "    *whole = found && nvs_flash_init_partition_ptr(&read_only) == ESP_OK;\n", "    *whole = found && read_only.readonly && false;\n"),
    ("the read is mounted read-write", "    read_only.readonly = true;\n", ""),
    ("an unreadable NVS is reported as kept", "            remember_erase(answer, whole);\n", "            remember_erase(answer, true);\n"),
    ("bat1 and bat3 lose their default 0", "field->fallback == ABSENT_BAT ? 0 : fallback", "fallback"),
    ("rot no longer defaults to the mounting", "field->fallback == ABSENT_MOUNT ? out->rotation_mount : FALLBACK[field->fallback]",
     "FALLBACK[field->fallback]"),
    ("a flag is stored as 0", "uint8_t byte = *(const bool *) at;", "uint8_t byte = 0 * *(const bool *) at;"),
    ("no k0 no longer takes the board file's keys", "    if (!number_stored(source, \"k0\")) {\n        memset(out->keys", "    if (0) {\n        memset(out->keys"),
    ("a load reads past NVS that is down", 'if (s_nvs_error != ESP_OK) {   /* @req DEV-21 */\n        unset(', "if (0) {\n        unset("),
]


def build_and_run(source, scratch):
    fake = scratch / "fake_nvs_big.c"
    fake.write_text((HOST / "platform" / "fake_nvs.c").read_text().replace("#define MAX_ENTRIES 96", "#define MAX_ENTRIES 4096"))
    binary = scratch / "test_config_blob"
    build = subprocess.run(
        ["cc", "-Wall", "-Wextra", "-Werror", f'-DPANEL_CONFIG_SOURCE="{source}"', "-o", str(binary), str(TEST / "test_config_blob.c"),
         str(TEST.parent / "main" / "wake_line.c"), str(BOARD_IO / "board_io_wake.c"), str(BOARD_IO / "board_io_power.c"),
         str(BOARD_IO / "board_io_out.c"), str(BOARD_IO / "board_io_part.c"), f"-I{scratch}", f"-I{TEST.parent / 'main'}", f"-I{BOARD_IO / 'include'}",
         f"-I{HOST / 'shim'}", f"-I{HOST / 'platform'}", "-lm"], capture_output=True, text=True, check=False)
    if build.returncode != 0:
        return None, build.stderr[-600:]
    run = subprocess.run([str(binary)], cwd=TEST, capture_output=True, text=True, check=False)
    return run.returncode == 0, run.stdout


def main():
    if len(sys.argv) > 1:
        print(__doc__)
        return 0 if sys.argv[1] in ("-h", "--help") else 2
    original = SOURCE.read_text()
    bad = 0
    with tempfile.TemporaryDirectory() as directory:
        scratch = Path(directory)
        green, output = build_and_run(SOURCE, scratch)
        if not green:
            print("the unbroken tree is not green:\n" + output)
            return 1
        for rule, old, new in MUTANTS:
            if original.count(old) != 1:
                print(f"BROKEN MUTATION  {rule}: the text to break is not in panel_config.c once")
                bad += 1
                continue
            mutant = scratch / "panel_config.c"
            mutant.write_text(original.replace(old, new))
            green, output = build_and_run(mutant, scratch)
            failed = [line.strip() for line in (output or "").splitlines() if line.startswith("FAIL")]
            verdict = "BROKEN MUTATION" if green is None else "NOT RED" if green else "red"
            bad += verdict != "red"
            print(f"{verdict:<16} {rule}" + (f": {failed[0]}" if failed else f"\n{output}" if green is None else ""))
    print(f"{len(MUTANTS) - bad} of {len(MUTANTS)} mutants red")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
