#!/usr/bin/env python3
"""Show test_ota_probation failing when a rule of panel/main/ota_probation.c is broken.

    python3 panel/test/redcheck_ota_probation.py

Each mutant breaks one rule in a copy of the core under a temporary directory, builds the test against it and expects
it red. A mutant the test does not see prints NOT RED, one that does not build prints BROKEN MUTATION; either exits
non-zero, as does a test that is not green on the unbroken core. The tree is never written. @req OTA-4 @req OTA-21
@req OTA-23
"""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

TEST_DIRECTORY = Path(__file__).resolve().parent
MAIN_DIRECTORY = TEST_DIRECTORY.parent / "main"
SHIM_DIRECTORY = TEST_DIRECTORY.parents[1] / "plugin" / "host" / "shim"   # esp_system.h's reset reasons

# (rule, old text, new text): old occurs once in ota_probation.c.
MUTANTS = [
    ("an address alone does not confirm (the old rule)",
     "if (!has_credentials || origin_answered || broker_seen) return OTA_PROBATION_CONFIRM;",
     "(void) has_credentials; (void) origin_answered; (void) broker_seen; return OTA_PROBATION_CONFIRM;"),
    ("a broker session keeps the image whatever the store says (OTA-20)",
     "|| broker_seen) return", "|| (broker_seen && false)) return"),
    ("the loop runs a minute first",
     "if (loop_ms < OTA_PROBATION_MINIMUM_MS) return OTA_PROBATION_WAIT;", ""),
    ("an image whose display did not start is not kept (OTA-4)",
     "if (!screen_shown) return OTA_PROBATION_ROLL_BACK;", "(void) screen_shown;"),
    ("an image that never answers is rolled back",
     "return loop_ms >= OTA_PROBATION_DEADLINE_MS ? OTA_PROBATION_ROLL_BACK : OTA_PROBATION_WAIT;",
     "return OTA_PROBATION_WAIT;"),
    ("a board with no credentials is not refused",
     "if (!has_credentials || origin_answered || broker_seen)", "(void) has_credentials; if (origin_answered || broker_seen)"),
    ("a crash reset is counted (OTA-21)",
     "return reset_was_fault(why) && count < UINT8_MAX ?", "return (reset_was_fault(why) && false) && count < UINT8_MAX ?"),
    ("a brownout is not counted (OTA-21)",
     "return reset_was_fault(why) && count < UINT8_MAX ?", "return (reset_was_fault(why) || why == ESP_RST_BROWNOUT) && count < UINT8_MAX ?"),
    ("the loop ends at the third crash (OTA-21)",
     "return count >= OTA_CRASHES_MAX;", "return count > OTA_CRASHES_MAX + 5;"),
    ("a rollback costs a try, not the release",
     "return count > OTA_TRIES_MAX;", "return count > 1;"),
    ("a version is refused after its tries",
     "return count > OTA_TRIES_MAX;", "(void) count; return false;"),
    ("the count follows the version",
     "if (strcmp(tried, version)) return 1;", "if (strcmp(tried, version)) return (uint8_t) (count + 1);"),
    ("a version has a bounded number of restarts to receive (OTA-23)",
     "kept->restarts >= OTA_RECEIVE_RESTARTS || ", ""),
    ("the receive-only mark goes as it is read (OTA-23)",
     "    kept->receive_next = 0;\n", ""),
    ("a power-on clears the record (OTA-23)",
     "if (kept->magic != RECEIVE_MAGIC)", "if (kept->magic == 0)"),
    ("a newer version has restarts of its own (OTA-23)",
     "        kept->restarts = 0;\n", ""),
    ("versions taking turns are bounded too (OTA-23)",
     " || kept->all >= OTA_RECEIVE_RESTARTS_ALL", ""),
]


def verdict(source, work):
    """'green', 'red' or 'broken' for test_ota_probation built against `source`."""
    core = work / "ota_probation.c"
    core.write_text(source)
    binary = work / "test_ota_probation"
    built = subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-o", str(binary), str(TEST_DIRECTORY / "test_ota_probation.c"),
                            str(core), f"-I{MAIN_DIRECTORY}", f"-I{SHIM_DIRECTORY}"], capture_output=True, text=True)
    if built.returncode:
        return "broken"
    return "green" if subprocess.run([str(binary)], capture_output=True).returncode == 0 else "red"


def main():
    argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter).parse_args()
    original = (MAIN_DIRECTORY / "ota_probation.c").read_text()
    failed = 0
    with tempfile.TemporaryDirectory() as temporary:
        work = Path(temporary)
        if verdict(original, work) != "green":
            print("redcheck_ota_probation: the test is not green on the unbroken core")
            return 1
        for rule, old, new in MUTANTS:
            if original.count(old) != 1:
                print(f"  BROKEN MUTATION  {rule}: the text to break is not in ota_probation.c once")
                failed += 1
                continue
            outcome = verdict(original.replace(old, new), work)
            label = {"red": "red", "green": "NOT RED", "broken": "BROKEN MUTATION"}[outcome]
            print(f"  {label:15}  {rule}")
            failed += outcome != "red"
    print(f"redcheck_ota_probation: {len(MUTANTS) - failed} of {len(MUTANTS)} mutants red")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
