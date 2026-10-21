#!/usr/bin/env python3
"""test_ota_writes - no firmware call site can write the bootloader or the partition table.

Both are single copies at fixed offsets; an interrupted write there leaves a board that only USB recovers.
The firmware may write flash only through a partition it looked up as `app` or `data`, so this fails on:
  - a raw-address flash write or erase (esp_flash_*, spi_flash_*, esp_rom_spiflash_*, bootloader_flash_*),
    named at all, so a function pointer or macro counts; or a partition built from an address
    (esp_partition_register_external, esp_partition_verify, an esp_partition_t literal);
  - a partition lookup whose type is anything but ESP_PARTITION_TYPE_APP or ESP_PARTITION_TYPE_DATA
    (IDF 6 lists the bootloader and the table as types of their own, and ANY reaches both);
  - an OTA write redirected to a final partition (esp_ota_set_final_partition, esp_https_ota's `.partition`);
  - an sdkconfig that lets esp_flash write the bootloader or table region (SPI_FLASH_DANGEROUS_WRITE_ALLOWED).
It scans every tracked C/C++ source and sdkconfig file but the host doubles that declare the IDF calls.

    python3 tools/test_ota_writes.py            selftest, then check the tree
    python3 tools/test_ota_writes.py check      the tree only
    python3 tools/test_ota_writes.py selftest   every rule fires on a planted line and passes a good one

@req OTA-4
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ("*.c", "*.cpp", "*.h", "*.inc")
SKIPPED = ("plugin/host/", "probe/test/host/")

RAW_WRITES = (
    "esp_flash_write", "esp_flash_write_encrypted", "esp_flash_erase_region", "esp_flash_erase_chip",
    "spi_flash_write", "spi_flash_write_encrypted", "spi_flash_erase_sector", "spi_flash_erase_range",
    "esp_rom_spiflash_write", "esp_rom_spiflash_write_encrypted", "esp_rom_spiflash_erase_sector",
    "esp_rom_spiflash_erase_block", "esp_rom_spiflash_erase_area", "esp_rom_spiflash_erase_chip",
    "bootloader_flash_write", "bootloader_flash_erase_sector", "bootloader_flash_erase_range",
    "esp_partition_register_external", "esp_partition_verify", "esp_ota_set_final_partition",
)
PARTITION_WRITES = ("esp_partition_write", "esp_partition_write_raw", "esp_partition_erase_range",
                    "esp_ota_begin", "esp_https_ota_begin", "esp_https_ota")
LOOKUPS = ("esp_partition_find", "esp_partition_find_first", "esp_partition_find_err",
           "esp_partition_find_first_err")
SAFE_TYPES = ("ESP_PARTITION_TYPE_APP", "ESP_PARTITION_TYPE_DATA")

RAW_NAME = re.compile(r"\b(" + "|".join(RAW_WRITES) + r")\b")
WRITE_CALL = re.compile(r"\b(" + "|".join(PARTITION_WRITES) + r")\s*\(")
LOOKUP_CALL = re.compile(r"\b(" + "|".join(LOOKUPS) + r")\s*\(\s*([^,()]*)")
# A zero literal is size 0, which esp_partition_write() refuses; one with fields can name any address.
PARTITION_LITERAL = re.compile(r"(?:\besp_partition_t\s+\**\s*\w+\s*(?:\[[^\]]*\]\s*)?=\s*|\(\s*esp_partition_t\s*\)\s*)\{(?!\s*0?\s*\})")
OTA_REDIRECT = re.compile(r"\.\s*partition\s*(?:\.\s*(?:staging|final|finalize_with_copy)\b|=\s*\{)")
DANGEROUS_CONFIG = re.compile(r"^\s*(?:#define\s+)?CONFIG_SPI_FLASH_DANGEROUS_WRITE_ALLOWED\b(?:\s*=\s*y|\s+1)",
                              re.MULTILINE)
CODE_NOISE = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.DOTALL)


def code_only(text):
    """`text` with comments and literals blanked, newlines kept, so a match's line number holds."""
    return CODE_NOISE.sub(lambda match: re.sub(r"[^\n]", " ", match.group(0)), text)


def line_of(text, offset):
    return text.count("\n", 0, offset) + 1


def source_findings(path, text):
    """(path, line, reason) for each way this C source can reach the bootloader or table; and its write count."""
    code = code_only(text)
    findings = [(path, line_of(code, match.start()), f"{match.group(1)} reaches flash outside a looked-up app or data partition")
                for match in RAW_NAME.finditer(code)]
    findings += [(path, line_of(code, match.start()), "an esp_partition_t built by hand can name any address")
                 for match in PARTITION_LITERAL.finditer(code)]
    for match in LOOKUP_CALL.finditer(code):
        kind = match.group(2).strip()
        if kind not in SAFE_TYPES:
            findings.append((path, line_of(code, match.start()),
                             f"{match.group(1)}({kind or '?'}, ...) may return the bootloader or the table; look up app or data"))
    findings += [(path, line_of(code, match.start()), "an OTA final partition can be the bootloader or the table")
                 for match in OTA_REDIRECT.finditer(code)]
    return findings, len(WRITE_CALL.findall(code))


def config_findings(path, text):
    return [(path, line_of(text, match.start()), "lets esp_flash write the bootloader and table region")
            for match in DANGEROUS_CONFIG.finditer(text)]


def tracked(patterns):
    listed = subprocess.run(["git", "-C", str(ROOT), "ls-files", "-z", "--", *patterns],
                            capture_output=True, text=True, check=True)
    return [path for path in listed.stdout.split("\0") if path and not path.startswith(SKIPPED)]


def check():
    sources = tracked(SOURCES)
    configs = tracked(("sdkconfig*", "**/sdkconfig*"))
    if not sources or not configs:
        sys.exit("test_ota_writes: git listed no sources or no sdkconfig files; nothing was checked")
    findings, writes = [], 0
    for path in sources:
        found, count = source_findings(path, (ROOT / path).read_text(errors="replace"))
        findings += found
        writes += count
    for path in configs:
        findings += config_findings(path, (ROOT / path).read_text(errors="replace"))
    for path, line, reason in findings:
        print(f"{path}:{line}: {reason}")
    print(f"test_ota_writes: {len(sources)} sources, {len(configs)} sdkconfig files, {writes} partition writes, "
          f"{len(findings)} findings")
    return 1 if findings else 0


PLANTS = {
    "a raw write": "esp_flash_write(NULL, data, 0x0, 4096);",
    "a raw erase": "spi_flash_erase_range(0x8000, 0x1000);",
    "a ROM write": "esp_rom_spiflash_write(0x0, words, 64);",
    "an address-built partition": "esp_partition_register_external(NULL, 0x0, 0x8000, \"x\", 1, 0, &part);",
    "a bootloader lookup": "part = esp_partition_find_first(ESP_PARTITION_TYPE_BOOTLOADER, 0, NULL);",
    "a table lookup": "it = esp_partition_find(ESP_PARTITION_TYPE_PARTITION_TABLE, 0, NULL);",
    "an any-type lookup": "it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);",
    "a lookup by a variable type": "part = esp_partition_find_first(kind, 0, NULL);",
    "an OTA redirect": "esp_ota_set_final_partition(handle, boot, true);",
    "a raw writer kept as a pointer": "writer = esp_flash_write;",
    "a hand-built partition": "static const esp_partition_t boot = {.address = 0, .size = 0x8000};",
    "a hand-built partition literal": "esp_partition_write(&(esp_partition_t) {.address = 0}, 0, data, 1);",
    "an https OTA redirect": "esp_https_ota_config_t config = {.partition.final = boot};",
    "an https OTA redirect block": "esp_https_ota_config_t config = {.partition = {.final = boot}};",
}
GOOD = """
/* esp_flash_write(NULL, data, 0, 1) in a comment is not a call */
const char *why = "spi_flash_erase_range( is only text";
part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NULL);
slot = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
esp_partition_write(slot, 0, data, length);
esp_ota_begin(esp_ota_get_next_update_partition(NULL), size, &handle);
esp_partition_t read_only = found ? *found : (esp_partition_t) {0};
"""


def selftest():
    failed = 0
    for name, line in PLANTS.items():
        found, _ = source_findings("plant.c", "void f(void)\n{\n    " + line + "\n}\n")
        if len(found) != 1 or found[0][1] != 3:
            print(f"selftest: {name} gave {found}, want one finding on line 3")
            failed += 1
    found, writes = source_findings("good.c", GOOD)
    if found or writes != 2:
        print(f"selftest: the good source gave {found} and {writes} writes, want none and 2")
        failed += 1
    if len(config_findings("sdkconfig.x", "CONFIG_X=y\nCONFIG_SPI_FLASH_DANGEROUS_WRITE_ALLOWED=y\n")) != 1 \
            or config_findings("sdkconfig.x", "CONFIG_SPI_FLASH_DANGEROUS_WRITE_ABORTS=y\n"
                               "# CONFIG_SPI_FLASH_DANGEROUS_WRITE_ALLOWED is not set\n"):
        print("selftest: the sdkconfig rule did not fire on ALLOWED=y alone")
        failed += 1
    print(f"test_ota_writes selftest: {len(PLANTS) + 2 - failed}/{len(PLANTS) + 2} ok")
    return 1 if failed else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=("check", "selftest"), help="default: selftest, then check")
    command = parser.parse_args().command
    if command == "selftest":
        return selftest()
    if command == "check":
        return check()
    return selftest() or check()


if __name__ == "__main__":
    sys.exit(main())
