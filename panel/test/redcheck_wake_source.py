#!/usr/bin/env python3
"""Show test_wake_source failing when a rule of panel/main/wake_source.c is broken.

    python3 panel/test/redcheck_wake_source.py

Each mutant breaks one rule in a copy of the core under a temporary directory, builds the test against it and expects
it red. A mutant the test does not see prints NOT RED, one that does not build prints BROKEN MUTATION; either exits
non-zero, as does a test that is not green on the unbroken core. The tree is never written. @req PWR-9
"""

import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TEST_DIRECTORY = Path(__file__).resolve().parent
MAIN_DIRECTORY = TEST_DIRECTORY.parent / "main"

# (rule, old text, new text): old occurs once in wake_source.c.
MUTANTS = [
    (
        "a wake_off name switches off only the source of that whole name",
        "if (strlen(known) == length && !strncmp(known, name, length)) mask |= BIT_OF(index);",
        "if (!strncmp(known, name, length)) mask |= BIT_OF(index);",
    ),
    (
        "what is allowed is what the policy lets arm",
        "return (unsigned) mode < SLEEP_MODE_COUNT ? eligible_sources(registry, mode, policy, &ignored) : 0;",
        "(void) policy; (void) ignored; return (unsigned) mode < SLEEP_MODE_COUNT ? 0xFF : 0;",
    ),
    (
        "a mode the chip cannot wake from is refused",
        "if (source->mode_mask & ~target->class_mode_mask[source->wake_class])",
        "if (0 && source->mode_mask & ~target->class_mode_mask[source->wake_class])",
    ),
    (
        "a deep source sits on a deep-wake pad",
        "if ((source->mode_mask & DEEP_MODES) && !pad_in(target->deep_gpio_mask, source->pin))",
        "if (0 && (source->mode_mask & DEEP_MODES) && !pad_in(target->deep_gpio_mask, source->pin))",
    ),
    (
        "a light source sits on a light-wake pad",
        "if ((source->mode_mask & BIT_OF(SLEEP_MODE_LIGHT)) && !pad_in",
        "if (0 && (source->mode_mask & BIT_OF(SLEEP_MODE_LIGHT)) && !pad_in",
    ),
    (
        "light sleep is not deep sleep",
        "#define DEEP_MODES (SLEEP_MODES & ~BIT_OF(SLEEP_MODE_LIGHT))",
        "#define DEEP_MODES SLEEP_MODES",
    ),
    (
        "one ext1 level for all pads",
        "!registry->target->level_per_pin) return WAKE_STATUS_LEVEL_CONFLICT;",
        "registry->target->level_per_pin) return WAKE_STATUS_LEVEL_CONFLICT;",
    ),
    (
        "a pin belongs to one source",
        "if (source->pin >= 0 && other->pin == source->pin)",
        "if (0 && source->pin >= 0 && other->pin == source->pin)",
    ),
    (
        "a name belongs to one source",
        "if (!strcmp(other->name, source->name))",
        "if (0 && !strcmp(registry->sources[index].name, source->name))",
    ),
    (
        "a source has a name",
        "if (!source->name || !source->name[0]) return WAKE_STATUS_NAME;",
        "if (!source->name) return WAKE_STATUS_NAME;",
    ),
    (
        "the timer and control are not declared",
        "if (source->wake_class == WAKE_CLASS_TIMER || source->wake_class == WAKE_CLASS_CONTROL) return WAKE_STATUS_IMPLICIT_CLASS;",
        "",
    ),
    (
        "an action stays in its class's row",
        "if (!(ALLOWED_ACTIONS[source->wake_class] & BIT_OF(source->action))) return WAKE_STATUS_ACTION_NOT_ALLOWED;",
        "",
    ),
    (
        "a voice source is awake-only",
        "if (source->wake_class == WAKE_CLASS_VOICE && (source->mode_mask & ~AWAKE_MODES)) return",
        "if (0 && source->wake_class == WAKE_CLASS_VOICE && (source->mode_mask & ~AWAKE_MODES)) return",
    ),
    (
        "the registry holds eight",
        "if (registry->count >= WAKE_SOURCE_MAX) return WAKE_STATUS_REGISTRY_FULL;",
        "if (registry->count > WAKE_SOURCE_MAX) return WAKE_STATUS_REGISTRY_FULL;",
    ),
    (
        "a pin is within the mask",
        "if (source->pin < -1 || source->pin > WAKE_PIN_MAX) return WAKE_STATUS_PIN;",
        "if (source->pin < -1) return WAKE_STATUS_PIN;",
    ),
    (
        "a pad class has a pin",
        "if (uses_pin(source->wake_class)) return source->pin < 0 && !(awake_only && poll_class) ? WAKE_STATUS_PIN : WAKE_STATUS_OK;",
        "if (uses_pin(source->wake_class)) return WAKE_STATUS_OK;",
    ),
    (
        "a class without a pad has no pin",
        "return source->pin >= 0 ? WAKE_STATUS_PIN : WAKE_STATUS_OK;",
        "return WAKE_STATUS_OK;",
    ),
    (
        "a mask of modes is not empty",
        "if (!source->mode_mask || source->mode_mask >=",
        "if (source->mode_mask >=",
    ),
    (
        "below the floor only keys arm",
        "if (policy->battery_floor && !is_key(source->wake_class))",
        "if (0 && policy->battery_floor && !is_key(source->wake_class))",
    ),
    (
        "a power key is a key",
        "return wake_class == WAKE_CLASS_GPIO || wake_class == WAKE_CLASS_PMIC;",
        "return wake_class == WAKE_CLASS_GPIO;",
    ),
    (
        "below the floor the timer is the long one",
        "policy->battery_floor ? WAKE_TIMER_CAP_SECONDS : policy->timer_seconds",
        "policy->timer_seconds",
    ),
    ("the network is gated", "&& !policy->network_allowed) return", "&& 0) return"),
    ("voice is gated", "&& !policy->voice_enabled) return", "&& 0) return"),
    (
        "the user's switch-off",
        "if (policy->disabled_mask & BIT_OF(index)) return WAKE_REFUSED_DISABLED;",
        "",
    ),
    ("a refused arm is reported", "report->refused_reason[index] = WAKE_REFUSED_HARDWARE;", "report->refused_reason[index] = WAKE_REFUSED_NONE;"),
    (
        "the timer is the fallback at the cap",
        "if (!seconds && !others) seconds = WAKE_TIMER_CAP_SECONDS;",
        "",
    ),
    (
        "the timer is cut to the cap",
        "if (seconds > WAKE_TIMER_CAP_SECONDS) seconds = WAKE_TIMER_CAP_SECONDS;",
        "",
    ),
    (
        "the timer is the chip's to give",
        "if (!(registry->target->class_mode_mask[WAKE_CLASS_TIMER] & BIT_OF(mode))) return;",
        "",
    ),
    (
        "a sleep with nothing armed is not entered",
        "report.may_sleep = !(BIT_OF(mode) & SLEEP_MODES) || report.armed_mask || report.timer_armed;",
        "report.may_sleep = true;",
    ),
    (
        "a failed timer arm is not an armed timer",
        "if (!seconds || !arm_one(registry, &TIMER_SOURCE, mode, seconds)) return;",
        "if (!seconds) return;\n    arm_one(registry, &TIMER_SOURCE, mode, seconds);",
    ),
    (
        "arming a mode disarms the last",
        "    wake_disarm_all(registry);\n    if ((unsigned) mode",
        "    if ((unsigned) mode",
    ),
    (
        "disarm releases the timer",
        "if (registry->timer_armed) disarm_one(registry, &TIMER_SOURCE);",
        "",
    ),
    (
        "disarm names the mode left",
        "operations->disarm(source, (sleep_mode_t) registry->armed_mode)",
        "operations->disarm(source, SLEEP_MODE_ACTIVE)",
    ),
    (
        "disarm releases each source",
        "if (registry->armed_mask & BIT_OF(index)) disarm_one(registry, &registry->sources[index]);",
        "",
    ),
    (
        "the first source in board order wins",
        "if (!(fired & BIT_OF(index))) continue;",
        "if (!(fired & BIT_OF(index)) || (fired >> (index + 1))) continue;",
    ),
    (
        "the others that fired are listed",
        "event->also_fired_mask = fired & ~BIT_OF(index);",
        "event->also_fired_mask = 0;",
    ),
    (
        "a source must list the mode slept in",
        "if ((source->mode_mask & BIT_OF(sleeping_mode)) && owns(",
        "if (owns(",
    ),
    (
        "a key outranks the timer",
        "uint16_t fired = 0;\n",
        "uint16_t fired = 0;\n    if (owns(registry, &TIMER_SOURCE, cause)) { fill_event(event, WAKE_SOURCE_TIMER, &TIMER_SOURCE); return true; }\n",
    ),
    (
        "the control channel is a cause",
        "if (owns(registry, &CONTROL_SOURCE, cause)) fill_event(event, WAKE_SOURCE_CONTROL, &CONTROL_SOURCE);\n    else ",
        "",
    ),
    ("no cause is no event", "return event->source_index != WAKE_SOURCE_NONE;", "return true;"),
    (
        "the WAKE verb wakes display off only",
        "if (event->wake_class == WAKE_CLASS_CONTROL && sleeping_mode != SLEEP_MODE_DISPLAY_OFF) return WAKE_ACTION_IGNORE;",
        "",
    ),
    (
        "an awake panel has nothing to wake",
        "if (sleeping_mode == SLEEP_MODE_ACTIVE) return WAKE_ACTION_IGNORE;",
        "",
    ),
    (
        "the timer arms before the pads",
        "arm_timer(registry, mode, policy, eligible != 0, &report);   /* first: a wake source armed later may be the last call before sleep */\n    arm_sources(registry, mode, eligible, &report);",
        "arm_sources(registry, mode, eligible, &report);\n    arm_timer(registry, mode, policy, eligible != 0, &report);",
    ),
    (
        "a class commits its pads once",
        "registry->operations_by_class[wake_class].commit(mode);",
        "(void) mode;",
    ),
    (
        "a timer is the last resort",
        "if (!report.armed_mask && !report.timer_armed) arm_timer(registry, mode, policy, false, &report);",
        "",
    ),
]


def run(command, directory):
    return subprocess.run(command, cwd=directory, capture_output=True, text=True, check=False)


def is_red(text, scratch, label):
    """True when the test fails on `text`, False when it passes, None when the core does not build."""
    directory = Path(scratch, label)
    directory.mkdir()
    (directory / "wake_source.c").write_text(text, encoding="utf-8")
    sources = ["fake_wake_hardware.c", "../main/power_battery.c", "test_wake_source.c"]
    build = run(
        [
            "cc",
            "-Wall",
            "-Wextra",
            "-o",
            str(directory / "test"),
            str(directory / "wake_source.c"),
            *sources,
            "-I",
            str(MAIN_DIRECTORY),
            "-I",
            scratch,
            "-I",
            str(TEST_DIRECTORY),
        ],
        TEST_DIRECTORY,
    )
    if build.returncode:
        return None
    return run([str(directory / "test")], directory).returncode != 0


def main():
    if len(sys.argv) != 1:
        sys.exit(__doc__)
    original = (MAIN_DIRECTORY / "wake_source.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as scratch:
        run(
            [
                "python3",
                "-I",
                "wake_vectors_tables.py",
                "wake_vectors.json",
                str(Path(scratch, "wake_vectors.inc")),
            ],
            TEST_DIRECTORY,
        )
        if is_red(original, scratch, "original") is not False:
            sys.exit("the test is not green on the unbroken core")
        texts = [
            original.replace(old, new) if original.count(old) == 1 else None
            for _, old, new in MUTANTS
        ]
        with ThreadPoolExecutor(max_workers=4) as pool:
            verdicts = list(
                pool.map(
                    lambda item: None
                    if item[1] is None
                    else is_red(item[1], scratch, f"mutant{item[0]}"),
                    enumerate(texts),
                )
            )
        bad = 0
        for (rule, old, _), text, verdict in zip(MUTANTS, texts, verdicts):
            if text is None:
                print(f"BROKEN MUTATION  {rule}: the text occurs {original.count(old)} times")
            else:
                print(
                    {True: "red      ", False: "NOT RED  ", None: "BROKEN MUTATION  "}[verdict]
                    + rule
                )
            bad += verdict is not True
        print(f"{len(MUTANTS) - bad} of {len(MUTANTS)} mutants red")
        sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
