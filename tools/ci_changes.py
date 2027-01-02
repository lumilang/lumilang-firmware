#!/usr/bin/env python3
"""ci_changes.py — which of build.yml's expensive jobs a pull request could
have changed the result of. @req CI-9

`probe`, `panel`, `os-e2e` and `lvglcmp` are gated (the Android app builds in lumilang-android). Each has a
consumer set in TABLE: the paths its steps read. A job runs when the diff
touches a path it consumes; a job whose inputs the diff leaves alone reports
success without real work (issue #384), and TABLE says which paths those are
for each job - `tools/ci_reads.py` reads the workflow and the code it runs and
`check` fails when a job reaches a path TABLE gives it no claim on.

  Layer A  the diff against the merge base, path by path through TABLE.
  Layer B  a job that already passed on an earlier commit of the same PR
           (real work, not cancelled) and whose inputs changed neither on the
           branch nor on the base since, at the same fork point, is skipped:
           a push that only re-records a baseline, or touches one tree, does
           not re-run the rest. A panel job is skipped so only from a run on
           this same base whose figures are still kept, and prints `size_from`,
           the run whose figures the size report carries for this head.
  Layer C  a push whose commits since the PR's last green head (same base) are
           docs, the register or tests alone runs the check groups and gated
           jobs those commits reach; the panel job stays as A and B decide it.
  An earlier run's base is the main commit main held when the run was created
  (run_base), never the runs API's pull_requests[].base.sha, which is the PR's
  base now; a base that cannot be proven so reuses nothing.

FAILS CLOSED, ON PURPOSE. A path TABLE does not list, a diff that cannot be
computed, a build.yml or classifier edit, or any API failure in Layer B runs
the job. A scheduled or manual run is the full one: `classify --full`; a
dispatch given a base narrows only on a head no pull request run has built
(`--dispatch`), since its checks post under a PR's required names. On a
pull request (`--narrow-workflow`) a build.yml edit runs the gated jobs and
check groups whose steps it changed and the checks that read the workflow;
an edit outside `jobs:` or to `changes` still runs everything, and so does
the push to main that merges it. On a pull request the OS job's browser-simulator
shard has its own flag, `run_os_e2e_web`: it runs only when the diff touches the
wasm path, `wasm_path` in tools/os-e2e-reads.json (what tools/ci_trace.py measured
that shard alone reading), the engine's pin (its frozen ceilings run there), a full-class change, or that shard's own job. A push
runs it whenever it runs os-e2e.

CLASSES (tools/ci_classes.py) narrow that further: a change is prose, a
requirement, one example document, lumilang code, firmware, tooling or a submodule
pointer, and each runs the check groups of `logic` and `validate` it needs
(`g_*` outputs, one `if:` per step) and only the gated jobs it is allowed to
start. The class and the reason print first. A push to main is classified by
the commits it brings, as a pull request is.

IMAGES (CI-60): `image_probe` and `image_panel` say whether a push changes what the published probe or panel image is
built from: the probe's hashed inputs (tools/probe_version.py), every path the panel jobs read but those PANEL_IMAGE calls
check-only, and the panel job's own image steps. When false, the push runs its checks and the page keeps the published image.

PROSE (requirements/, .claude/, a .md outside the build trees, a
requirements.yml edit that leaves every `costs:` map alone) is read by no
gated job.

    python3 tools/ci_changes.py classify <base-sha> <head-sha>
        run_* and upload_* as KEY=value lines for $GITHUB_OUTPUT; exit 2
        (never 1) when the diff could not be computed, every value true.
        With CI_PR_NUMBER and CI_PR_BRANCH set and a token in GH_TOKEN,
        Layers B and C run too. --dispatch: a manual run, narrowed only as
        dispatch_narrows() allows, else every job.
    python3 tools/ci_changes.py image-reads hook DIR | write LOG BUILD...   tools/panel-image-reads.json
    python3 tools/ci_changes.py legs       the bucket step's output on stdin: probe_matrix, panel_matrix, panel_absent
    python3 tools/ci_changes.py check      TABLE against build.yml and the code
    python3 tools/ci_changes.py selftest   every rule shown able to fail
"""
import argparse
import contextlib
import datetime
import fnmatch
import functools
import io
import itertools
import subprocess
import tempfile
import time
import unittest.mock
import urllib.parse
import yaml
import json
import sys
import os
import re
import shlex
from pathlib import Path

import ci_classes
import ci_trace
import ci_workflow
import github_api

JOBS = ("probe", "panel", "os_e2e", "lvglcmp")
JOB_ID = {"probe": "probe", "panel": "panel", "os_e2e": "os-e2e",
          "lvglcmp": "lvglcmp"}
# The `name:` each job reports, as the jobs API lists it (a split job's too); the first does the job's real work whenever it runs.
JOB_NAMES = {"probe": ("probe (esp32)", "probe (esp32s3)", "probe (esp32c3)", "probe (esp32p4)"),
             "panel": ("panel app (esp32s3)", "panel app (esp32p4)", "panel app (esp32c3-4mb)", "panel app (esp32s3-4mb)", "panel app (esp32-4mb)",
                       "panel kernels on QEMU: frames", "panel kernels on QEMU: costs"),
             "os_e2e": ("the OS, booted on a host: the host renderer", "the OS, booted on a host: the browser simulator"),
             "lvglcmp": ("lvglcmp ratchet (CAP-3)",)}
# A matrix job's `name:` as build.yml writes it; JOB_NAMES are its legs.
MATRIX_NAMES = {"probe": "probe (${{ matrix.target }})", "panel": "panel app (${{ matrix.images }})"}
KERNELS_NAME = "panel kernels on QEMU: ${{ matrix.part }}"
# @req CI-23 - the host renderer is split into shards (tools/ci_shard.py); shard 1 keeps the name above, the others add " (shard N)".
SHARD_NAME = "the OS, booted on a host: the host renderer${{ matrix.shard == 1 && '' || format(' (shard {0})', matrix.shard) }}"
# A gated job split into jobs that run side by side: os-e2e-result reports the OS shards as one required context (CI-37),
# and panel app (esp32s3) awaits panel-kernels (CI-23).
SPLIT_JOBS = {"os_e2e": ("os-e2e", "os-e2e-web"), "panel": ("panel", "panel-kernels")}   # panel-kernels: the panel's QEMU kernel checks
# @req CI-37 - the browser-simulator shard reads its own flag: on a pull request, only the wasm path starts it.
WEB_JOB, WEB_FLAG = "os-e2e-web", "run_os_e2e_web"
WEB_JOB_NAME = JOB_NAMES["os_e2e"][1]
# @req CI-23 - the panel's QEMU kernel checks read their own flag: a pull request that builds no image may still change a kernel they hold.
KERNELS_JOB, KERNELS_FLAG = "panel-kernels", "run_panel_kernels"
OWN_FLAGS = {WEB_JOB: WEB_FLAG, KERNELS_JOB: KERNELS_FLAG}   # a split job's shard that reads a flag of its own
ALL = frozenset(JOBS)
NONE = frozenset()
# on a pull request a matrix leg no ruleset requires starts no runner when its CI-9 gate would skip it; the
# changes job writes the matrices (legs), and build.yml falls back to every leg when that output is missing.
PROBE_TARGETS, PROBE_REQUIRED = ("esp32", "esp32s3", "esp32c3", "esp32p4"), ("esp32s3",)
# @req CI-9 - a pull request builds one panel image and one probe, both esp32s3; another chip's leg joins only when the diff touches
# a file that names that chip (CHIP_ONLY). A push to main, the merge queue, the nightly run and a dispatch build every leg.
PROBE_CHIP_FLAG = {"esp32": "build_esp32_4mb", "esp32c3": "build_esp32c3_4mb", "esp32p4": "build_p4"}
PANEL_LEGS = ({"images": "esp32s3", "park": "panel", "sets": "esp32s3"},
              {"images": "esp32p4", "park": "panel-p4", "sets": "esp32p4 esp32p4-rev3"},
              {"images": "esp32c3-4mb", "park": "panel-c3-4mb", "sets": "esp32c3-4mb"},
              {"images": "esp32s3-4mb", "park": "panel-s3-4mb", "sets": "esp32s3-4mb esp32s3-4mb-quad"},
              {"images": "esp32-4mb", "park": "panel-esp32-4mb", "sets": "esp32-4mb"})
PANEL_REQUIRED = ("esp32s3",)
OPTIONAL_LEGS = frozenset({"probe (%s)" % target for target in PROBE_TARGETS if target not in PROBE_REQUIRED}
                          | {"panel app (%s)" % leg["images"] for leg in PANEL_LEGS if leg["images"] not in PANEL_REQUIRED})
LEG_FLAGS = {"esp32p4": "build_p4", "esp32c3-4mb": "build_esp32c3_4mb", "esp32s3-4mb": "build_esp32s3_4mb",
             "esp32-4mb": "build_esp32_4mb"}   # a set named in a leg's `sets` (a substring, as the gate's contains())
FIRMWARE = frozenset({"panel", "os_e2e", "lvglcmp"})
SUBMODULE_READERS = FIRMWARE | {"probe"}   # the jobs that run .github/actions/submodules
OUTPUTS = tuple("run_" + job for job in JOBS) + ("upload_probe", "upload_firmware", "build_p4", "build_epd", "build_esp32c3_4mb", "build_esp32s3_4mb", "build_esp32_4mb",
                                                 "build_experimental", WEB_FLAG, KERNELS_FLAG, "run_kernel_costs")
# @req CAP-7 @req CAP-8 @req CAP-9 @req CAP-14 - a baseline edited is checked against every image it names, so each one builds.
BUDGET_PATHS = ("benchmarks/image-budget.json", "tools/imagebudget.py", "benchmarks/lvgl-usage.json", "tools/lvglcensus.py",
                "benchmarks/lumilang-usage.json", "tools/lumilangcensus.py", "benchmarks/firmware-usage.json", "tools/firmwarecensus.py",
                "benchmarks/shader-budget.json", "tools/shader_census.py")
# The engine every image links: a change there moves the flash and RAM census of every chip, so each image the census measures builds for it.
ENGINE_PATHS = ("lumilang/engine/*", "lumilang/include/*", "lumilang/ports/*", "lumilang-engine")   # lumilang-engine: the engine's pin, a gitlink
# @req CI-23 - what the firmware compiles of lumilang/: the `lumilang` IDF component (lumilang/ports/esp-idf/lumilang) takes its sources from
# lumilang/engine, its headers from lumilang/include and its port from lumilang/ports. Nothing else under lumilang/ (documents, examples, library,
# fixtures, tests, fuzzers, the render harness, the theme) is read by an image build.
LUMILANG_FIRMWARE = ("lumilang/engine/", "lumilang/include/", "lumilang/ports/")
LUMILANG_TREE = "lumilang/"
LUMILANG_FLAGS = ("run_panel", "build_p4", "build_epd", "build_esp32c3_4mb", "build_esp32s3_4mb", "build_esp32_4mb")
# @req CI-23 - paths beside lumilang/ that no image build reads: a pull request of lumilang/ outside LUMILANG_FIRMWARE and these builds no image. Any path a
# step of the panel jobs names to tools/ci_when.py is taken back out (panel_step_paths), and panel/test/ or plugin/host/ never joins.
LUMILANG_COMPANIONS = ("decisions/", "requirements/", "docs/", "android/", "tools/websim/", "tools/wasmsim/", ".claude/")
PANEL_JOBS = ("panel", KERNELS_JOB)
# What every image fetches or is compiled by: the pins of panel/main's fonts and icons, and the ESP-IDF pin.
PIN_PATHS = ("panel/main/deps/*", "tools/idf-image.yml")
# @req HW-29 - the panel job builds the ESP32-P4 image only when a change touches what it alone reads, or the shared build config.
P4_PATHS = ("*esp32p4*", "panel/main/idf_component.yml", "panel/main/panel_display.c",
            "components/board_io/*",
            "panel/main/panel_config.c", "panel/main/panel_wifi.c", "panel/main/panel_ota.c", "panel/main/CMakeLists.txt",
            "panel/sdkconfig.defaults", "panel/main/Kconfig.projbuild", "panel/sdkconfig.psram", "plugin/targets.json", "plugin/plugc.py",
            "plugin/store/store.json", *PIN_PATHS, *BUDGET_PATHS, *ENGINE_PATHS)   # store.json's shipped-p4 row is the P4 image's set
# @req HW-23 - lvglcmp runs the e-paper host tests only when a change touches an e-paper driver or board.
EPD_PATHS = ("panel/main/epd_*", "components/board_io/*epd*", "components/board_io/include/epd_*", "panel/test/test_epd_*", "panel/main/panel_display.c", "panel/main/main.c", "plugin/host/*")   # main.c: the first light and first screen the host board runs
# A board file counts by what it states, never by its id: its chip (HW-29) or its panel technology (HW-23).
DSI_CHIP, EPAPER_TECHNOLOGY = "ESP32-P4", "epaper"
# @req HW-54 - the panel job builds a 4 MB class image (silicon family and flash size) only when a change touches what it reads.
# A board file is not among them: a board's pins and panel are stored, not built.
FOUR_MB_PATHS = ("panel/main/idf_component.yml", "panel/main/panel_display.c", "panel/main/panel_config.c",
                 "components/board_io/*",
                 "panel/main/CMakeLists.txt", "panel/main/lvhook/*", "panel/main/patches/*", "panel/sdkconfig.defaults", "panel/main/Kconfig.projbuild",
                 "panel/partitions.esp32c3-4mb.csv", "plugin/targets.json", "plugin/plugc.py", *PIN_PATHS, *BUDGET_PATHS, *ENGINE_PATHS)
# @req OTA-11 - the 4 MB classes chain-load: their table, the loader and its component change their image.
CHAIN_PATHS = ("panel/partitions.chain-4mb.csv", "panel/components/chainload/*", "loader/*")
ESP32C3_4MB_PATHS = ("panel/sdkconfig.esp32c3-4mb", "panel/main/board.h") + FOUR_MB_PATHS + CHAIN_PATHS
ESP32S3_4MB_PATHS = ("panel/sdkconfig.esp32s3-4mb", "panel/sdkconfig.esp32s3-quad", "panel/sdkconfig.defaults.esp32s3", "panel/sdkconfig.psram", "*xpt2046*") + FOUR_MB_PATHS + CHAIN_PATHS
ESP32_4MB_PATHS = ("panel/sdkconfig.esp32-4mb", "panel/sdkconfig.defaults.esp32", "*xpt2046*") + FOUR_MB_PATHS + CHAIN_PATHS
# @req HW-274 - on a pull request the experimental images build only when what sets them apart changes; a push to main builds them with
# their class whenever it publishes.
EXPERIMENTAL_PATHS = ("components/board_io/*", "panel/sdkconfig.experimental*", "plugin/plugc.py", "plugin/targets.json",
                      "panel/main/store_url.h", "panel/main/panel_ota.c")
# @req CI-9 - each flag's images by their plugin/targets.json name; composed_directories() adds what plugc.py links into them.
IMAGE_TARGETS = {"build_p4": ("esp32p4", "esp32p4-rev3"), "build_esp32c3_4mb": ("esp32c3-4mb",),
                 "build_esp32s3_4mb": ("esp32s3-4mb", "esp32s3-4mb-quad"), "build_esp32_4mb": ("esp32-4mb",)}
COMPOSED_TREES = ("plugin/caps/", "plugin/plugins/", "panel/components/")   # one component per directory
# A push publishes a new image only when an input of that image changed since the last publish; else the published one
# comes forward. Each flag is false only on a push diffed from the published sha. @req CI-60
IMAGE_FLAGS = {"image_probe": "probe", "image_panel": "panel"}
# First match: True when the published panel images read the path, False when only a check of the panel jobs does. A path
# the panel jobs read and no rule names is an image input; `check` fails when an image step reaches a False path.
PANEL_IMAGE = (
    (".github/actions/submodules/", True), (".github/actions/wasi-sdk/", True), (".github/actions/", False),
    ("tools/releasecheck.py", False),   # reads the built images, writes nothing into one
    (".github/workflows/*.yml", False), (".github/workflows-src/", False),   # build.yml counts by its panel job (panel_image_edited)
    ("panel/test/", False), ("plugin/host/", False), ("plugin/*/test_*", False),
    ("lumilang/engine/", True), ("lumilang/include/", True), ("lumilang/ports/", True), ("lumilang/", False),   # LUMILANG_FIRMWARE
    ("benchmarks/image-budget.json", True), ("benchmarks/ble-esp32.yml", True), ("benchmarks/", False),   # plugc reads these two (PLG-109)
    ("docs/security/repros/", False), ("research/", False),   # panel/test builds them
    ("tools/fixtures/ci-baseline-log.txt", False), ("tools/math-helpers.json", False), ("tools/ci-shard-weights.json", False),
    ("tools/os-e2e-reads.json", False), ("tools/psramtrace*", False), ("tools/stackbound*", False), ("tools/lumilangcompare/", False),
    *((f"tools/{name}.py", False) for name in (
        "ci_changes", "ci_reads", "ci_when", "ci_verdict", "ci_workflow", "ci_kept", "ci_trace", "ci_par", "ci_stop", "ci_stop_watch", "ci_shard",
        "localgate_scope", "stackmargin", "imagebudget", "lvglcensus", "grey_blend_check", "assert_sites", "lumilangcensus", "firmwarecensus",
        "shader_census", "vectorframes", "pixelbench", "benchcache", "benchnode", "sizefigures", "sizerecords", "lumilangmin",
        "sizereport", "sizeadvisory", "mathhelpers", "record_from_ci", "savings_pull_request", "shipcheck",
        "release_sign", "test_release_sign", "kindkeys", "mksite", "firstflash", "boardpages", "experimental_boards", "hwsupport")),
    ("tools/benchcache_reads.c", False), ("tools/bench_support.h", False), ("tools/nvsimage.js", False), ("tools/probe_version.py", False),
)
# The panel job's steps that check an image and change none: an edit of any other step, or of the job's settings, is an image input.
PANEL_CHECK_STEPS = frozenset((
    "Should this job do real work (CI-9)", "Compiler cache, before", "Compiler cache, after",
    "No broker, credential, dev host or push receiver in what this leg built",
    "Flash, internal RAM and LVGL held to their baselines", "The image savings are recorded (the scheduled run)",
    "LumiLang calls no 64-bit integer helper", "An esp32s3-4mb image links at 24 bits (CAP-11)",
    "LumiLang-minimal, the flash and RAM of the engine alone (MEA-22)", "The paint shader per kind (CAP-14)",
    "The size report's figures of this leg (CAP-9)", "Stack bounds of the touch task, its report and a build level",
    "Store row signatures verify, and each mutant of the verifier fails the test",
    "The publishing job's signer puts espsecure's block on the release copies", "Build the simulator backend (PANEL_SIM)",
    "A failed MicroPython check stops its script on QEMU (the scheduled run)", "Park the build trees (CI-12)",
    "Check out the await of the kernel checks (CI-23)", "The panel kernels on QEMU passed (their own job)",
    "Every red step of this job is named at its end"))
# What `logic` and `validate` read: the change's class and reason, one flag per check group.
CLASS_OUTPUTS = ("class", "reason", "g_logic", "g_validate") + tuple("g_" + g for g in ci_classes.GROUPS)

PROBE_PREFIXES = ("probe/", "components/")   # components/: linked by both firmwares (HW-64)
FIRMWARE_PREFIXES = ("panel/", "lumilang/", "lumilang-tools", "plugin/", "components/")  # lumilang-tools: gitlink, lumilanggen reads its schema
ANDROID_PREFIXES = ("android/",)
BUILD_PREFIXES = PROBE_PREFIXES + FIRMWARE_PREFIXES + ANDROID_PREFIXES
PROSE_PREFIXES = ("requirements/", ".claude/")
AGENT_NOTES = ("CLAUDE.md", "AGENTS.md")   # instructions to agents; no build or test opens them
REGISTER = "requirements.yml"

# First match wins; a key ending "/" is a prefix, anything else an fnmatch
# pattern (`*` crosses "/"). A path matching no rule is UNKNOWN and starts
# every job. An empty set is a claim: no gated job reads it (logic and
# validate do, and always run).
TABLE = (
    (".github/workflows/build.yml", ALL),         # defines every job
    (".github/workflows-src/", ALL),              # the parts build.yml is generated from (tools/ci_generate.py)
    ("tools/ci_changes.py", ALL),                 # decides which run
    ("tools/ci_reads.py", ALL),
    # board_fp is compiled into panel/main too (panel/CMakeLists.txt, harness.py): @req HW-37
    ("components/board_fp/", {"probe"} | FIRMWARE),
    ("probe/test/qemu_fp.py", {"probe"} | FIRMWARE),   # panel/test/qemu_first_flash.py builds its probe with it
    ("probe/", {"probe"}),
    ("benchmarks/memory-*", {"os_e2e"}), ("benchmarks/fixtures/", {"os_e2e"}),
    ("tools/kindkeys.py", {"os_e2e", "panel", "lvglcmp"}),   # an os-e2e step; test_lumilang.py reads its PENDING
    ("tools/kindkeys.mjs", {"os_e2e"}),   # `kindkeys.py check` is an os-e2e step
    ("tools/lvgl_flags_check.py", {"os_e2e"}), ("panel/BUILD-FLAGS.md", {"os_e2e"}),   # `lvgl_flags_check.py check` is an os-e2e step (UI-180)
    ("tools/memhistory.py", {"os_e2e"}),            # `memhistory.py check` is an os-e2e step
    ("tools/stackmargin.py", {"os_e2e", "panel"}),  # test_qemu.py's stack checks import it (DEV-54)
    ("tools/ceilings.py", {"os_e2e"}), ("benchmarks/ceiling-set.json", {"os_e2e"}),   # `ceilings.py check` is two os-e2e steps (CI-54, CI-55)
    ("benchmarks/ram-cap.json", {"os_e2e"}), ("benchmarks/instruction-cap.json", {"os_e2e"}),
    ("tools/poolsweep.py", {"os_e2e"}), ("benchmarks/pool-floor.json", {"os_e2e"}),   # `poolsweep.py check` and `test_pool_floor.py --live` are os-e2e steps (CAP-1)
    ("tools/test_pool_floor.py", {"os_e2e"}),   # logic runs its --mutants always; the --live draw is an os-e2e step
    ("benchmarks/pattern-*", {"os_e2e"}), ("benchmarks/render-cost-*", {"os_e2e"}),
    ("tools/patbench.py", {"os_e2e"}), ("tools/rendercost.py", {"os_e2e"}),   # `patbench.py check`, scheduled os-e2e
    ("tools/invalscan.py", {"os_e2e"}),          # `invalscan.py check` is an os-e2e step (UI-92)
    ("tools/enginecheck.py", {"os_e2e"}),        # gates A and B, an os-e2e step (FMT-12)
    ("panel/test/lvglcmp/baseline.json", {"lvglcmp", "os_e2e"}),   # os-e2e's `wasmsim.py ram` checks against it
    ("components/", FIRMWARE | {"probe"}),   # board_io: both firmwares link it, @req HW-64
    ("panel/main/panel_fp.c", FIRMWARE | {"probe"}), ("panel/main/panel.h", FIRMWARE | {"probe"}),   # test_fp_console.py builds them on the host
    ("panel/main/panel_ota_mqtt.c", FIRMWARE | {"probe"}),   # the probe's broker scan names the receivers' objects (releasecheck)
    ("panel/main/panel_plug_mqtt.c", FIRMWARE | {"probe"}),
    ("panel/", FIRMWARE), ("lumilang/", FIRMWARE), ("plugin/", FIRMWARE),
    ("lumilang-tools", FIRMWARE | {"probe"}),   # probe/test/vectors/ranking.json states the lamp search over its pin
    ("tools/journeys/chipnames.py", {"panel"}), ("tools/journeys/chip-models.json", {"panel"}),   # `chipnames.py pinned` needs the panel job's ESP-IDF (WEB-111)
    ("tools/journeys/panel_console_serve.c", {"panel"}),
    ("tools/androidota.py", NONE),   # android/test/emulator_ota.py drives the update through it
    ("android/app/assets/launcher.lumi.json", FIRMWARE - {"panel"}),   # the APK packs it; validate's test_lumilangcheck.mjs holds it with the corpus; no image reads it
    ("android/native/", {"os_e2e"}),   # gate B (enginecheck) reads the native sources
    ("android/", NONE),
    (".github/workflows/*.yml", {"probe", "panel", "os_e2e"}),   # ci_stop scans them for dropped tests 
    (".github/actions/submodules/", SUBMODULE_READERS),
    (".github/actions/wasi-sdk/", {"panel", "os_e2e"}),
    (".github/actions/stop-on-red/", ALL),   # every heavy job starts the CI-9 stop through it
    (".github/actions/no-broker/", {"probe", "panel", "os_e2e"}),   # the broker scan before uploads (DEV-14); ci_stop scans it
    (".github/actions/free-disk/", SUBMODULE_READERS),   # the submodules action runs it
    (".github/actions/", {"os_e2e", "panel"}),   # ci_stop.py scans every composite action for a dropped test (CI-49)
    (".github/ci-requirements.txt", {"panel", "os_e2e"}),
    (".github/android-both-abis.txt", NONE),   # which ABIs a pull request's APK holds
    (".github/", NONE),
    (".githooks/", NONE), (".claude/", NONE), (".codex/", NONE), (".agents/", NONE),
    ("docs/security/repros/", {"panel", "os_e2e", "lvglcmp"}),   # test_surface_reproducers.py builds them on the records build
    ("docs/", {"os_e2e"}),                        # the docs editor is built and driven there
    ("boards", {"probe", "panel", "os_e2e", "lvglcmp"}),    # gitlink of lumilang-boards (board files and the reference catalogue); mksite reads them; the probe's i2c_ranked.h is ranked from them
    ("tools/wasmsim/deps/", ALL),                 # the wasi-sdk and Binaryen pins CI reads
    ("tools/http_client_log.h", ALL),
    ("tools/quiet_secrets.cmake", ALL),   # every firmware compiles ESP-IDF's lines that print a secret out with it (SEC-60)
    ("tools/idf-image.yml", {"probe", "panel"}),   # the toolchain record: `idfcheck check` holds their IDF image to it
    ("tools/*-baseline.json", NONE),              # read by logic's ratchets only
    ("tools/copy-baseline.txt", NONE),
    ("tools/idfcheck.py", {"probe", "panel"}),
    ("tools/derived_cache.py", {"probe", "panel", "os_e2e"}),   # boardview.py and experimental_boards.py keep what they parse through it (CI-42)
    ("tools/fingerprint_data.py", {"panel", "os_e2e"}),   # mksite.py, e2e_identify.py and the board_io line test generate lumilang-tools' corpus, library and vectors through it (CI-42)
    ("tools/boardview.py", {"probe", "panel", "os_e2e"}),   # hwsupport.py (mksite.py) and i2c_priors.py (i2c_ranked.h) read its bundle
    ("tools/driver_table.py", {"probe", "panel", "os_e2e"}),   # lcdgolden.py (the probe's Makefile) and hwsupport.py (mksite.py) read the driver table through it
    ("tools/lcdgolden.py", {"probe"}),   # probe/test/host/Makefile takes its driver switches from it (HW-97)
    ("tools/stackbound*", {"panel"}),            # the ship build bounds its stacks (UI-90)
    ("tools/imagebudget.py", {"panel", "lvglcmp"}),   # the budget step (CAP-7)
    ("tools/releasecheck.py", {"probe", "panel"}),   # the broker scan the no-broker action runs (DEV-14)
    ("tools/throwaway_broker.sh", {"probe", "panel"}),   # the login a build holds and that scan looks for
    ("tools/release_sign.py", {"panel"}), ("tools/test_release_sign.py", {"panel"}),   # the signer's step (CI-58)
    # plugc reads the held static DRAM before it composes a set with an internal_dram cost (PLG-109), so every plugc build does
    ("benchmarks/image-budget.json", {"panel", "lvglcmp", "os_e2e"}),
    ("benchmarks/ble-esp32.yml", {"panel", "lvglcmp", "os_e2e"}),   # cap_ble's internal_dram figure, in its capability.json
    ("tools/lvglcensus.py", {"panel", "lvglcmp"}), ("benchmarks/lvgl-usage.json", {"panel", "lvglcmp"}),   # the LVGL step reads both (CAP-8)
    ("tools/grey_blend_check.py", {"panel"}),   # the step after the baselines links the L8 blenders (CAP-12)
    ("tools/assert_sites.py", {"panel"}),   # the same step holds each LVGL check to its own call (WEB-103)
    ("tools/lumilangcensus.py", {"panel", "lvglcmp"}), ("benchmarks/lumilang-usage.json", {"panel", "lvglcmp"}),   # the LumiLang step reads both (CAP-9)
    ("tools/firmwarecensus.py", {"panel"}), ("benchmarks/firmware-usage.json", {"panel", "lvglcmp"}),   # the firmware step reads both (CAP-9)
    ("tools/shader_census.py", {"panel"}), ("benchmarks/shader-budget.json", {"panel"}),   # the paint shader step reads both (CAP-14)
    ("tools/vectorframes.py", {"panel"}), ("tools/psramtrace*", {"panel"}), ("tools/pixelbench.py", {"panel"}),   # the vector-off frame compare
    ("benchmarks/pixel-set.json", {"panel"}), ("benchmarks/pixel-ledger*", {"panel"}),   # boots the psramtrace bench through pixelbench, which names these (UI-95)
    ("tools/benchcache.py", {"panel"}), ("tools/benchcache_reads.c", {"panel"}), ("tools/benchnode.py", {"panel"}),   # pixelbench imports them (MEA-21)
    ("tools/sizefigures.py", {"panel"}), ("tools/sizerecords.py", {"panel", "lvglcmp"}),   # each leg's figures for the size report (CAP-9)
    ("tools/lumilangmin.py", {"panel", "lvglcmp"}),   # LumiLang-minimal's figures for the size report (MEA-22)
    ("tools/android_sizes.py", NONE),   # the APK's figures for the size report (CAP-7)
    ("tools/sizereport.py", {"panel"}),   # the size report job compares the legs' and the APK's figures, so a change to it builds them (CAP-9, CAP-7)
    ("tools/redact.py", {"panel", "lvglcmp", "os_e2e"}),   # the Sonos fixture these jobs replay names it as its redactor
    ("tools/sizeadvisory.py", {"panel", "lvglcmp"}),   # the size steps run their checks through it (CAP-9)
    ("tools/mathhelpers.py", {"panel"}), ("tools/math-helpers.json", {"panel"}),   # the helper step reads both (FMT-30)
    ("tools/record_from_ci.py", {"panel"}), ("tools/fixtures/ci-baseline-log.txt", {"panel"}),   # the baseline step runs its selftest on the fixture (CAP-9)
    ("tools/lumilangvalues.py", {"panel", "os_e2e", "lvglcmp"}),   # the value strings the generators and tests write (FMT-29)
    ("tools/savings_pull_request.py", {"panel", "os_e2e", "lvglcmp"}),   # the scheduled steps that record the size baselines run it (CI-40)
    ("tools/shipcheck.py", {"panel"}),            # the ship images and the PANEL_SIM build are checked with it (UI-118)
    ("tools/chainload.py", {"panel", "lvglcmp", "os_e2e"}),            # the board builds run it to place the loader
    ("tools/mksite.py", {"panel", "os_e2e"}),
    ("tools/boardsite.py", {"panel", "os_e2e"}),   # moved out of mksite.py (R56)
    ("tools/imagefacts.py", {"panel", "os_e2e"}),   # moved out of mksite.py (R56)
    ("tools/deps/", {"panel", "os_e2e"}),   # the pins mksite.py publishes the pages' scripts from (SEC-34)
    ("tools/nvsimage.js", {"panel", "lvglcmp", "os_e2e"}),   # the page's NVS writer; qemu_screen_confirm.py installs with it
    ("tools/firstflash.py", FIRMWARE | {"probe"}),   # imported by mksite.py and probe_version.py; the first-flash QEMU test runs it
    ("tools/boardpages.py", {"panel", "os_e2e"}),
    ("tools/experimental_boards.py", {"panel", "os_e2e"}),   # imported by mksite.py
    ("tools/hwsupport.py", {"panel", "os_e2e"}),   # mksite.py asks it what the firmware drives (HW-151)
    ("tools/harvest_boards/store.py", {"panel", "os_e2e"}),   # imported by experimental_boards.py (HW-120)
    ("tools/boardgen.py", {"probe", "panel", "os_e2e", "lvglcmp"}),   # the panel's board headers; image_class for experimental_boards.py (HW-94)
    ("tools/firmware_headers.*", {"probe", "panel", "os_e2e", "lvglcmp"}),   # CI-42: harness.py and both images run it
    ("tools/setupfields.py", {"probe", "panel", "os_e2e", "lvglcmp"}),
    ("tools/i2c_priors.py", {"probe"}),   # i2c_ranked.h
    ("tools/probe_version.py", {"probe"} | FIRMWARE),   # the probe image's version (CI-59); qemu_first_flash.py builds a probe too
    ("tools/lumilangpack/", {"panel", "os_e2e", "lvglcmp"}),   # panel/main/screens/screenpack.py packs the screens through it
    ("tools/lvbase.py", {"os_e2e"}), ("tools/lumilang-lsp/fixtures/", {"os_e2e"}),   # lumilang/test_full_colour.py draws lvbase's band and the probe documents that name these
    ("tools/fleetboards.py", {"os_e2e"}),   # test_regress.py draws each case on every board through it
    ("tools/lumilang-lsp/moved_examples.py", {"os_e2e"}), ("tools/lumilang-lsp/moved_labels.py", {"os_e2e"}), ("tools/lumilang-lsp/examples-at-pin.json", {"os_e2e"}),   # the examples the label check judges, by the engine's baseline
    ("tools/logic-reads.json", NONE),   # which logic host steps a change reaches (ci_when --traced); logic always runs
    ("tools/os-e2e-reads.json", {"os_e2e"}), ("tools/localgate_scope.py", {"os_e2e"}),   # which of its steps a change reaches          # lumilang/test_lazy.py splits documents through it
    ("tools/commitrule.py", NONE), ("tools/commitrule_exceptions.txt", NONE), (".githooks/commit-msg", NONE),   # the commit message rule (CI-23), checked in os-e2e-result
    ("tools/arc_cache.sh", {"os_e2e", "panel"}),   # the host-tier and wasi-sdk actions keep their tools through it
    ("tools/ci_shard.py", {"os_e2e", "panel"}), ("tools/ci-shard-weights.json", {"os_e2e", "panel"}),   # which part of a sharded job runs a step (CI-23); validate and logic always run
    ("tools/ci_par.py", {"os_e2e", "panel"}),   # the OS job runs its side-by-side steps through it, the Android job its widget tests; ci_stop.py names it
    ("tools/ci_stop.py", {"os_e2e", "panel"}),  # the OS and panel jobs name their red steps and await through it
    ("tools/ci_stop_watch.py", ALL),   # the CI-9 stop every heavy job runs (.github/actions/stop-on-red)
    ("tools/ci_stop_guard.sh", ALL),   # sourced by every bash of those jobs once the stop began
    ("tools/ci_when.py", {"os_e2e", "panel", "lvglcmp"}),   # steps there run on a pull request through it
    ("tools/ci_verdict.py", {"os_e2e", "panel", "lvglcmp"}),   # ci_when imports it to reuse an earlier pass (CI-61)
    ("tools/ci_workflow.py", {"os_e2e", "panel", "lvglcmp"}),   # ci_when imports it to find a step by name
    ("tools/ci_kept.py", {"os_e2e", "panel", "lvglcmp"}),   # ci_when imports it for --kept; the OS park steps write its records
    ("tools/ci_trace.py", {"os_e2e", "panel", "lvglcmp"}),   # localgate_scope imports its SHARED steps
    ("tools/wasicheck.py", {"os_e2e"}), ("tools/movedcheck.py", {"os_e2e"}),
    ("tools/package.json", {"os_e2e"}),
    ("tools/websim/", FIRMWARE), ("tools/wasmsim/", FIRMWARE), ("tools/lumilangdump/", FIRMWARE),
    ("tools/lumilanggen.py", FIRMWARE), ("tools/lumilanglog.py", FIRMWARE), ("tools/globalsdoc.py", {"os_e2e"}),
    ("tools/lumilang_remote_server.py", FIRMWARE), ("tools/csource.py", FIRMWARE),
    ("tools/fetchdep.*", FIRMWARE | {"probe"}), ("tools/transient.py", FIRMWARE | {"probe"}), ("tools/ccache_namespace.cmake", FIRMWARE | {"probe"}),   # every IDF project includes it (PLAB-3)
    ("tools/emulator_broker.cmake", {"panel", "os_e2e", "lvglcmp"}),   # panel/CMakeLists.txt includes it, and plugc.py names it (DEV-13)
    ("tools/python_score.py", FIRMWARE), ("benchmarks/python-score.jsonl", {"os_e2e"}), ("benchmarks/python-switches.yml", {"os_e2e"}),   # test_python_score.py (an os-e2e step) runs the score; plugin/ reads it (PLG-172)
    ("tools/ci_ccache_env.sh", {"probe", "panel"}), ("tools/labclean.py", FIRMWARE), ("tools/labcpu.py", FIRMWARE), ("tools/mkstore.py", FIRMWARE),
    ("tools/pixelpool.py", FIRMWARE),   # mdigen.py lays the icons out through it
    ("tools/fontshare.py", {"os_e2e"}),   # hidpi/mkfonts.py reads each face's pictures through it
    ("tools/ota_signature.py", FIRMWARE),   # plugc embeds the dev manifest signer through it (DEV-58)
    ("tools/otaflash.py", FIRMWARE), ("tools/boardident.py", FIRMWARE), ("tools/storeserve.py", FIRMWARE),
    ("tools/npm_ci.sh", {"os_e2e", "lvglcmp"}),   # their npm steps run it
    ("tools/ci_host_ccache.sh", {"os_e2e", "lvglcmp"}),   # the host and wasm compiles' cache of the OS and lvglcmp jobs; logic, which no flag gates, runs it too (CI-12)
    ("tools/ci_apt.sh", {"os_e2e", "lvglcmp"}),   # the OS job's installs, lvglcmp's ccache and the docs editor's browser libraries (CI-51)
    ("tools/lumilangcompare/", {"panel"}), ("tools/bench_support.h", {"panel"}),   # the panel job links the bench image (MEA-3)
    ("tools/bench_counter.h", FIRMWARE),   # panel/test and the bench image count with it
    ("tools/", NONE),                             # every other script is read by logic/validate/dev only
    ("mcp/", FIRMWARE), ("netscout/", FIRMWARE),
    ("package.json", FIRMWARE), ("package-lock.json", FIRMWARE),
    ("ruff.toml", NONE),
    (".gitmodules", SUBMODULE_READERS),   # .github/actions/submodules reads them all; a pointer bump is classified before this table
    ("lumilang-ha", SUBMODULE_READERS), ("lumilang-business", SUBMODULE_READERS),
    ("lumilang-fleet-api", SUBMODULE_READERS), ("lumilang-mcp", SUBMODULE_READERS), ("private-devtools", SUBMODULE_READERS),
    ("panel/test/hostile_corpus/", FIRMWARE),   # the hardening corpus the fuzzers read (SEC-20)
    ("research/lumilang-hardening-2026-10/", {"os_e2e"}), ("research/shapes3d-poc/", {"os_e2e"}),   # corpus and example generators its tests import
    ("benchmarks/oneshot/", {"os_e2e"}),          # its scorer test draws the reference examples through the harness os-e2e builds (FMT-23)
    ("benchmarks/", NONE), ("lessons/", NONE), ("research/", NONE),
    (REGISTER, FIRMWARE),                         # only reached when a costs: map changed
)


class DiffError(RuntimeError):
    """The diff could not be computed cleanly - callers fail closed."""


def _run(args, cwd=None):
    r = subprocess.run(["git"] + args, cwd=cwd, capture_output=True, text=True)
    if r.returncode != 0:
        raise DiffError("git %s: %s" % (" ".join(args), r.stderr.strip()))
    return r.stdout


def _say(msg):
    sys.stderr.write("ci_changes: %s\n" % msg)


def consumers(path):
    """The jobs that read `path`, or None when TABLE does not know."""
    for pat, jobs in TABLE:
        if pat.endswith("/"):
            if path.startswith(pat):
                return frozenset(jobs)
        elif fnmatch.fnmatchcase(path, pat):
            return frozenset(jobs)
    return None


def board_states(path, chip=None, technology=None, root=None):
    """Whether boards/<id>.yml states `mcu.chip` == chip or `panel.tech` == technology; True when the file cannot be read (fails closed)."""
    if not (path.startswith("boards/") and path.endswith(".yml") and path.count("/") == 1):
        return False
    try:
        board = yaml.safe_load((Path(root or Path(__file__).resolve().parent.parent) / path).read_text())
        return (chip is not None and board["mcu"].get("chip") == chip) or (technology is not None and board["panel"].get("tech") == technology)
    except (OSError, yaml.YAMLError, KeyError, TypeError, AttributeError):
        return True


def diff_paths(base, head, cwd=None, dots="..."):
    """Paths that differ between base and head. `...` is the merge-base
    diff; `..` compares the two trees. --no-renames: a move out of panel/ names both paths. merge-base is asked first so a
    shallow checkout raises here, naming the command."""
    _run(["merge-base", base, head], cwd=cwd)
    out = _run(["diff", "--name-only", "--no-renames", "%s%s%s" % (base, dots, head)], cwd=cwd)
    return [line for line in out.splitlines() if line]


def is_prose(path):
    """No gated job reads it: a .md outside the build trees, and an agent's CLAUDE.md or AGENTS.md anywhere."""
    return path.startswith(PROSE_PREFIXES) or path.endswith(AGENT_NOTES) or (
        path.endswith(".md") and not path.startswith(BUILD_PREFIXES))


def register_costs(rev, cwd=None):
    """{entry: costs map text} in requirements.yml at `rev`, as plugc.py reads it."""
    text = _run(["show", "%s:%s" % (rev, REGISTER)], cwd=cwd)
    found = [(b, re.search(r"^    costs:\s*\{(.*?)\}\s*$", b, re.M | re.S))
             for b in re.split(r"\n(?=  - id: )", text)]
    return {b.split("\n", 1)[0]: m.group(1) for b, m in found if m}


def build_paths(base, head, cwd=None, dots="..."):
    """diff_paths() less the prose no gated job reads."""
    paths = [p for p in diff_paths(base, head, cwd, dots) if not is_prose(p)]
    if REGISTER in paths:
        mb = _run(["merge-base", base, head], cwd=cwd).strip()
        old = mb if dots == "..." else base
        if register_costs(old, cwd) == register_costs(head, cwd):
            paths.remove(REGISTER)
    return paths


def jobs_for(paths):
    """{job: bool}. A path with no TABLE rule starts every job."""
    hit = set()
    for p in paths:
        c = consumers(p)
        hit |= ALL if c is None else c
        if board_states(p, technology=EPAPER_TECHNOLOGY):
            hit.add("lvglcmp")
    return {j: j in hit for j in JOBS}


def image_plugins(root):
    """(the P4 image's plugins, a 4 MB class image's), from where the panel job reads them: store.json's shipped-p4 row and class_image."""
    stored = json.loads((root / "plugin/store/store.json").read_text())["sets"]
    classes = re.search(r'plugc\.py --target "\$1" build \$\(apps (.+)\) --name ship', (root / WORKFLOW).read_text())
    return next(row["plugins"] for row in stored if row["name"] == "shipped-p4"), classes.group(1).split()


@functools.lru_cache(maxsize=None)
def composed_directories():
    """{build flag: the component directories its images link}: what plugc.py resolves for each target, and the
    panel/components libraries those name in their CMakeLists.txt. None when it cannot be resolved. @req CI-9"""
    root = Path(__file__).resolve().parent.parent
    sys.path.insert(0, str(root / "plugin"))
    try:
        import plugc
        libraries = {path.parent.name: path.parent for path in root.glob("panel/components/*/CMakeLists.txt")}
        chip_plugins, class_plugins = image_plugins(root)
        linked = {}
        for flag, targets in IMAGE_TARGETS.items():
            queue, found = [], set()
            for target in targets:
                with contextlib.redirect_stdout(io.StringIO()):   # stdout is $GITHUB_OUTPUT
                    composed = plugc.resolve_for_target(chip_plugins if flag == "build_p4" else class_plugins, target, {})
                queue += [component["dir"] for component in composed["components"].values()]
            while queue:
                directory = queue.pop()
                if directory not in found:
                    found.add(directory)
                    named = set(re.findall(r"\w+", (directory / "CMakeLists.txt").read_text()))
                    queue += [libraries[name] for name in named & set(libraries)]
            linked[flag] = {directory.relative_to(root).as_posix() for directory in found}
        return linked
    except Exception as error:  # noqa: BLE001 - any failure means "build it"
        _say("the images' plugin sets do not resolve (%s: %s), so a component change builds every image" % (type(error).__name__, error))
        return None


def links(flag, path):
    """Whether `flag`'s images link the component `path` is in. A directory that is gone counts: what linked it is gone too."""
    if not path.startswith(COMPOSED_TREES) or path.endswith(".md") or Path(path).name.startswith("test_"):
        return False
    directory, linked = "/".join(path.split("/")[:3]), composed_directories()
    return linked is None or directory in linked[flag] or not (Path(__file__).resolve().parent.parent / directory).exists()


def uploads(paths):
    probe = any(p.startswith(PROBE_PREFIXES) for p in paths)
    firmware = any(p.startswith(FIRMWARE_PREFIXES) for p in paths)
    def touches(patterns):
        return any(fnmatch.fnmatchcase(path, pattern) for path in paths for pattern in patterns)
    def builds(flag, patterns):
        return touches(patterns) or any(links(flag, path) for path in paths)
    return {"upload_probe": probe, "upload_firmware": firmware,
            "build_p4": builds("build_p4", P4_PATHS) or "boards" in paths or any(board_states(path, chip=DSI_CHIP) for path in paths),
            "build_epd": touches(EPD_PATHS) or "boards" in paths or any(board_states(path, technology=EPAPER_TECHNOLOGY) for path in paths),
            "build_esp32c3_4mb": builds("build_esp32c3_4mb", ESP32C3_4MB_PATHS),
            "build_esp32s3_4mb": builds("build_esp32s3_4mb", ESP32S3_4MB_PATHS),
            "build_esp32_4mb": builds("build_esp32_4mb", ESP32_4MB_PATHS), "build_experimental": touches(EXPERIMENTAL_PATHS)}


def _ci_when_paths(run):
    """The PATH arguments of every `tools/ci_when.py` call in a step's run text."""
    paths, options = [], {"--base", "--step", "--kept"}
    for line in str(run).replace("\\\n", " ").splitlines():
        if "ci_when.py" not in line:
            continue
        try:   # its COMMAND, after ` -- `, may open a quote that a later line closes
            words = shlex.split(line.split("ci_when.py", 1)[1].split(" -- ", 1)[0], comments=True)
        except ValueError:
            return None
        skip = False
        for word in words:
            if skip or word in options:
                skip = not skip
            elif not word.startswith("-"):
                paths.append(word)
    return paths


@functools.lru_cache(maxsize=None)
def panel_step_paths(repository=None, of=PANEL_JOBS, part=None):
    """Every path a step of the jobs `of` (the panel jobs) names to tools/ci_when.py, as a tuple; None when build.yml cannot be read.
    With `part`, only the steps whose `if:` names `matrix.part == '<part>'`."""
    try:
        jobs = ci_workflow.load(repository or str(Path(__file__).resolve().parent.parent)).get("jobs") or {}
        found = []
        for job in of:
            for step in ci_workflow.steps(jobs[job]):
                if part and "matrix.part == '%s'" % part not in str(step.get("if", "")):
                    continue
                named = _ci_when_paths(step.get("run", ""))
                if named is None:
                    return None
                found += named
        return tuple(sorted(set(found)))
    except Exception as error:  # noqa: BLE001 - unreadable means "no companion": the image builds
        _say("the panel jobs' step paths do not resolve (%s: %s), so only lumilang/ narrows" % (type(error).__name__, error))
        return None


def kernel_reach(paths, edited_jobs, step_paths):
    """Why a pull request starts panel-kernels, or "" when every step of it would skip by its own ci_when list (CI-9): a path one
    of those lists names, a build.yml edit of the job (`edited_jobs`: the job ids it changed; None, all of them), or lists that
    cannot be read. The steps still decide; this spares a runner an empty job and the esp32s3 leg its wait."""
    if step_paths is None:
        return "its steps' paths cannot be read"
    if edited_jobs is None or KERNELS_JOB in edited_jobs:
        return "build.yml edits %s" % ("the workflow outside its jobs" if edited_jobs is None else KERNELS_JOB)
    touched = next((path for path in paths if path.startswith(step_paths)), None)
    return "%s is a path one of its steps reads" % touched if touched else ""


def kernel_costs(flag, everything, edit, pull_request):
    """Whether panel-kernels' `costs` part (the QEMU cost ratchets) starts: on a pull request only when the diff reaches its own steps'
    paths or build.yml edits the job; on every other run whenever the job runs. @req CI-9"""
    if not (pull_request and flag):
        return flag
    edited = edit[2] if edit is not None else None if WORKFLOW in everything else frozenset()
    return bool(kernel_reach(everything, edited, panel_step_paths(of=(KERNELS_JOB,), part="costs")))


def narrow_kernels(flag, everything, edit, pull_request):
    """The kernel flag, narrowed on a pull request by kernel_reach of its diff and its build.yml edit (workflow_scope's
    answer, None when it has none), said."""
    if not (pull_request and flag):
        return flag
    edited = edit[2] if edit is not None else None if WORKFLOW in everything else frozenset()
    why = kernel_reach(everything, edited, panel_step_paths(of=(KERNELS_JOB,)))
    _say("%s: %s" % (KERNELS_JOB, why or "this change touches no path its steps read, so a pull request skips it"))
    return bool(why)


def lumilang_companion(path, step_paths):
    """True when no panel or panel-kernels step reads `path`: a LUMILANG_COMPANIONS path no ci_when list of theirs names."""
    if step_paths is None or path.startswith(("panel/test/", "plugin/host/")) or not path.startswith(LUMILANG_COMPANIONS):
        return False
    return not any(path.startswith(named) or named.startswith(path) for named in step_paths)


def lumilang_only(paths, step_paths=()):
    """True when a pull request changes files under lumilang/ and nothing else an image build reads (CI-23)."""
    return any(path.startswith(LUMILANG_TREE) for path in paths) and all(
        path.startswith(LUMILANG_TREE) or lumilang_companion(path, step_paths) for path in paths)


def narrow_lumilang(out, paths, pull_request=True, workflow_edit=None):
    """A pull request that changes only lumilang/ (and LUMILANG_COMPANIONS) and nothing the firmware compiles (LUMILANG_FIRMWARE) builds no
    image: the panel jobs skip (their required contexts report success). A change to what the firmware compiles builds every image
    TABLE says it reaches, on the pull request: the LumiLang objects compiled alone cannot link, and #5302 broke LumiLang-minimal and both
    4 MB images on main through that gap (CI-23)."""
    if not (pull_request and workflow_edit is None and lumilang_only(paths, panel_step_paths())):
        return out
    if any(path.startswith(LUMILANG_FIRMWARE) for path in paths):
        return out
    return {**out, **dict.fromkeys(LUMILANG_FLAGS, False), KERNELS_FLAG: False}


def panel_image_path(path):
    """True when the published panel images can read `path`: a path TABLE does not know, or one the panel jobs read that
    PANEL_IMAGE does not mark check-only."""
    jobs = consumers(path)
    if jobs is None:
        return True
    if "panel" not in jobs:
        return False
    return next((image for pattern, image in PANEL_IMAGE
                 if (path.startswith(pattern) if pattern.endswith("/") else fnmatch.fnmatchcase(path, pattern))), True)


def probe_image_path(path):
    """True when the probe image can read `path`: one of the inputs its version hashes (CI-59), or a path TABLE does not know."""
    import probe_version
    return consumers(path) is None or (not path.endswith(probe_version.SKIPPED) and any(
        path.startswith(entry) if entry.endswith("/") else path == entry for entry in probe_version.INPUTS))


def check_step(step):
    """True for a panel step that checks the images and changes none: one PANEL_CHECK_STEPS names, the CI-9 stop, and the
    uploads of the census inputs and the size figures."""
    uploaded = str((step.get("with") or {}).get("name", ""))
    return step.get("name") in PANEL_CHECK_STEPS or step.get("uses") == "./.github/actions/stop-on-red" or (
        str(step.get("uses", "")).startswith("actions/upload-artifact") and uploaded.startswith(("census-inputs-", "sizes-")))


def panel_image_steps(job):
    """The part of the panel job its images come from: its settings and every step that is not a check_step."""
    return {**{key: value for key, value in job.items() if key != "steps"},
            "steps": [step for step in ci_workflow.steps(job) if not check_step(step)]}


IMAGE_SETTINGS = ("env", "defaults")   # what build.yml outside its jobs can change in an image: PANEL_SET, a shell


def panel_image_edited(base, head, repository=None):
    """True when build.yml's panel image steps, or its env or defaults, differ between the fork point and head."""
    fork = _run(["merge-base", base, head], cwd=repository).strip()
    old, new = _workflow_at(fork, repository), _workflow_at(head, repository)
    if old is None or new is None or any(old.get(key) != new.get(key) for key in IMAGE_SETTINGS):
        return True
    sides = [(flow.get("jobs") or {}).get(JOB_ID["panel"]) for flow in (old, new)]
    return None in sides or panel_image_steps(sides[0]) != panel_image_steps(sides[1])


def image_flags(out, paths, everything, base, head, repository=None):
    """{image flag: bool}: whether this diff changes what the probe or panel image is built from (CI-60)."""
    panel = any(panel_image_path(path) for path in paths if not _workflow_file(path)) or (
        WORKFLOW in everything and panel_image_edited(base, head, repository))
    probe = any(probe_image_path(path) for path in paths)
    return {"image_probe": out["run_probe"] and probe, "image_panel": out["run_panel"] and panel}


def buckets_for(paths):
    run = jobs_for(paths)
    return {**{"run_" + job: run[job] for job in JOBS}, **uploads(paths), WEB_FLAG: run["os_e2e"], KERNELS_FLAG: run["panel"],
            COSTS_FLAG: run["panel"]}


def wasm_path(repository=None):
    """The `wasm_path` patterns tools/ci_trace.py wrote into tools/os-e2e-reads.json, or None when it has none."""
    root = Path(repository) if repository else Path(__file__).resolve().parent.parent
    try:
        patterns = json.loads((root / "tools/os-e2e-reads.json").read_text())["wasm_path"]
    except (OSError, ValueError, KeyError, TypeError):
        return None
    return tuple(patterns) if isinstance(patterns, list) and patterns else None


def web_reach(paths, scope, edited, patterns):
    """Why a pull request's diff starts the browser-simulator shard, or "" when it leaves the wasm path alone."""
    if patterns is None:
        return "tools/os-e2e-reads.json has no wasm_path"
    if scope["class"] == "full":
        return "the change's class is full (a shared root or a path TABLE does not know)"
    if WEB_JOB in edited:
        return "build.yml edits %s" % WEB_JOB
    if ci_trace.ENGINE_PIN in paths:
        return "the engine's pin moves, and this shard holds its frozen ceilings"
    hit = next((path for path in paths
                if any(path.startswith(pattern) if pattern.endswith("/") else path == pattern for pattern in patterns)), "")
    return hit and "%s is on the wasm path" % hit


# ------------------------------------------------------------ a build.yml edit

WORKFLOW = ".github/workflows/build.yml"
WORKFLOW_SOURCES = ".github/workflows-src/"   # edited with build.yml, which is generated from them
# What reads the workflow itself: TABLE's wiring and every job's reads (cidog), the step register and the
# timeouts (cibudget, in lint), the second-pin scan (idfcheck, in bound).
WORKFLOW_LINT = ("cidog", "lint", "bound")
OWN_GROUPS = {"logic": ci_classes.LOGIC, "validate": ci_classes.VALIDATE}
GROUP_FLAG = re.compile(r"needs\.changes\.outputs\.g_(\w+) != 'false'")


def keyed_steps(job):
    """[(key, step, block)] in order: a step's key is its name (else its action or first run line) and how many
    steps before it had that key; block is the index of the top-level step it is, or sits in a `parallel:` of."""
    seen, out = {}, []
    for block, top in enumerate(ci_workflow.blocks(job)):
        for step in top.get("parallel", [top]):
            name = ci_workflow.step_key(step)
            seen[name] = seen.get(name, 0) + 1
            out.append(("%s#%d" % (name, seen[name]), step, block))
    return out


def _grouping(side, kept):
    """For each kept step, the kept steps in its block: equal on both sides when no step changed blocks."""
    return [[other for other in kept if side[other][1] == side[key][1]] for key in kept]


def _without(mapping, key):
    return {name: value for name, value in mapping.items() if name != key}


def _changed_step_groups(before, after, own):
    """The groups named by each step that differs between the two sides; None when one names none of `own`."""
    groups = set()
    for key in before.keys() | after.keys():
        if before.get(key, (None,))[0] == after.get(key, (None,))[0]:
            continue
        flags = {flag for side in (before, after) if key in side
                 for flag in GROUP_FLAG.findall(str(side[key][0].get("if", "")))}
        if not flags or not flags <= set(own):
            return None
        groups |= flags
    return groups


def step_groups(old, new, own):
    """The check groups an edit of logic or validate reaches: each added, removed or changed step's group, and
    every group of the job when its header, a setup step's or the steps' order or `parallel:` grouping changed."""
    if _without(old, "steps") != _without(new, "steps"):
        return set(own)
    before = {key: (step, block) for key, step, block in keyed_steps(old)}
    after = {key: (step, block) for key, step, block in keyed_steps(new)}
    kept = [key for key in before if key in after]
    if kept != [key for key in after if key in before] or _grouping(before, kept) != _grouping(after, kept):
        return set(own)
    groups = _changed_step_groups(before, after, own)
    return set(own) if groups is None else groups


def _workflow_at(revision, repository):
    """build.yml at `revision`, parsed, or None when it does not parse to a mapping."""
    try:
        return ci_workflow.load(repository or ".", revision)
    except ValueError:
        return None


def changed_jobs(old, new):
    """The build.yml jobs whose definition differs between two parsed workflows; None, every job, when either side is
    None or anything outside `jobs:` or the `changes` job differs. prgate reads a pull request's reach with it too."""
    if old is None or new is None or _without(old, "jobs") != _without(new, "jobs"):
        return None
    before, after = old.get("jobs") or {}, new.get("jobs") or {}
    changed = {job for job in before.keys() | after.keys() if before.get(job) != after.get(job)}
    return None if "changes" in changed else changed


def workflow_scope(base, head, repository=None):
    """(gated jobs, check groups, job ids) a pull request's build.yml edit reaches: the gated jobs whose definition
    changed, the groups of the logic and validate steps it changed and the workflow's own checks, and the build.yml
    jobs whose definition changed. None, the
    full set, when anything outside `jobs:` or the `changes` job changed, or either side does not parse."""
    fork = _run(["merge-base", base, head], cwd=repository).strip()
    old, new = _workflow_at(fork, repository), _workflow_at(head, repository)
    changed = changed_jobs(old, new)
    if changed is None:
        return None
    before, after = old.get("jobs") or {}, new.get("jobs") or {}
    groups = set(WORKFLOW_LINT)
    for job in changed & OWN_GROUPS.keys():
        groups |= step_groups(before.get(job) or {}, after.get(job) or {}, OWN_GROUPS[job])
    return {gated for gated in JOBS if set(job_ids(gated)) & changed}, groups, changed


def job_ids(gated):
    """The build.yml jobs a gated job is: its shards, or the one job."""
    return SPLIT_JOBS.get(gated, (JOB_ID[gated],))


def with_workflow_edit(out, scope, jobs, groups):
    """The rest of the diff's outputs and scope, widened by what its build.yml edit reaches."""
    out = {**out, **{"run_" + gated: out["run_" + gated] or gated in jobs for gated in JOBS}}
    if scope["class"] == "full":   # every check group already; the jobs above still count, since a shared root may read none of them
        return out, scope
    edit = "workflow: build.yml edits %s" % (", ".join(JOB_ID[gated] for gated in sorted(jobs)) or "no gated job")
    rest = [] if scope["class"] == "none" else [scope["class"]]
    return out, {**scope, "class": "+".join(rest + ["workflow"]), "groups": scope["groups"] | groups,
                 "reason": "; ".join(([scope["reason"]] if rest else []) + [edit])}


# ------------------------------------------------------------ Layer B


def _kernel_parts(jobs):
    """`jobs`, a skipped panel-kernels listed as its parts: a matrix job its `if:` skips is listed once, unexpanded."""
    skipped = [job for job in jobs if job.get("name") == KERNELS_NAME and job.get("conclusion") == "skipped"]
    return jobs + [{**job, "name": part} for job in skipped for part in JOB_NAMES["panel"][-2:]]


def real_work(jobs, name):
    """True when every job called `name` in this run's job list finished
    success AND the first did the work: its checkout step, which the gate guards, ran.
    A later leg (the P4 probe, the other chips, the browser simulator) skips on its own flag, or is absent: a pull
    request's matrix leaves out a leg its gate would skip (legs())."""
    mine = [job for job in _kernel_parts(jobs) if job.get("name") in JOB_NAMES[name]]
    if not set(JOB_NAMES[name]) - OPTIONAL_LEGS <= {job.get("name") for job in mine}:   # a required leg missing
        return False
    lead = next(job for job in mine if job.get("name") == JOB_NAMES[name][0])
    if lead.get("conclusion") != "success" or any(job.get("conclusion") not in ("success", "skipped") for job in mine):
        return False   # a later leg's job-level `if:` (panel-kernels) reports skipped
    return any(step.get("name", "").startswith("Run actions/checkout")
               and step.get("conclusion") == "success" for step in lead.get("steps", []))


MAIN_BRANCH = "origin/main"
LANDING_MARGIN_SECONDS = 120   # GitHub may compute a run's merge ref this long before it creates the run
GITHUB_COMMITTER = "noreply@github.com"   # GitHub commits a merge as it lands, so its commit time is its landing time
PANEL_REUSE_SECONDS = 60 * 3600   # under the sizes-* artifacts' 3 days (selftest reads build.yml), so a carry still finds them
MAIN_DEPTH = 3000


def main_history(checkout=None):
    """[(sha, commit time, committer email)] of main's first-parent history, newest first. Raises DiffError."""
    out = _run(["log", "--first-parent", "-%d" % MAIN_DEPTH, "--format=%H %ct %ce", MAIN_BRANCH], cwd=checkout)
    return [(sha, int(seconds), email) for sha, seconds, email in (line.split(" ", 2) for line in out.splitlines())]


def created(run):
    """The run's creation time in seconds; a re-run keeps it, as it keeps the run's merge commit."""
    return datetime.datetime.strptime(run["created_at"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=datetime.timezone.utc).timestamp()


def run_base(run, history):
    """The main commit `run` merged onto: main's tip when the run was created, by landing times; None unless provable.
    The runs API's pull_requests[].base.sha is the PR's base now, not the run's (#5372's runs of 12-09 name 73e1fa9b of 12-10)."""
    began, later = created(run), None
    for sha, landed, committer in history:
        if committer != GITHUB_COMMITTER or (later is not None and landed > later):
            return None   # a commit time that need not be a landing time
        if landed <= began - LANDING_MARGIN_SECONDS:
            return sha
        if landed < began + LANDING_MARGIN_SECONDS:
            return None   # landed while the run's merge ref may have been computed
        later = landed
    return None


def merge_parent(head, checkout=None):
    """The main commit this run's checkout merged `head` onto: HEAD's first parent when HEAD is GitHub's merge of `head`;
    else None. The event's base.sha lags it once main moves."""
    try:
        commit = _run(["cat-file", "commit", "HEAD"], cwd=checkout)
    except DiffError:
        return None
    parents = re.findall(r"^parent ([0-9a-f]{40})$", commit.partition("\n\n")[0], re.M)
    return parents[0] if len(parents) == 2 and parents[1] == head else None


def prior_passes(runs, jobs_of, pr, head, need):
    """{job: (sha, run)} - for each job in `need`, the newest earlier commit of
    PR `pr` on which it did real work and passed, and that run."""
    found = {}
    for run in runs:
        if run.get("head_sha") == head or run.get("status") != "completed":
            continue
        if not any(entry.get("number") == pr for entry in run.get("pull_requests") or []):
            continue
        todo = [job for job in need if job not in found]
        if not todo:
            break
        jobs = jobs_of(run["id"])
        for job in todo:
            if real_work(jobs, job):
                found[job] = (run["head_sha"], run)
    return found


def reusable(job, old_head, old_base, base, head, cwd=None):
    """True when `job` ran on the merge of old_base and old_head, and nothing it
    reads differs on the merge of base and head: same fork point, and neither
    the branch nor the base moved over a path it consumes. Raises DiffError."""
    _run(["merge-base", "--is-ancestor", old_head, head], cwd=cwd)
    if old_base != base:
        _run(["merge-base", "--is-ancestor", old_base, base], cwd=cwd)
    if _run(["merge-base", old_base, old_head], cwd=cwd) != _run(["merge-base", base, head], cwd=cwd):
        return False
    paths = build_paths(old_head, head, cwd, dots="..")
    if old_base != base:
        paths += build_paths(old_base, base, cwd, dots="..")
    return not jobs_for(paths)[job]


def pull_request_runs(number, api):
    """(repository, PR `number`'s completed build runs, newest first, as `api(path)` returns them); raises on any failure."""
    branch = os.environ["CI_PR_BRANCH"]
    repository = os.environ["GITHUB_REPOSITORY"]
    runs = api("repos/%s/actions/workflows/build.yml/runs?event=pull_request&status=completed"
               "&branch=%s&per_page=50" % (repository, urllib.parse.quote(branch, safe="")))["workflow_runs"]
    return repository, [run for run in runs if any(entry.get("number") == number for entry in run.get("pull_requests") or [])]


def incremental(need, base, head, number, api, checkout=None, history=None):
    """{job: (sha, run id)} for the jobs of `need` that an earlier pass of this PR covers, on `base` (proven: merge_parent).
    `api(path)` returns parsed JSON and raises on any failure; any failure
    at all answers {} so the job runs. `history`: main_history(), read when None."""
    skip = {}
    try:
        repository, runs = pull_request_runs(number, api)
        found = prior_passes(
            runs, lambda rid: api("repos/%s/actions/runs/%s/jobs?filter=latest&per_page=100"
                                  % (repository, rid))["jobs"], number, head, need)
        history = main_history(checkout) if found and history is None else history
        for job, (sha, run) in found.items():
            old_base = run_base(run, history)
            if old_base is None:
                _say("%s: run %s's base is not provable, so it runs" % (job, run["id"]))
                continue
            if job == "panel" and (old_base != base or time.time() - created(run) > PANEL_REUSE_SECONDS):
                continue   # a carry names this base, and must find the run's sizes-* artifacts
            try:
                if reusable(job, sha, old_base, base, head, checkout):
                    skip[job] = (sha, run["id"])
            except DiffError:
                continue
    except Exception as exc:  # noqa: BLE001 - any failure means "run it"
        _say("no incremental skip (%s: %s)" % (type(exc).__name__, exc))
        return {}
    return skip


# A path a re-push may bring alone and still narrow to its own checks: prose, the register, or a test.
TEST_PATH = re.compile(r"(^|/)(tests?/|test_[^/]+$|[^/]+_test\.[^/]+$)")


def quiet_path(path, subs=frozenset()):
    """True for docs, the register and tests: the path classes a re-push narrows from the previous green head on."""
    kind = ci_classes.path_class(path, subs)[0]
    return kind in ("prose", "register") or (kind is not None and bool(TEST_PATH.search(path)))


def green_head(runs, number, base, head, checkout=None, history=None):
    """The newest earlier head of PR `number` whose whole build run passed provably on this same base, an ancestor of `head`; None."""
    for run in runs:
        mine = any(entry.get("number") == number for entry in run.get("pull_requests") or [])
        if run.get("head_sha") == head or run.get("conclusion") != "success" or not mine:
            continue
        history = main_history(checkout) if history is None else history
        if run_base(run, history) != base:
            continue
        try:
            _run(["merge-base", "--is-ancestor", run["head_sha"], head], cwd=checkout)
        except DiffError:
            continue
        return run["head_sha"]
    return None


def since_green(base, head, number, api, checkout=None, history=None):
    """(the previous green head, the paths since it) when this push brings docs, register or tests alone on top of a head
    whose run passed against the same base; None otherwise, any failure included."""
    try:
        _repository, runs = pull_request_runs(number, api)
        green = green_head(runs, number, base, head, checkout, history)
        if green is None:
            return None
        paths = diff_paths(green, head, checkout, dots="..")
        try:
            subs = ci_classes.submodules(_run(["show", head + ":.gitmodules"], cwd=checkout))
        except DiffError:
            subs = set()
        return (green, paths) if paths and all(quiet_path(path, subs) for path in paths) else None
    except Exception as error:  # noqa: BLE001 - any failure means the whole PR's diff decides
        _say("no narrowing from a green head (%s: %s)" % (type(error).__name__, error))
        return None


def narrow_since_green(out, scope, green, base, head, checkout=None):
    """(out, scope) with the check groups and every gated job but the panel taken from green..head alone. The panel job stays
    as the whole diff decides it (and Layer B), so the size report always has this head's figures or a pass's it carries."""
    own, own_scope = classify_diff(green, head, checkout, narrow_workflow=True)
    for job in JOBS:
        if job != "panel":
            out["run_" + job] = own["run_" + job]
    out[WEB_FLAG] = out[WEB_FLAG] and own[WEB_FLAG]
    reason = "docs, register or tests alone since %s, which passed on this base: %s" % (green[:10], own_scope["reason"])
    return out, {**own_scope, "reason": reason}


def gh_api(path):
    return github_api.api("/" + path)


def _workflow_file(path):
    return path == WORKFLOW or path.startswith(WORKFLOW_SOURCES)


def classify_diff(base, head, repository=None, narrow_workflow=False):
    """(outputs, scope) for base..head, narrowed by the change's class; with narrow_workflow, a build.yml edit
    runs what it reaches (workflow_scope) rather than everything. Raises DiffError."""
    paths = build_paths(base, head, repository)
    everything = diff_paths(base, head, repository)
    edit = workflow_scope(base, head, repository) if narrow_workflow and WORKFLOW in everything else None
    if edit is not None:
        paths, everything = ([path for path in side if not _workflow_file(path)] for side in (paths, everything))
    try:
        subs = ci_classes.submodules(_run(["show", head + ":.gitmodules"], cwd=repository))
    except DiffError:
        subs = set()
    scope = ci_classes.scope(everything, REGISTER in paths, subs)
    out = buckets_for(paths)
    run = ci_classes.apply_jobs(scope, {job: out["run_" + job] for job in JOBS}, consumers)
    out = {**out, **{"run_" + gated: value for gated, value in run.items()}}
    out, scope = with_workflow_edit(out, scope, *edit[:2]) if edit is not None else (out, scope)
    out[KERNELS_FLAG] = out["run_panel"]
    out = narrow_lumilang(out, paths, narrow_workflow, edit)
    out[KERNELS_FLAG] = narrow_kernels(out[KERNELS_FLAG], everything, edit, narrow_workflow)
    out[COSTS_FLAG] = kernel_costs(out[KERNELS_FLAG], everything, edit, narrow_workflow)
    out[WEB_FLAG] = out["run_os_e2e"]
    out.update(image_flags(out, paths, everything, base, head, repository))
    if narrow_workflow and out["run_os_e2e"]:
        why = web_reach(paths, scope, edit[2] if edit is not None else set(), wasm_path(repository))
        out[WEB_FLAG] = bool(why)
        _say("%s: %s" % (WEB_JOB, why or "this change touches nothing on the wasm path, so a pull request skips it"))
    return out, scope


SIZE_FROM = "size_from"   # the run whose panel figures stand for this head's: Layer B skipped the panel job on it


def published_sha(before, published, repository=None):
    """`published`, the sha the flashing page was last published from (tools/site_publish.py published), when it is `before` or an
    ancestor of it; else "".
    @req CI-9"""
    if not re.fullmatch(r"[0-9a-f]{40}", published or ""):
        return ""
    try:
        _run(["merge-base", "--is-ancestor", published, before], cwd=repository)
        return published
    except DiffError as exc:
        _say("the published commit is not behind this push (%s)" % exc)
        return ""


def earlier_heads(out, scope, args, number):
    """(out, scope) narrowed by this PR's earlier heads: Layer C, then Layer B; a panel job B skips names its run in `size_from`."""
    base = merge_parent(args.head)
    if base is None:
        _say("HEAD is not GitHub's merge of %s, so no earlier head is reused" % args.head[:10])
        return out, scope
    api = functools.lru_cache(maxsize=None)(gh_api)   # both layers read the same run list
    found = since_green(base, args.head, number, api) if args.narrow_workflow else None
    try:
        if found:
            out, scope = narrow_since_green(dict(out), scope, found[0], base, args.head)
            _say("%s; narrowed: %s" % (scope["reason"], " ".join("%s=%s" % (job, out["run_" + job]) for job in JOBS)))
    except DiffError as error:
        _say("no narrowing from %s (%s): the whole diff decides" % (found[0][:10], error))
    need = [job for job in JOBS if out["run_" + job]]
    for job, (sha, run_id) in (incremental(need, base, args.head, number, api) if need else {}).items():
        out["run_" + job] = False
        _say("%s passed on %s and nothing it reads changed since" % (job, sha[:10]))
        if job == "panel":
            out[SIZE_FROM], out[SIZE_FROM + "_sha"] = str(run_id), sha
    return out, scope


def _classify_range(args):
    try:
        out, scope = classify_diff(args.base, args.head, narrow_workflow=args.narrow_workflow)
    except DiffError as exc:
        _say(str(exc))
        _say("could not compute a clean diff between %s and %s - failing closed, every job runs"
             % (args.base, args.head))
        return dict.fromkeys(OUTPUTS, True), ci_classes.full("the diff could not be computed"), 2
    _say("%s; %s" % (scope["class"], " ".join("%s=%s" % (job, out["run_" + job]) for job in JOBS)))
    if os.environ.get("GITHUB_EVENT_NAME") == "pull_request":
        try:
            out = one_target(out, build_paths(args.base, args.head))
        except DiffError as exc:
            _say("every chip leg builds: %s" % exc)
    pr = os.environ.get("CI_PR_NUMBER", "")
    if pr.isdigit() and os.environ.get("CI_PR_BRANCH"):
        out, scope = earlier_heads(out, scope, args, int(pr))
    out[WEB_FLAG] = out[WEB_FLAG] and out["run_os_e2e"]
    out[KERNELS_FLAG] = out[KERNELS_FLAG] and out["run_panel"]
    out[COSTS_FLAG] = out[COSTS_FLAG] and out[KERNELS_FLAG]
    return out, scope, 0


def dispatch_narrows(base, head, api, checkout=None):
    """True when a dispatch may narrow to base..head: base is on main and under head, and no pull request run built head.
    A dispatch's checks post under a PR run's required names on the same head, so a narrowed one could turn them green."""
    try:
        _run(["merge-base", "--is-ancestor", base, MAIN_BRANCH], cwd=checkout)
        _run(["merge-base", "--is-ancestor", base, head], cwd=checkout)
        runs = api("repos/%s/actions/runs?event=pull_request&head_sha=%s&per_page=1" % (os.environ["GITHUB_REPOSITORY"], head))
        return runs["total_count"] == 0
    except Exception as error:  # noqa: BLE001 - any failure runs everything
        _say("a dispatch that cannot rule out a pull request runs everything (%s: %s)" % (type(error).__name__, error))
        return False


def dispatch_refusal(args):
    """The `--full` reason of a dispatch that may not narrow (dispatch_narrows), else None."""
    if args.dispatch and not (args.base and dispatch_narrows(args.base, args.head, gh_api)):
        return "workflow_dispatch run: no base on main, or a pull request built this head: every check, every example"
    return None


def cmd_classify(args):
    published = ""
    args.full = args.full or dispatch_refusal(args)
    if args.published_sha and args.base and not args.full:
        # A main push whose queued predecessors were cancelled or red brings only its own commits, so its diff reaches back to what published. @req CI-60
        published = published_sha(args.base, args.published_sha)
        args.base, args.full = published, None if published else "the published commit is not behind this push: every check, every example"
    if args.full:
        out, sc, code = dict.fromkeys(OUTPUTS, True), ci_classes.full(args.full), 0
    else:
        out, sc, code = _classify_range(args)
    named = ci_classes.outputs(sc)
    print("\n".join("%s=%s" % (k, named[k]) for k in CLASS_OUTPUTS if k in named))
    print("\n".join("%s=%s" % (k, str(out[k]).lower()) for k in OUTPUTS))
    # CI-60: an image counts as unchanged only against a publish this push was diffed from; otherwise it builds when its job runs.
    print("\n".join("%s=%s" % (flag, str(out["run_" + job] and (out.get(flag, True) or not published)).lower())
                     for flag, job in IMAGE_FLAGS.items()))
    # A push diffed from the sha the page published: its pages job may reuse that publish's inputs for what it skipped.
    print("published=%s" % (published if code == 0 else ""))
    # A panel job Layer B skipped: the size report carries that run's figures for this head.
    print("%s=%s\n%s_sha=%s" % (SIZE_FROM, out.get(SIZE_FROM, ""), SIZE_FROM, out.get(SIZE_FROM + "_sha", "")))
    return code


# ------------------------------------------------------------ check


def _unlisted(job, path):
    c = consumers(path)
    return c is not None and job not in c


def check_reads(reach):
    """Violations: (job, path, why) where TABLE says `path` is read by other
    jobs only. `reach` is {job: {path: why}}; unknown paths are fine (they
    start every job)."""
    return [(job, path, why) for job, files in sorted(reach.items())
            for path, why in sorted(files.items()) if _unlisted(job, path)]


PANEL_IMAGE_READS = "tools/panel-image-reads.json"   # what the shipped image's build read: ninja's inputs and every Python open
# Programs the image steps run that read and write nothing into an image: what they read is no input, PANEL_IMAGE aside.
# A reader's paths are a prefix ("" for all); ninja, the compile, is never excused.
READ_NOT_INPUT = {
    "tools/shipcheck.py": ("", "UI-118's refusal reads every C source; it can stop a build and writes nothing into one"),
    "tools/mksite.py": ("", "`--inspect` reads the built image back"),
    "tools/jobs.py": ("", "the build's job count"),
    "tools/ci_trace.py": ("", "the tracer that runs the steps"),
    "tools/firmware_headers.py": ("panel/test/", "boardgen's HW-181 refusal scans the tests for board-named code"),
}
# A sitecustomize.py that logs `reader<TAB>path` for each file a Python process opens, the Python half of `image-reads`.
AUDIT_HOOK = """import os, sys
log, seen = os.environ.get("IMAGE_READS_LOG"), set()
reader = sys.argv[0] if sys.argv and sys.argv[0] else "-"
def hook(event, arguments):
    if event == "open" and isinstance(arguments[0], (str, bytes, os.PathLike)):
        path = os.path.abspath(os.fsdecode(arguments[0]))
        if path not in seen and path != log and not path.startswith(sys.base_prefix):
            seen.add(path)
            with open(log, "a") as out:
                out.write(os.path.abspath(reader) + "\\t" + path + "\\n")
if log:
    sys.addaudithook(hook)
"""


def image_reads(root=None):
    """{tracked file: [the programs that read it]} from PANEL_IMAGE_READS; None when it cannot be read."""
    try:
        return json.loads((Path(root or Path(__file__).resolve().parent.parent) / PANEL_IMAGE_READS).read_text())["reads"]
    except (OSError, ValueError, KeyError, TypeError):
        return None


def excused(path, reader):
    prefix = READ_NOT_INPUT.get(reader, (None,))[0]
    return prefix is not None and path.startswith(prefix)


def check_image_reads(reads):
    """Problems: a file the shipped image's build read, other than as READ_NOT_INPUT allows, that PANEL_IMAGE calls check-only (CI-60)."""
    if not reads:
        return ["%s holds no reads: whether PANEL_IMAGE's check-only paths reach an image is unchecked" % PANEL_IMAGE_READS]
    return ["the shipped image's build (%s) read %s, which PANEL_IMAGE calls check-only: a push changing it alone would publish a stale image"
            % (", ".join(readers), path) for path, readers in sorted(reads.items())
            if not panel_image_path(path) and not all(excused(path, reader) for reader in readers)]


def ninja_inputs(builds):
    """Absolute paths of every input ninja records for each build.ninja under `builds`: depfile deps and `all`'s inputs."""
    found = set()
    for build in (Path(directory).resolve() for directory in builds):
        for tree in sorted(path.parent for path in build.rglob("build.ninja")):
            for tool in (["-t", "deps"], ["-t", "inputs", "all"]):
                listed = subprocess.run(["ninja", "-C", str(tree), *tool], capture_output=True, text=True, check=True).stdout
                found |= {os.path.normpath(os.path.join(tree, line.strip())) for line in listed.splitlines()
                          if line.strip() and (line.startswith("    ") or tool[1] == "inputs")}
    return found


def image_reads_text(how, reads):
    """PANEL_IMAGE_READS as JSON with one read a line, so a new trace diffs by path."""
    lines = ",\n".join("%s: %s" % (json.dumps(path), json.dumps(readers)) for path, readers in reads.items())
    return '{"how": %s,\n"reads": {\n%s\n}}\n' % (json.dumps(how), lines)


def write_image_reads(args):
    """`hook DIR` writes the audit sitecustomize.py; `write` turns its log and the build trees into PANEL_IMAGE_READS."""
    if args.action == "hook":
        Path(args.paths[0]).mkdir(parents=True, exist_ok=True)
        Path(args.paths[0], "sitecustomize.py").write_text(AUDIT_HOOK)
        return 0
    root = Path.cwd().resolve()
    logged = [line.split("\t", 1) for line in Path(args.paths[0]).read_text().splitlines() if "\t" in line]
    if not logged:
        print("ci_changes image-reads: the Python log is empty: the hook did not run")
        return 1
    tracked = set(_run(["ls-files", "--recurse-submodules"]).splitlines())
    reads = {}
    for reader, path in logged + [("ninja", path) for path in ninja_inputs(args.paths[1:])]:
        relative, by = os.path.relpath(path, root), os.path.relpath(reader, root) if reader.startswith(str(root)) else reader
        if relative in tracked:
            reads.setdefault(relative, set()).add(by)
    reads = {path: sorted(readers) for path, readers in sorted(reads.items())}
    how = ("rm -rf panel/sets/*; python3 tools/ci_changes.py image-reads hook HOOK; IMAGE_READS_LOG=LOG PYTHONPATH=HOOK "
           "python3 tools/ci_trace.py run panel OUT --env IMAGES=esp32s3 --env PARK=panel --env SETS=esp32s3 --only 'Compose the shipped set' "
           "--only 'The two images'; python3 tools/ci_changes.py image-reads write LOG panel/sets   (in a lab with ESP-IDF)")
    Path(PANEL_IMAGE_READS).write_text(image_reads_text(how, reads))
    problems = check_image_reads(reads)
    print("\n".join(problems + ["ci_changes image-reads: %d tracked files; %d problem(s)" % (len(reads), len(problems))]))
    return 1 if problems else 0


def _wiring_changes(changes):
    bucket = "\n".join(str(s.get("run", "")) for s in changes.get("steps", []))
    out = []
    loop = re.search(r"for k in (.*?); do", bucket, re.S)
    defaults = set((loop.group(1) if loop else "").replace("\\\n", " ").split())
    for output in OUTPUTS + CLASS_OUTPUTS + tuple(IMAGE_FLAGS):
        if output not in changes.get("outputs", {}):
            out.append("job `changes` exports no %s" % output)
        if output not in ("class", "reason") and output not in defaults:
            out.append("the bucket step writes no fail-closed default for %s" % output)
    return out


def _wiring_groups(jobs):
    """Every step of `logic` and `validate` names the check group that decides it."""
    own = {"logic": ci_classes.LOGIC + ("logic",), "validate": ci_classes.VALIDATE + ("validate",)}
    out = []
    for job, names in own.items():
        for step in (member for top in (jobs.get(job) or {}).get("steps", []) for member in top.get("parallel", [top])):
            flags = re.findall(r"needs\.changes\.outputs\.g_(\w+) != 'false'", str(step.get("if", "")))
            label = "%s: %s" % (job, step.get("name") or step.get("uses") or str(step.get("run", ""))[:40])
            if len(flags) != 1:
                out.append("%s names no check group in its `if:` (one of %s, as `needs.changes.outputs.g_<group> != 'false'`)"
                           % (label, ", ".join(names[:-1])))
            elif flags[0] not in names:
                out.append("%s names g_%s, which is not a %s group" % (label, flags[0], job))
    return out


def _wiring_job(gated, job, who):
    out = []
    flags = set(re.findall(r"needs\.changes\.outputs\.(run_\w+)", json.dumps(job)))
    # The esp32s3 leg awaits panel-kernels whenever that runs, so the panel job reads its flag too (CI-23).
    want = {OWN_FLAGS.get(who, "run_" + gated)} | ({KERNELS_FLAG, COSTS_FLAG} if who == JOB_ID["panel"] else set())
    if flags != want:
        out.append("%s reads %s, expected only %s" % (who, sorted(flags) or "no flag", sorted(want)))
    if "changes" not in (job.get("needs") or []):
        out.append("%s does not `need` changes" % who)
    names = (KERNELS_NAME,) if who == KERNELS_JOB else (MATRIX_NAMES[gated],) if who == JOB_ID[gated] and gated in MATRIX_NAMES else (*JOB_NAMES[gated], SHARD_NAME)
    if job.get("name", "") not in names:
        out.append("%s is now named %r: update JOB_NAMES or MATRIX_NAMES" % (who, job.get("name", "")))
    checkouts = [s for s in job["steps"] if str(s.get("uses", "")).startswith("actions/checkout")]
    if not checkouts or "steps.gate.outputs.run == 'true'" not in str(checkouts[0].get("if", "")):
        out.append("%s: its checkout step must be gated on the CI-9 gate (Layer B reads it as 'real work')" % who)
    return out


def check_wiring(jobs):
    """Problems in how build.yml uses the flags TABLE feeds."""
    out = _wiring_changes(jobs.get("changes", {})) + _wiring_groups(jobs)
    for j in JOBS:
        for job_id in job_ids(j):
            job = jobs.get(job_id)
            out += ["build.yml has no job %s" % job_id] if job is None else _wiring_job(j, job, job_id)
    return out


# @req CI-12 - a pull request builds armeabi-v7a only when it touches a path this list names; only that ABI compiles a 32-bit ARM branch.
BOTH_ABIS = ".github/android-both-abis.txt"
ARM_BRANCH = re.compile(r"\b__(?:arm__|ARM_ARCH\b|thumb__)")


def listed_paths(path, root="."):
    """The paths a tools/ci_when.py --reads FILE names: one a line, `#` starts a comment."""
    lines = (Path(root) / path).read_text().splitlines()
    return [line.partition("#")[0].strip() for line in lines if line.partition("#")[0].strip()]


def arm_branches_unlisted(sources, listed):
    """The (path, text) sources with a 32-bit ARM branch that no prefix in `listed` names (ci_when's prefix rule)."""
    return sorted(path for path, text in sources if ARM_BRANCH.search(text) and not path.startswith(tuple(listed)))


def check_both_abis(root=None):
    """Problems: a tracked C file with a 32-bit ARM branch that BOTH_ABIS lacks, so an arm64-only pull request never compiles it."""
    root = root or Path(__file__).resolve().parent.parent
    searched = subprocess.run(["git", "grep", "-lE", r"__(arm__|ARM_ARCH|thumb__)", "--", "*.c", "*.h", "*.inc", "*.S", "*.cpp"],
                          cwd=root, capture_output=True, text=True)
    if searched.returncode > 1:
        return ["git grep for 32-bit ARM branches failed: " + searched.stderr.strip()]
    found = searched.stdout
    sources = [(path, (Path(root) / path).read_text(errors="replace")) for path in found.split()]
    return ["%s has a 32-bit ARM branch that %s does not name, so a pull request's arm64-only APK never compiles it" % (path, BOTH_ABIS)
            for path in arm_branches_unlisted(sources, listed_paths(BOTH_ABIS, root))]


KERNEL_PARTS, COSTS_FLAG = ("frames", "costs"), "run_kernel_costs"
CHIP_ONLY = {"build_p4": ("*esp32p4*",), "build_esp32c3_4mb": ("*esp32c3*",),
             "build_esp32s3_4mb": ("*esp32s3-4mb*", "*esp32s3-quad*"),
             "build_esp32_4mb": ("*esp32-4mb*", "*sdkconfig.defaults.esp32")}


def one_target(out, paths):
    """`out` with each chip leg's flag kept only when a path names that chip (a P4 board file counts for the P4): a pull request's
    builds. The shared code every leg links is built once, on esp32s3; the merge queue builds the rest before main takes it."""
    def names(flag):
        return any(fnmatch.fnmatchcase(path, pattern) for path in paths for pattern in CHIP_ONLY[flag]) or (
            flag == "build_p4" and any(board_states(path, chip=DSI_CHIP) for path in paths))
    return {**out, **{flag: out[flag] and names(flag) for flag in CHIP_ONLY}}


def legs(flags, event):
    """(probe matrix, panel matrix, the panel sets left out) for this run. Off a pull request every leg; on one the
    required legs and each other leg whose gate can run. Errs towards a leg: one too many only costs a gate-only pod."""
    def on(flag):
        return flags.get(flag, "true") != "false"
    if event != "pull_request":
        return {"target": list(PROBE_TARGETS)}, {"include": list(PANEL_LEGS)}, ""
    probe = [target for target in PROBE_TARGETS if target in PROBE_REQUIRED
             or on("run_probe") and target in PROBE_CHIP_FLAG and on(PROBE_CHIP_FLAG[target])]
    panel = [leg for leg in PANEL_LEGS if leg["images"] in PANEL_REQUIRED
             or on("run_panel") and any(on(flag) for name, flag in LEG_FLAGS.items() if name in leg["sets"])]
    absent = " ".join(leg["sets"] for leg in PANEL_LEGS if leg not in panel)
    return {"target": probe}, {"include": panel}, absent


def print_legs(_args):
    """The bucket step's key=value lines on stdin -> probe_matrix, panel_matrix, panel_absent and kernel_matrix for $GITHUB_OUTPUT."""
    flags = dict(line.split("=", 1) for line in sys.stdin.read().splitlines() if "=" in line)
    event = os.environ.get("GITHUB_EVENT_NAME", "")
    probe, panel, absent = legs(flags, event)
    kernels = {"part": [part for part in KERNEL_PARTS if part != "costs" or event != "pull_request" or flags.get(COSTS_FLAG, "true") != "false"]}
    print("probe_matrix=%s\npanel_matrix=%s\npanel_absent=%s\nkernel_matrix=%s" % (json.dumps(probe), json.dumps(panel), absent, json.dumps(kernels)))
    return 0


def gate_says(expression, flags, event, leg):
    """A CI-9 gate's `run=${{ ... }}` expression evaluated as GitHub would, for `flags`, `event` and a matrix `leg`."""
    python = re.sub(r"needs\.changes\.outputs\.(\w+)", lambda match: repr(flags.get(match.group(1), "true")), expression)
    python = re.sub(r"matrix\.(\w+)", lambda match: repr(leg[match.group(1)]), python.replace("github.event_name", repr(event)))
    python = re.sub(r"contains\(([^,()]+),\s*([^()]+?)\)", r"(\2 in \1)", python).replace("&&", " and ").replace("||", " or ")
    return eval(python, {"__builtins__": {}})   # noqa: S307 - our own workflow's expression, every name replaced above


def _every_leg(job_id):
    return [{"target": target} for target in PROBE_TARGETS] if job_id == "probe" else list(PANEL_LEGS)


def _leg_left_out(job_id, expression, legs_of):
    """The first (leg, flags) whose gate `expression` runs on a pull request but legs_of leaves out of the matrix, or None."""
    for values in itertools.product(("true", "false"), repeat=2 + len(LEG_FLAGS)):
        flags = dict(zip(("run_probe", "run_panel", *LEG_FLAGS.values()), values))
        probe, panel, _absent = legs_of(flags, "pull_request")
        present = [{"target": target} for target in probe["target"]] if job_id == "probe" else panel["include"]
        for leg in _every_leg(job_id):
            if leg not in present and gate_says(expression, flags, "pull_request", leg):
                return leg, flags
    return None


def check_legs(jobs, legs_of=legs):
    """Problems: a fallback matrix that is not every leg, or a leg whose gate would run left out of a pull request's matrix."""
    out = []
    for job_id, key in (("probe", "target"), ("panel", "include")):
        job = jobs.get(job_id) or {}
        every = list(PROBE_TARGETS) if job_id == "probe" else list(PANEL_LEGS)
        fallback = re.search(r"\|\|\s*'(\{.*\})'\s*\)", str((job.get("strategy") or {}).get("matrix", "")))
        if not fallback or json.loads(fallback.group(1)) != {key: every}:
            out.append("%s: its matrix must be fromJSON(needs.changes.outputs.%s_matrix || '<every leg>') with every leg "
                       "of ci_changes.py" % (job_id, job_id))
        gate = next((step for step in job.get("steps", []) if step.get("id") == "gate"), {})
        found = re.search(r"run=\$\{\{(.*?)\}\}", str(gate.get("run", "")))
        left_out = _leg_left_out(job_id, found.group(1), legs_of) if found else ("no CI-9 gate expression", {})
        if left_out:
            out.append("%s: leg %s would run with %s but the pull request matrix leaves it out" % (job_id, *left_out))
    return out


def run_check(_args):
    import ci_reads
    repo = ci_reads.Repo()
    jobs = ci_reads.load_jobs(repo)
    problems = check_wiring(jobs) + check_both_abis(repo.root) + check_legs(jobs)
    reach = {gated: {path: why for job_id in job_ids(gated) for path, why in ci_reads.reach(repo, jobs[job_id], job_id).items()}
             for gated in JOBS}
    for job, path, why in check_reads(reach):
        problems.append("%s reads %s (%s) but TABLE gives it to %s" % (
            JOB_ID[job], path, why, sorted(consumers(path)) or "no gated job"))
    problems += check_image_reads(image_reads())
    if problems:
        print("\n".join("FAIL " + p for p in problems))
        print("\nci_changes check: %d problem(s). Add the job to the path's TABLE rule, or "
              "fix the workflow wiring." % len(problems))
        return 1
    print("ci_changes check: ok (%s)" % ", ".join("%s reads %d paths" % (JOB_ID[j], len(reach[j])) for j in JOBS))
    return 0


# ------------------------------------------------------------ selftest


def _git(repo, *args):
    return _run(list(args), cwd=repo)


def _head(repo):
    return _git(repo, "rev-parse", "HEAD").strip()


def _git_commit(repo, message):
    _git(repo, "-c", "user.email=t@t", "-c", "user.name=t", "commit", "-q", "-m", message)
    return _head(repo)


def _commit(repo, files, message, on=None):
    """One commit adding `files`, a sibling of `on` (default HEAD), so each
    scenario's diff holds only its own files."""
    if on is not None:
        _git(repo, "checkout", "-q", on)
    for module in ("lumilang-tools", ci_trace.ENGINE_PIN):
        (repo / module).mkdir(exist_ok=True)  # the gitlink's empty directory, or `add -A` stages its removal
    for rel, content in files.items():
        p = repo / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content)
    _git(repo, "add", "-A")
    return _git_commit(repo, message)


def _want(run=(), uploads_=()):
    return {**{"run_" + job: job in run for job in JOBS}, **{key: key in uploads_ for key in OUTPUTS[len(JOBS):]},
            WEB_FLAG: "os_e2e" in run, KERNELS_FLAG: "panel" in run, COSTS_FLAG: "panel" in run}


_FW = ("panel", "os_e2e", "lvglcmp")
_FW_UP = ("upload_firmware",)
_FW_WANT = _want(_FW, _FW_UP)
_BUCKET_SCENARIOS = [
    ("probe/ starts only probe",
     {"probe/main/logic.c": "int x = 1;\n"}, _want(("probe",), ("upload_probe",))),
    ("panel/, lumilang/ and plugin/ start the four firmware jobs, not probe",
     {"panel/main/new.c": "c\n", "lumilang/new.py": "c\n", "plugin/plugins/sonos-remote/x.c": "c\n"},
     _FW_WANT),
    ("android/ starts nothing: the app builds in lumilang-android",
     {"android/mkapk.py": "# e\n"}, _want()),
    ("the lvglcmp baseline starts only the two jobs that read it",
     {"panel/test/lvglcmp/baseline.json": "{}\n"},
     _want(("lvglcmp", "os_e2e"), _FW_UP)),
    ("a logic-only baseline starts nothing",
     {"tools/copy-baseline.txt": "0\t1\n", "tools/comment-baseline.json": "{}\n"}, _want()),
    ("a script only logic runs starts nothing", {"tools/reqtrace.py": "# e\n"}, _want()),
    ("a tool the panel build calls starts the firmware jobs",
     {"tools/lumilanggen.py": "# e\n"}, _want(_FW)),
    ("idfcheck starts probe and panel", {"tools/idfcheck.py": "# e\n"}, _want(("probe", "panel"))),
    ("the toolchain record starts probe and panel, which hold their image to it",
     {"tools/idf-image.yml": "a: 2\n"}, _want(("probe", "panel"), ("build_p4", "build_esp32c3_4mb", "build_esp32s3_4mb", "build_esp32_4mb"))),
    ("the Android launcher document starts lvglcmp and os-e2e, no image",
     {"android/app/assets/launcher.lumi.json": "{}\n"}, _want(("lvglcmp", "os_e2e"))),
    ("docs/ starts only os-e2e", {"docs/src/a.jsx": "x\n"}, _want(("os_e2e",))),
    ("build.yml starts every job", {".github/workflows/build.yml": "# e\n"}, _want(JOBS)),
    ("the classifier itself starts every job", {"tools/ci_changes.py": "# e\n"}, _want(JOBS)),
    ("a new top-level path fails closed", {"brandnew/x.txt": "x\n"}, _want(JOBS)),
    ("a new root file fails closed", {".gitattributes": "x\n"}, _want(JOBS)),
    ("an unknown path beside a known one still starts every job",
     {"docs/src/a.jsx": "x\n", "zzz/q": "x\n"}, _want(JOBS)),
    ("prose alone starts nothing",
     {"requirements/X-1.md": "x\n", ".claude/skills/a/SKILL.md": "x\n", "README.md": "e\n"}, _want()),
    ("a CLAUDE.md inside a build tree starts nothing", {"probe/CLAUDE.md": "e\n", "lumilang/CLAUDE.md": "e\n"}, _want()),
    ("a .md inside a build tree keeps its jobs", {"lumilang/TOUCH.md": "e\n"},
     _FW_WANT),
    ("requirements.yml with no costs: change starts nothing",
     {"requirements.yml": "  - id: PLG-14\n    title: edited\n    costs: {a: 1,\n      b: 2}\n"}, _want()),
    ("requirements.yml with a costs: change starts the firmware jobs",
     {"requirements.yml": "  - id: PLG-14\n    title: t\n    costs: {a: 1,\n      b: 3}\n"}, _want(_FW)),
]


def _selftest_buckets(tmp, base, check):
    for label, files, expect in _BUCKET_SCENARIOS:
        head = _commit(tmp, files, label, on=base)
        check(label, buckets_for(build_paths(base, head, cwd=tmp)) == expect)
    check("no diff starts nothing", buckets_for(diff_paths(base, base, cwd=tmp)) == _want())
    _git(tmp, "checkout", "-q", base)
    (tmp / "tools").mkdir(exist_ok=True)
    _git(tmp, "mv", "lumilang/lib/moved.py", "tools/moved.py")
    head = _git_commit(tmp, "move out of panel")
    check("a file moved out of panel/ still starts the panel's jobs",
          buckets_for(build_paths(base, head, cwd=tmp)) == _FW_WANT)


def _classify_cli(cwd, base, head):
    cmd = [sys.executable, str(Path(__file__).resolve()), "classify", base, head]
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)


def _selftest_published_base(tmp, base, check):
    a = _commit(tmp, {"panel/main/a.c": "a\n"}, "firmware a", on=base)
    b = _commit(tmp, {"tools/t.py": "t\n"}, "tooling b")
    check("the last published sha widens a push's base", published_sha(a, base, tmp) == base)
    check("a published sha that is not an ancestor of the base is no base, nor is none or a malformed one",
          published_sha(base, a, tmp) == published_sha(a, "", tmp) == published_sha(a, "nowhere", tmp) == "")
    _git(tmp, "checkout", "-q", b)
    r = subprocess.run([sys.executable, str(Path(__file__).resolve()), "classify", a, b, "--published-sha", base],
                       cwd=tmp, capture_output=True, text=True)
    check("a tooling push after an unpublished firmware push runs the firmware builds",
          r.returncode == 0 and "class=firmware" in r.stdout and "run_panel=true" in r.stdout and "run_os_e2e=true" in r.stdout)
    check("and names the published sha it was diffed from", "published=%s\n" % base in r.stdout)
    r = subprocess.run([sys.executable, str(Path(__file__).resolve()), "classify", a, b, "--published-sha", b], cwd=tmp, capture_output=True, text=True)
    check("CI-60: an older push run again after a newer one published runs everything, its own commits prove nothing about those before it",
          r.returncode == 0 and "false" not in r.stdout and "published=\n" in r.stdout)
    r = subprocess.run([sys.executable, str(Path(__file__).resolve()), "classify", a, b], cwd=tmp, capture_output=True, text=True)
    check("without the published base the same push is tooling and runs no OS job, and names no published sha",
          r.returncode == 0 and "class=tooling" in r.stdout and "run_os_e2e=false" in r.stdout and "published=\n" in r.stdout)


def _selftest_fails_closed(tmp, base, check):
    raised = False
    try:
        diff_paths(base, "0" * 40, cwd=tmp)
    except DiffError:
        raised = True
    check("a nonexistent ref raises DiffError rather than guessing", raised)
    r = _classify_cli(tmp, base, "0" * 40)
    out = dict(line.split("=", 1) for line in r.stdout.splitlines() if "=" in line)
    check("the CLI on a bad ref exits 2 and prints every value true",
          r.returncode == 2 and out["class"] == "full" and all(out[k] == "true" for k in OUTPUTS))


def fake_job(name, conclusion="success", checkout="success"):
    return {"name": name, "conclusion": conclusion,
            "steps": [{"name": "Set up job", "conclusion": "success"},
                      {"name": "Run actions/checkout@v4", "conclusion": checkout}]}


def _stamp(seconds):
    return datetime.datetime.fromtimestamp(seconds, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _selftest_incremental(tmp, base, check):
    """Layer B against a fake API and the throwaway repository."""
    c1 = _commit(tmp, {"panel/main/a.c": "1\n"}, "c1", on=base)
    c2 = _commit(tmp, {"tools/copy-baseline.txt": "0\t1\n"}, "c2")
    c3 = _commit(tmp, {"probe/main/b.c": "1\n"}, "c3")
    m1 = _commit(tmp, {"README.md": "main moved\n"}, "m1", on=base)
    m2 = _commit(tmp, {"probe/main/z.c": "1\n"}, "m2", on=base)
    _git(tmp, "checkout", "-q", c2)
    _git(tmp, "-c", "user.email=t@t", "-c", "user.name=t", "merge", "-q", "--no-edit", m1)
    c6 = _head(tmp)
    os.environ.update(CI_PR_BRANCH="b", GITHUB_REPOSITORY="o/r")
    landed = int(time.time()) - 3600   # base landed an hour ago; each run was created ten minutes later
    on_base = [(base, landed, GITHUB_COMMITTER)]

    def moved(sha, after=1200, committer=GITHUB_COMMITTER):
        return [(sha, landed + after, committer)] + on_base

    def fake(runs, jobs):
        def api(path):
            if "/runs?" in path:
                return {"workflow_runs": runs}
            return {"jobs": jobs[int(path.split("/runs/")[1].split("/")[0])]}
        return api

    def run(run_id, sha, api_base=base, status="completed", at=landed + 600):
        return {"id": run_id, "head_sha": sha, "status": status, "created_at": _stamp(at),
                "pull_requests": [{"number": 7, "base": {"sha": api_base}}]}

    good = {1: [fake_job(n) for j in JOBS for n in JOB_NAMES[j]]}
    need = list(JOBS)

    def skipped(current, head, runs, jobs=good, number=7, history=on_base):
        return incremental(need, current, head, number, fake(runs, jobs), tmp, history)
    got = skipped(base, c2, [run(1, c1)])
    check("a baseline-only push skips every job that passed before", set(got) == set(JOBS))
    check("...and names the run the panel passed in, whose figures the size report carries", got["panel"] == (c1, 1))
    check("a push touching probe/ still starts probe, skips the rest",
          set(skipped(base, c3, [run(1, c1)])) == set(JOBS) - {"probe"})
    check("a base that moved over prose only still skips, the panel aside: a carry names the base its figures were built on",
          set(skipped(m1, c2, [run(1, c1)], history=moved(m1))) == set(JOBS) - {"panel"})
    check("a base that moved over probe/ starts probe and the panel, skips the rest",
          set(skipped(m2, c2, [run(1, c1)], history=moved(m2))) == set(JOBS) - {"probe", "panel"})
    check("a run the API names on this base, created before the base landed, is diffed from the base main held then",
          "probe" not in skipped(m2, c2, [run(1, c1, api_base=m2)], history=moved(m2)))
    check("a run created within 120 s of a main landing reuses nothing",
          skipped(m1, c2, [run(1, c1)], history=moved(m1, after=660)) == {})
    check("a main commit GitHub did not commit leaves the base unprovable",
          skipped(m1, c2, [run(1, c1)], history=moved(m1, committer="t@t")) == {})
    check("main commit times out of order leave the base unprovable",
          skipped(m1, c2, [run(1, c1)], history=[(m1, landed + 1200, GITHUB_COMMITTER), (base, landed + 1300, GITHUB_COMMITTER)]) == {})
    old = int(time.time()) - PANEL_REUSE_SECONDS - 600
    check("a panel pass older than its sizes-* artifacts' keep builds the panel again, the rest skip",
          set(skipped(base, c2, [run(1, c1, at=old)], history=[(base, old - 600, GITHUB_COMMITTER)])) == set(JOBS) - {"panel"})
    check("a merge of the base into the branch moves the fork point: run everything",
          skipped(m1, c6, [run(1, c1)], history=moved(m1)) == {})
    check("a run of no pull request is not used", skipped(base, c2, [{**run(1, c1), "pull_requests": []}]) == {})
    check("a base main's history names that is not a commit runs everything",
          skipped(base, c2, [run(1, c1)], history=[("f" * 40, landed, GITHUB_COMMITTER)]) == {})
    check("another PR's run is not used", skipped(base, c2, [run(1, c1)], number=8) == {})
    check("a run still in progress is not used", skipped(base, c2, [run(1, c1, status="in_progress")]) == {})
    gated = {1: [fake_job(n, checkout="skipped") for j in JOBS for n in JOB_NAMES[j]]}
    check("a pass that skipped its real work is not a pass",
          set(skipped(base, c2, [run(1, c1)], gated)) == NONE)
    failed = {1: [fake_job(n, conclusion="failure") for j in JOBS for n in JOB_NAMES[j]]}
    check("a failed job is not a pass", skipped(base, c2, [run(1, c1)], failed) == {})
    half = {1: [fake_job("probe (esp32)")]}
    check("probe needs both matrix legs", "probe" not in skipped(base, c2, [run(1, c1)], half))

    def boom(_path):
        raise OSError("down")
    check("an API failure runs everything", incremental(need, base, c2, 7, boom, tmp, on_base) == {})
    check("an unknown ancestor runs everything", skipped(base, c2, [run(1, "0" * 40)]) == {})
    _git(tmp, "checkout", "-q", c6)
    check("HEAD, GitHub's merge of the head, names the base it was merged onto", merge_parent(m1, tmp) == c2)
    check("...and a HEAD that is not the merge of this head names none", merge_parent(c2, tmp) is None)
    _git(tmp, "checkout", "-q", c1)
    check("...nor does a HEAD with one parent", merge_parent(base, tmp) is None)
    with unittest.mock.patch.dict(os.environ, GIT_COMMITTER_EMAIL=GITHUB_COMMITTER, GIT_COMMITTER_DATE="@%d +0000" % landed):
        tip = _commit(tmp, {"README.md": "landed\n"}, "landed", on=base)
    _git(tmp, "update-ref", "refs/remotes/" + MAIN_BRANCH, tip)
    check("main's history reads each first-parent commit's landing time and committer",
          main_history(tmp)[0] == (tip, landed, GITHUB_COMMITTER))

    def pull_request_runs_of(count):
        return lambda _path: {"total_count": count}
    check("a dispatch from a base on main and under its head narrows when no pull request run built the head",
          dispatch_narrows(base, c2, pull_request_runs_of(0), tmp))
    check("...not when a pull request run built it", not dispatch_narrows(base, c2, pull_request_runs_of(1), tmp))
    check("...nor from a base off main", not dispatch_narrows(c1, c2, pull_request_runs_of(0), tmp))
    check("...nor from a base not under the head", not dispatch_narrows(tip, c2, pull_request_runs_of(0), tmp))
    check("...nor when the API fails", not dispatch_narrows(base, c2, boom, tmp))


# display-fleet#5372's and #5411's runs (created, the API's base) and main's landings around them; the bases the
# runs' size report logs name (merge parents) are 2ff7c9aa (48319739910), b4ab5710 (48438686096), 81c4b9ec (48535657594).
REPLAY_MAIN = [(sha, int(datetime.datetime.strptime(at, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=datetime.timezone.utc).timestamp()),
                GITHUB_COMMITTER) for sha, at in (
    ("31e5d0bc98", "2026-12-10T11:48:02Z"), ("654b06a1ec", "2026-12-10T11:35:49Z"), ("81c4b9ec36", "2026-12-10T10:56:02Z"),
    ("f9e93f3dbe", "2026-12-10T08:13:51Z"), ("73e1fa9bdd", "2026-12-10T07:54:55Z"), ("358a588cd7", "2026-12-10T00:55:13Z"),
    ("b4ab571094", "2026-12-10T00:00:37Z"), ("e1d4ba4dfd", "2026-12-09T23:11:32Z"), ("8fb31a26e7", "2026-12-09T22:50:03Z"),
    ("b6a227fa84", "2026-12-09T22:30:07Z"), ("b2ee53911a", "2026-12-09T14:13:49Z"), ("2ff7c9aae0", "2026-12-09T13:32:19Z"),
    ("bf5ebf6203", "2026-12-09T13:04:41Z"), ("3433439426", "2026-12-09T12:00:52Z"))]
REPLAY_RUNS = [   # (run id, created, the runs API's base, the base main's history proves)
    (48499808716, "2026-12-10T07:55:07Z", "73e1fa9bdd", None), (48319739910, "2026-12-09T14:05:51Z", "73e1fa9bdd", "2ff7c9aae0"),
    (48300030539, "2026-12-09T12:17:22Z", "73e1fa9bdd", "3433439426"), (48298333401, "2026-12-09T12:07:23Z", "73e1fa9bdd", "3433439426"),
    (48539804444, "2026-12-10T11:52:40Z", "81c4b9ec36", "31e5d0bc98"), (48536946437, "2026-12-10T11:35:37Z", "81c4b9ec36", None),
    (48535657594, "2026-12-10T11:28:03Z", "81c4b9ec36", "81c4b9ec36"), (48533194190, "2026-12-10T11:13:28Z", "81c4b9ec36", "81c4b9ec36"),
    (48438686096, "2026-12-10T00:19:30Z", "81c4b9ec36", "b4ab571094"), (48435524579, "2026-12-09T23:58:59Z", "81c4b9ec36", None),
    (48433949601, "2026-12-09T23:48:36Z", "81c4b9ec36", "e1d4ba4dfd"), (48423879245, "2026-12-09T22:47:11Z", "81c4b9ec36", "b6a227fa84")]


def _selftest_replay(check):
    bases = [run_base({"created_at": at}, REPLAY_MAIN) for _run_id, at, _api, _proven in REPLAY_RUNS]
    check("#5372's and #5411's runs get the base main held at their creation, none where a landing is within 120 s",
          bases == [proven for _run_id, _at, _api, proven in REPLAY_RUNS])
    check("...which differs from the runs API's base on 10 of their 12 runs",
          sum(base != api for base, (_run_id, _at, api, _proven) in zip(bases, REPLAY_RUNS)) == 10)
    workflow = (Path(__file__).resolve().parents[1] / WORKFLOW).read_text()
    days = re.search(r"name: sizes-\$\{\{ matrix\.park \}\}\n\s+path: .*\n\s+retention-days: (\d+)", workflow)
    check("the panel's sizes-* artifacts outlive the panel reuse by 6 h, so a carry finds them",
          bool(days) and int(days.group(1)) * 86400 - PANEL_REUSE_SECONDS >= 6 * 3600)


def _selftest_since_green(repository, base, check):
    """A re-push of docs, register or tests alone narrows from the previous green head; one case per path class."""
    green = _commit(repository, {"panel/main/a.c": "2\n", "probe/main/b.c": "2\n"}, "green", on=base)
    landed = int(time.time()) - 3600
    on_base = [(base, landed, GITHUB_COMMITTER)]

    def api_of(runs):
        return lambda path: {"workflow_runs": runs}

    def run(sha, conclusion="success", base_sha=base, number=7):
        return {"id": 9, "head_sha": sha, "status": "completed", "conclusion": conclusion, "created_at": _stamp(landed + 600),
                "pull_requests": [{"number": number, "base": {"sha": base_sha}}]}

    def narrowed(head, runs, history=on_base):
        return since_green(base, head, 7, api_of(runs), repository, history)
    cases = {"docs": ({".claude/notes.md": "x\n"}, set()), "register": ({"requirements/CI-1.md": "x\n"}, {"reg", "ids"}),
             "tests": ({"tools/test_layer.py": "x = 1\n"}, set(ci_classes.CLASS_GROUPS["tooling"]))}
    for kind, (files, groups) in cases.items():
        head = _commit(repository, files, kind, on=green)
        found = narrowed(head, [run(green)])
        whole, whole_scope = classify_diff(base, head, repository, narrow_workflow=True)
        out, scope = narrow_since_green(dict(whole), whole_scope, green, base, head, repository) if found else (whole, whole_scope)
        check("a re-push of %s alone narrows to its own checks and keeps the panel job as the whole diff decides it" % kind,
              found == (green, list(files)) and scope["groups"] == groups and not out["run_probe"]
              and whole["run_probe"] and out["run_panel"] == whole["run_panel"] and green[:10] in scope["reason"])
    code = _commit(repository, {"panel/main/a.c": "3\n"}, "code", on=green)
    check("a re-push that changes code narrows nothing", narrowed(code, [run(green)]) is None)
    workflow = _commit(repository, {WORKFLOW: _FLOW, "README.md": "x\n"}, "workflow", on=green)
    check("a re-push that edits build.yml narrows nothing", narrowed(workflow, [run(green)]) is None)
    docs = _commit(repository, {"lessons/a.md": "x\n"}, "docs", on=green)
    check("only a previous head whose whole run passed counts", narrowed(docs, [run(green, conclusion="failure")]) is None)
    check("...on the same base", narrowed(docs, [run(green)], history=[("e" * 40, landed, GITHUB_COMMITTER)]) is None)
    check("...proven: a run the API names on this base, created before the base landed, does not count",
          narrowed(docs, [run(green)], history=[(base, landed + 1200, GITHUB_COMMITTER), ("e" * 40, landed, GITHUB_COMMITTER)]) is None)
    check("...of the same pull request", narrowed(docs, [run(green, number=8)]) is None)
    check("...that is an ancestor of this head", narrowed(docs, [run(code)]) is None)

    def boom(_path):
        raise OSError("down")
    check("an API failure narrows nothing", since_green(base, docs, 7, boom, repository, on_base) is None)


def _pointer(tmp, sha, on, module="lumilang-tools"):
    _git(tmp, "checkout", "-q", on)
    _git(tmp, "update-index", "--cacheinfo", "160000,%s,%s" % (sha, module))
    return _git_commit(tmp, "bump " + module)


_NO_JOBS = {"run_" + j: False for j in JOBS}
_ALL_JOBS = {"run_" + j: True for j in JOBS}
_CLASS_SCENARIOS = [
    ("a document starts no job, runs its own checks and names itself",
     {"lumilang/examples/a/a.lumi.json": "{}\n"}, "document", _NO_JOBS, {"g_doc": True, "g_lint": False, "g_pack": False}),
    ("lumilang code starts the host jobs, not the firmware builds",
     {"lumilang/test_new.py": "c\n"}, "lumilang", {**_NO_JOBS, "run_os_e2e": True, "run_lvglcmp": True},
     {"g_schema": True, "g_sub": False}),
    ("a requirement starts no job and runs the register checks",
     {"requirements/X-1.md": "x\n"}, "register", _NO_JOBS, {"g_reg": True, "g_ids": True, "g_lint": False, "g_logic": False}),
    ("prose starts nothing, not even logic or validate",
     {"README.md": "e\n", "research/a.md": "x\n"}, "prose", _NO_JOBS, {"g_logic": False, "g_validate": False}),
    ("a firmware change keeps the build matrix", {"panel/main/new.c": "c\n"}, "firmware",
     _want(_FW) | {"run_probe": False}, {"g_lint": True, "g_pack": False}),
    ("build.yml runs everything", {".github/workflows/build.yml": "# e\n"}, "full", _ALL_JOBS,
     {"g_cidog": True, "g_sub": True}),
    ("a hook runs the tool checks and no lumilang check", {".githooks/pre-push": "# e\n"}, "tooling", _NO_JOBS,
     {"g_host": True, "g_doc": False}),
    ("a path no rule names runs everything", {"brandnew/x.txt": "x\n"}, "full", _ALL_JOBS, {"g_sub": True}),
]


def _selftest_classes(tmp, base, check):
    for label, files, cls, jobs, flags in _CLASS_SCENARIOS:
        head = _commit(tmp, files, label, on=base)
        out, sc = classify_diff(base, head, tmp)
        named = ci_classes.outputs(sc)
        check(label, sc["class"] == cls and all(out["run_" + j] == jobs["run_" + j] for j in JOBS)
              and all(named[k] == str(v).lower() for k, v in flags.items()))
    head = _commit(tmp, {"requirements.yml": "  - id: PLG-14\n    title: t\n    costs: {a: 1,\n      b: 3}\n"}, "costs", on=base)
    check("a costs: change is firmware", classify_diff(base, head, tmp)[1]["class"] == "firmware")
    head = _pointer(tmp, "b" * 40, base)
    out, sc = classify_diff(base, head, tmp)
    check("a lumilang-tools pointer starts the host renderer, lvglcmp and the firmware builds that read it, runs its pin check and its consumers",
          sc["class"] == "submodule" and all(out["run_" + job] == (job in ("os_e2e", "lvglcmp", "panel", "probe")) for job in JOBS)
          and {"sub", *ci_classes.POINTER_GROUPS["lumilang-tools"]} == sc["groups"])


def _selftest_panel_legs(check, ship, skipped):
    chips = [{**skipped, "name": name} for name in JOB_NAMES["panel"][1:]]
    check("Layer B: the esp32s3 leg's real work counts when the other chips' legs were skipped or left out, never when one failed",
          real_work([ship, *chips], "panel") and real_work([ship, *chips[-2:]], "panel") and not real_work([ship], "panel")
          and not real_work([ship, chips[-1]], "panel") and real_work([ship, {**skipped, "name": KERNELS_NAME, "conclusion": "skipped"}], "panel")
          and real_work([ship, chips[-2], {**chips[-1], "conclusion": "skipped"}], "panel")
          and not real_work([ship, {**chips[0], "conclusion": "failure"}], "panel")
          and not real_work([{**ship, "steps": []}, *chips], "panel") and not real_work(chips, "panel"))


def _selftest_web(repository, base, check):
    table = {"tools/os-e2e-reads.json": json.dumps({"wasm_path": ["tools/websim/", "lumilang/ports/wasm.c"]})}
    traced = _commit(repository, table, "a traced wasm path", on=base)

    def web(files, narrow=True, on=traced):
        out, _ = classify_diff(on, _commit(repository, files, "web", on=on), repository, narrow_workflow=narrow)
        return out["run_os_e2e"], out[WEB_FLAG]
    check("a pull request's lumilang C change runs the host shard and not the browser simulator",
          web({"lumilang/engine/lumilang.c": "int z;\n"}) == (True, False))
    check("a pull request touching a wasm_path prefix or file runs the browser simulator",
          web({"tools/websim/sim.js": "x\n"}) == (True, True) and web({"lumilang/ports/wasm.c": "x\n"}) == (True, True))
    check("a push runs the browser simulator whenever it runs os-e2e",
          web({"lumilang/engine/lumilang.c": "int z;\n"}, narrow=False) == (True, True))
    out, _ = classify_diff(traced, _pointer(repository, "c" * 40, traced), repository, narrow_workflow=True)
    check("a pull request's lumilang-tools pointer runs the host shard and not the browser simulator",
          (out["run_os_e2e"], out[WEB_FLAG]) == (True, False))
    out, _ = classify_diff(traced, _pointer(repository, "d" * 40, traced, ci_trace.ENGINE_PIN), repository, narrow_workflow=True)
    check("a pull request's engine pin runs the browser simulator's shard, which holds the frozen ceilings",
          (out["run_os_e2e"], out[WEB_FLAG]) == (True, True))
    check("a table without wasm_path fails closed: the browser simulator runs",
          web({"lumilang/engine/lumilang.c": "int z;\n"}, on=base) == (True, True))
    check("no os-e2e, no browser simulator", web({"tools/reqtrace.py": "# e\n"}) == (False, False))

    def kernels(files, narrow=True):
        out, _ = classify_diff(traced, _commit(repository, files, "kernels", on=traced), repository, narrow_workflow=narrow)
        return out["run_panel"], out[KERNELS_FLAG]
    check("a pull request's panel change that no kernel step reads builds the panel and skips panel-kernels; a push runs both",
          kernels({"panel/main/main.c": "int z;\n"}) == (True, False) and kernels({"panel/main/main.c": "int z;\n"}, narrow=False) == (True, True))
    check("a pull request's change to a path a kernel step reads runs panel-kernels",
          kernels({"panel/main/pixel_kernels/k.c": "int z;\n"}) == (True, True))
    scope = {"class": "lumilang"}
    check("its own build.yml job or a path TABLE does not know starts the shard",
          web_reach([], scope, {WEB_JOB}, ("x/",)) and web({"brandnew/x": "x\n"}) == (True, True)
          and not web_reach(["lumilang/engine/lumilang.c"], scope, {"os-e2e"}, ("x/",)))
    checkout = {"name": "Run actions/checkout@v4", "conclusion": "success"}
    host, skipped = ({"name": JOB_NAMES["os_e2e"][0], "conclusion": "success", "steps": [checkout]},
                     {"name": WEB_JOB_NAME, "conclusion": "success", "steps": []})
    check("Layer B: the host shard's real work counts when the browser simulator was skipped",
          real_work([host, skipped], "os_e2e") and not real_work([{**host, "steps": []}, skipped], "os_e2e"))
    _selftest_panel_legs(check, {**host, "name": JOB_NAMES["panel"][0]}, skipped)
    job = {"name": WEB_JOB_NAME, "needs": ["changes"], "steps": [
        {"uses": "actions/checkout@v4", "if": "steps.gate.outputs.run == 'true'"}, {"run": "${{ needs.changes.outputs.run_os_e2e }}"}]}
    kernels = {"name": KERNELS_NAME, "needs": ["changes"], "steps": [
        {"uses": "actions/checkout@v4", "if": "steps.gate.outputs.run == 'true'"}, {"run": "${{ needs.changes.outputs.run_panel }}"}]}
    check("panel-kernels reading run_panel, not its own flag, fails the wiring check",
          len(_wiring_job("panel", kernels, KERNELS_JOB)) == 1
          and not _wiring_job("panel", {**kernels, "steps": kernels["steps"][:1] + [{"run": "${{ needs.changes.outputs.%s }}" % KERNELS_FLAG}]}, KERNELS_JOB))
    check("the browser-simulator job reading run_os_e2e fails the wiring check",
          len(_wiring_job("os_e2e", job, WEB_JOB)) == 1
          and not _wiring_job("os_e2e", {**job, "steps": job["steps"][:1] + [{"run": "${{ needs.changes.outputs.%s }}" % WEB_FLAG}]}, WEB_JOB))


_FLOW = """on: {push: {}}
env: {A: "1"}
jobs:
  changes: {steps: [{run: "true"}]}
  logic:
    timeout-minutes: 4
    steps:
      - {uses: actions/checkout@v4, if: "needs.changes.outputs.g_logic != 'false'"}
      - {name: lint one, run: "true", if: "needs.changes.outputs.g_lint != 'false'"}
      - {name: host one, run: "true", if: "needs.changes.outputs.g_host != 'false'"}
      - parallel:
          - {name: host two, run: "true", if: "needs.changes.outputs.g_host != 'false'"}
          - {name: npm one, run: "true", if: "needs.changes.outputs.g_npm != 'false'"}
  os-e2e: {steps: [{name: o, run: "true"}]}
  panel: {steps: [{name: build, run: "true"}]}
  pages: {steps: [{name: p, run: "true"}]}
"""
_LINT = set(WORKFLOW_LINT)
_WORKFLOW_SCENARIOS = [
    ("an edited logic step runs its group and the workflow's checks, no gated job",
     _FLOW.replace("host one, run: \"true\"", "host one, run: \"false\""), "workflow", set(), _LINT | {"host"}),
    ("an edited os-e2e step starts os-e2e alone", _FLOW.replace("name: o, run", "name: o2, run"), "workflow",
     {"os_e2e"}, _LINT),
    ("an edited panel job starts the firmware build", _FLOW.replace("name: build,", "name: build2,"), "workflow", {"panel"}, _LINT),
    ("a comment starts no gated job", _FLOW + "# a comment\n", "workflow", set(), _LINT),
    ("a main-only job's edit starts no gated job", _FLOW.replace("name: p,", "name: p2,"), "workflow", set(), _LINT),
    ("a logic header edit runs every logic group", _FLOW.replace("timeout-minutes: 4", "timeout-minutes: 5"),
     "workflow", set(), _LINT | set(ci_classes.LOGIC)),
    ("a step moved out of its parallel block runs every logic group",
     _FLOW.replace("      - parallel:\n          - {name: host two", "      - {name: host two").replace(
         "\n          - {name: npm one", "\n      - parallel:\n          - {name: npm one"), "workflow", set(),
     _LINT | set(ci_classes.LOGIC)),
    ("an edit outside jobs: runs everything", _FLOW.replace('A: "1"', 'A: "2"'), "full", set(JOBS), set(ci_classes.GROUPS)),
    ("an edit of the changes job runs everything", _FLOW.replace('run: "true"}]}\n  logic', 'run: "false"}]}\n  logic'),
     "full", set(JOBS), set(ci_classes.GROUPS)),
]


def _selftest_workflow(repository, root, check):
    base = _commit(repository, {WORKFLOW: _FLOW}, "a workflow", on=root)
    for label, text, cls, jobs, groups in _WORKFLOW_SCENARIOS:
        head = _commit(repository, {WORKFLOW: text}, label, on=base)
        out, scope = classify_diff(base, head, repository, narrow_workflow=True)
        check(label, scope["class"] == cls and {gated for gated in JOBS if out["run_" + gated]} == jobs
              and scope["groups"] == groups)
    head = _commit(repository, {WORKFLOW: _FLOW + "# a comment\n"}, "comment", on=base)
    check("the same edit on a push runs everything", classify_diff(base, head, repository)[1]["class"] == "full")
    head = _commit(repository, {WORKFLOW: _FLOW + "# a comment\n", WORKFLOW_SOURCES + "10-a/10-s.part": "s\n"}, "and a part", on=base)
    check("a source part edited with the generated build.yml narrows as build.yml alone does",
          classify_diff(base, head, repository, narrow_workflow=True)[1]["class"] == "workflow")
    head = _commit(repository, {WORKFLOW: _FLOW + "# a comment\n", "panel/main/new.c": "c\n"}, "and firmware", on=base)
    out, scope = classify_diff(base, head, repository, narrow_workflow=True)
    check("a build.yml edit beside firmware runs the firmware jobs and the workflow's checks",
          scope["class"] == "firmware+workflow" and out["run_panel"] and not out["run_probe"] and _LINT <= scope["groups"])
    result = subprocess.run([sys.executable, str(Path(__file__).resolve()), "classify", base, head, "--narrow-workflow"],
                            cwd=repository, capture_output=True, text=True)
    check("the CLI narrows only when asked", result.returncode == 0 and "class=firmware+workflow" in result.stdout)
    head = _commit(repository, {WORKFLOW: _FLOW.replace("name: build,", "name: build2,"), "ruff.toml": "x\n"}, "panel and a root", on=base)
    check("a panel job edit beside a shared root that no build reads still starts the firmware build",
          classify_diff(base, head, repository, narrow_workflow=True)[0]["run_panel"])


def _selftest_engine_gate(check):
    engine = ("lumilang/engine/lumilang.c", "lumilang/engine/lumilang_layout.inc", "lumilang/include/lumilang.h", "lumilang/ports/esp-idf/lumilang/lumilang_port_esp.c",
              "lumilang-engine")   # a pin bump: the size report needs every chip's figure
    check("a change to the engine, its headers or its ports builds the P4 image and every 4 MB class, and no e-paper host test (CI-23)",
          all(all(uploads([path])["build_" + chip] for chip in ("p4", "esp32c3_4mb", "esp32s3_4mb", "esp32_4mb")) and not uploads([path])["build_epd"]
              for path in engine))
    check("a change next to the engine builds none of them: lumilang/examples, lumilang/test and lumilang/TOUCH.md",
          not any(uploads([path])["build_" + chip] for path in ("lumilang/examples/clock/doc.json", "lumilang/test/test_x.py", "lumilang/TOUCH.md")
                  for chip in ("p4", "esp32c3_4mb", "esp32s3_4mb", "esp32_4mb")))
    full = buckets_for(["lumilang/engine/lumilang.c"])
    for paths in (["lumilang/engine/lumilang.c", "lumilang/test_arc.py"], ["lumilang/engine/theme/lumilang_fonts.c", "lumilang/include/lumilang_fonts.h"]):
        check("a pull request changing what the firmware compiles of lumilang/ builds every image it reaches: #5302's link failure (CI-23)",
              narrow_lumilang(full, paths) == full and all(full[flag] for flag in LUMILANG_FLAGS if flag != "build_epd"))
    check("a pull request changing lumilang/ documents, tests or examples builds no image",
          not any(narrow_lumilang(buckets_for([path]), [path])[flag] for path in ("lumilang/examples/x.lumi.json", "lumilang/test_arc.py", "lumilang/lib/a.json")
                  for flag in LUMILANG_FLAGS))
    check("lumilang/ beside any other path (panel/main, plugin/, tools/) keeps the full image builds",
          all(narrow_lumilang(buckets_for(["lumilang/engine/lumilang.c", other]), ["lumilang/engine/lumilang.c", other])["run_panel"]
              for other in ("panel/main/main.c", "plugin/plugc.py", "tools/lumilanggen.py", "components/board_io/x.c")))
    check("a diff with no paths narrows nothing", narrow_lumilang({"run_panel": True}, []) == {"run_panel": True})
    check("an engine change starts the panel job and every image flag its other-chips leg reads (CI-23)",
          all(buckets_for(["lumilang/engine/lumilang.c"])[flag] for flag in ("run_panel", "build_p4", "build_esp32c3_4mb", "build_esp32s3_4mb", "build_esp32_4mb")))


def _selftest_lumilang_companions(check):
    beside = ("decisions/0042-x.yml", "docs/src/a.jsx", "android/mkapk.py", "tools/websim/sim.js", "tools/wasmsim/wasmsim.py",
              "android/app/assets/launcher.lumi.json")
    check("lumilang/ beside paths no image build reads (docs/, android/, the web simulators) still builds no image (CI-23)",
          all(lumilang_only(["lumilang/engine/lumilang.c", other], ()) for other in beside)
          and not any(narrow_lumilang(buckets_for(["lumilang/examples/a.lumi.json", other]), ["lumilang/examples/a.lumi.json", other])[flag]
                      for other in beside for flag in LUMILANG_FLAGS))
    check("those paths alone are not a lumilang change: the classifier's TABLE decides them",
          not lumilang_only(["docs/src/a.jsx"], ()) and not lumilang_only(["android/mkapk.py", "tools/websim/sim.js"], ()))
    check("panel/test/, plugin/host/ and a companion a panel step names to ci_when never narrow, nor any when build.yml is unread",
          not any(lumilang_only(["lumilang/engine/lumilang.c", other], ()) for other in ("panel/test/test_x.py", "plugin/host/shim/a.c", "tools/lumilanggen.py"))
          and not lumilang_only(["lumilang/engine/lumilang.c", "docs/security/repros/a.c"], ("docs/security/",))
          and not lumilang_only(["lumilang/engine/lumilang.c", "docs/a.md"], ("docs/a.md",))
          and not lumilang_only(["lumilang/engine/lumilang.c", "docs/src/a.jsx"], None)
          and lumilang_only(["lumilang/engine/lumilang.c"], None))


def _selftest_panel_steps(check):
    check("ci_when's PATH arguments are read past its options, up to `--`",
          _ci_when_paths("python3 tools/ci_when.py --base \"$B\" --step 'panel/A b' a/ b.py \\\n  c/ -- run x/y\necho docs/z")
          == ["a/", "b.py", "c/"])
    check("the panel jobs name their ci_when paths, and none of them is a companion",
          bool(panel_step_paths()) and not any(lumilang_companion(named, ()) for named in panel_step_paths()))
    engine, prose = (narrow_lumilang({**buckets_for([path]), KERNELS_FLAG: True}, [path]) for path in ("lumilang/engine/lumilang_paint.inc", "lumilang/examples/x.json"))
    check("an engine change keeps the panel job and its kernel checks; a document change runs neither (CI-23)",
          engine[KERNELS_FLAG] and engine["run_panel"] and not prose[KERNELS_FLAG] and not prose["run_panel"])
    named = panel_step_paths(of=(KERNELS_JOB,))
    check("a pull request starts panel-kernels for a path one of its steps reads, not for panel/main/main.c alone",
          bool(named) and kernel_reach(["panel/main/pixel_kernels/x.c"], frozenset(), named)
          and kernel_reach(["tools/vectorframes.py"], frozenset(), named)
          and not kernel_reach(["panel/main/main.c", "docs/a.jsx"], frozenset(), named))
    check("a build.yml edit of panel-kernels, or outside the jobs, starts it; one of another job does not",
          kernel_reach([], frozenset({KERNELS_JOB}), named) and kernel_reach([], None, named)
          and not kernel_reach([], frozenset({"logic"}), named))
    check("unreadable step paths start it (fail closed)", kernel_reach(["panel/main/main.c"], frozenset(), None))
    check("each path a panel-kernels step names to ci_when is in what kernel_reach reads",
          {"panel/main/lvhook/lv_blend_pie", "tools/lumilangcompare/", "tools/idf-image.yml"} <= set(named or ()))


# The files of two pull requests whose size report listed esp32s3 alone while three more images grew (#4972, #5102).
_PYTHON_PULLS = (
    ("dependencies.yml", "docs/security/python-runtime.md", "panel/test/qemu_python.py", "plugin/caps/cap_python/micropython.json",
     "plugin/caps/cap_python/port/mpconfigport.h", "plugin/test/test_cap_python.c", "requirements/PLG-102.md", "tools/websim/test_python.js"),
    ("benchmarks/python-score.jsonl", "plugin/caps/cap_python/port/mpconfigport.h", "plugin/test/test_cap_python.c", "plugin/test/test_cap_python_dev.c",
     "plugin/test/test_python_compatibility.py", "plugin/test/test_python_score.py", "requirements.yml", "requirements/PLG-174.md"))


def _selftest_both_abis(check):
    held = ["lumilang/engine/lumilang_math.h", "android/native/"]
    check("a C file with a 32-bit ARM branch the both-ABI list does not name fails ci_changes check, a listed or unguarded one does not",
          arm_branches_unlisted([("lumilang/engine/new.h", "#if defined(__arm__)"), ("lumilang/engine/lumilang_math.h", "#elif __ARM_ARCH >= 6"),
                                 ("android/native/x.c", "__thumb__"), ("lumilang/engine/y.c", "__aarch64__ __armv8")], held) == ["lumilang/engine/new.h"])
    check("the both-ABI list names every file with a 32-bit ARM branch in this tree", check_both_abis() == [])


def _selftest_composed(check):
    def built(*paths):
        out = buckets_for(paths)
        return {flag for flag in IMAGE_TARGETS if out["run_panel"] and out[flag]}
    every, python = set(IMAGE_TARGETS), {"build_p4", "build_esp32s3_4mb"}
    check("a Python runtime change builds the images that link it and skips esp32c3-4mb and esp32-4mb (#4972, #5102)",
          all(built(*paths) == python for paths in _PYTHON_PULLS))
    check("a capability every image links builds each, one only the P4 links builds the P4",
          built("plugin/caps/cap_https/cap_https.c") == every and built("plugin/caps/cap_ble/cap_ble.c") == {"build_p4"})
    check("a composed plugin counts, and its pinned component; its tests and prose do not",
          built("plugin/plugins/mqtt-link/idf_component.yml") == every
          and built("plugin/plugins/mqtt-link/test_mqtt_link.c", "plugin/plugins/lumilang-remote/EXPECTATION.md") == set())
    check("a library counts where a composed component names it: the XML parser's pin builds the Python images",
          built("panel/components/xml_stream/deps/yxml.json") == python)
    check("the ESP-IDF pin and a font's pin build every image",
          built("tools/idf-image.yml") == every and built("panel/main/deps/mdi.json") == every)
    check("a component directory that is gone builds every image", built("plugin/caps/cap_gone/cap_gone.c") == every)
    with unittest.mock.patch.dict(globals(), image_plugins=lambda root: None):
        composed_directories.cache_clear()
        check("plugin sets that do not resolve build every image", built("plugin/caps/cap_python/cap_python.c") == every)
    composed_directories.cache_clear()


def _selftest_check_reads(check):
    check("an e-paper board starts its host tests, another panel file does not (HW-23)",
          uploads(["panel/main/epd_uc8179.h"])["build_epd"] and jobs_for(["panel/main/epd_uc8179.h"])["lvglcmp"]
          and not uploads(["lumilang/engine/lumilang.c"])["build_epd"])
    check("a change to the first light in main.c starts the e-paper host tests (#92: its second flush was skipped)",
          uploads(["panel/main/main.c"])["build_epd"] and jobs_for(["panel/main/main.c"])["lvglcmp"])
    with tempfile.TemporaryDirectory() as root:
        (Path(root) / "boards").mkdir()
        for name, text in (("novel-epd", "mcu:\n  chip: ESP32-S3\npanel:\n  tech: epaper\n"),
                           ("novel-p4", "mcu:\n  chip: ESP32-P4\npanel:\n  tech: tft\n"),
                           ("novel-tft", "mcu:\n  chip: ESP32-S3\npanel:\n  tech: tft\n")):
            (Path(root) / "boards" / (name + ".yml")).write_text(text)
        states = {name: (board_states(f"boards/{name}.yml", technology=EPAPER_TECHNOLOGY, root=root),
                         board_states(f"boards/{name}.yml", chip=DSI_CHIP, root=root)) for name in ("novel-epd", "novel-p4", "novel-tft", "gone")}
    check("a board file counts by its stated tech or chip, never its id; an unreadable one counts as both (HW-54)",
          states == {"novel-epd": (True, False), "novel-p4": (False, True), "novel-tft": (False, False), "gone": (True, True)})
    check("a P4 file builds the P4 image, a shared panel file does not (HW-29)",
          uploads(["panel/sdkconfig.defaults.esp32p4"])["build_p4"] and not uploads(["panel/main/ui_settings.c"])["build_p4"])
    for cls, own in (("esp32c3_4mb", "panel/sdkconfig.esp32c3-4mb"), ("esp32s3_4mb", "panel/sdkconfig.esp32s3-4mb"),
                     ("esp32_4mb", "panel/main/panel_xpt2046.c")):
        check(f"the {cls} class image builds for its own files and not for a shared panel file or a board file (HW-54)",
              uploads([own])["build_" + cls] and not uploads(["panel/main/ui_settings.c"])["build_" + cls]
              and not uploads(["boards/novel-tft.yml"])["build_" + cls])
    check("the SPI touch reader builds the ESP32 and ESP32-S3 classes, which link it, and not the ESP32-C3's (HW-40)",
          [uploads(["panel/main/panel_xpt2046.c"])["build_" + name] for name in ("esp32_4mb", "esp32s3_4mb", "esp32c3_4mb")] == [True, True, False])
    check("an LVGL patch builds every 4 MB class (HW-55)",
          all(uploads(["panel/main/patches/lvgl/0011-pool-bytes.patch"])["build_" + c] for c in ("esp32c3_4mb", "esp32s3_4mb", "esp32_4mb")))
    check("a loader change builds every chain class, the classic ESP32 one included (OTA-11)",
          all(uploads(["loader/main/loader.c"])["build_" + chain_class] for chain_class in ("esp32c3_4mb", "esp32s3_4mb", "esp32_4mb")))
    ok = {"probe": {"probe/main/x.c": "w"}, "panel": {"tools/lumilanggen.py": "w"}}
    check("a job reading paths it is listed for passes", check_reads(ok) == [])
    fake = {**ok, "probe": {**ok["probe"], "tools/lumilanggen.py": "injected"}}
    check("a job reading a path not listed for it fails", check_reads(fake) == [
        ("probe", "tools/lumilanggen.py", "injected")])
    check("a job reading a path TABLE does not know is fine (it starts every job)",
          check_reads({"probe": {"brandnew/x": "w"}}) == [])
    wf = {"changes": {"outputs": {k: 1 for k in OUTPUTS[:-1]}, "steps": [{"run": ""}]}}
    check("check_wiring notices a missing export and default", len(check_wiring(wf)) >= 2)
    steps = [{"name": "a", "if": "needs.changes.outputs.g_lint != 'false'"}, {"name": "b"},
             {"name": "c", "if": "needs.changes.outputs.g_doc != 'false'"}]
    check("a step with no group, or another job's group, fails the wiring check",
          len(_wiring_groups({"logic": {"steps": steps}})) == 2)


def _selftest_images(scratch, base, check):
    check("CI-60: panel sources, the engine, the plugin budget and an unknown path are panel image inputs",
          all(panel_image_path(path) for path in ("panel/main/a.c", "lumilang/engine/lumilang.c", "benchmarks/image-budget.json", "brandnew/x")))
    check("CI-60: panel tests, documents, size tools, CI tools and other workflows are check-only for the panel image",
          not any(panel_image_path(path) for path in ("panel/test/test_a.py", "lumilang/examples/a/a.lumi.json", "tools/sizereport.py",
                                                      "tools/ci_changes.py", ".github/workflows/idf-image.yml", "plugin/caps/cap_x/test_x.c")))
    check("CI-60: a path the panel jobs do not read is no panel image input", not panel_image_path("tools/reqtrace.py"))
    check("CI-60: the probe's hashed inputs, and an unknown path, are probe image inputs; its tests, prose and CI tools are not",
          all(probe_image_path(path) for path in ("probe/main/a.c", "boards/x.yml", "components/board_io/a.c", "lumilang-tools", "zzz/q"))
          and not any(probe_image_path(path) for path in ("probe/test/qemu_fp.py", "probe/main/README.md", "tools/ci_changes.py")))
    job = {"runs-on": "x", "steps": [{"name": "Compose the shipped set", "run": "a"}, {"name": "The paint shader per kind (CAP-14)", "run": "b"}]}
    edited = {**job, "steps": [job["steps"][0], {**job["steps"][1], "run": "c"}]}
    stop = {"uses": "./.github/actions/stop-on-red"}
    sizes = {"uses": "actions/upload-artifact@v4", "with": {"name": "sizes-${{ matrix.park }}"}}
    image = {"uses": "actions/upload-artifact@v4", "with": {"name": "panel-esp32s3"}}
    check("CI-60: the CI-9 stop and the census and size uploads are check steps, an image upload is not",
          check_step(stop) and check_step(sizes) and not check_step(image) and not check_step({"name": "Compose the shipped set"}))
    check("CI-60: a panel check step's edit leaves the image steps, an image step's or a setting's does not",
          panel_image_steps(job) == panel_image_steps(edited)
          and panel_image_steps(job) != panel_image_steps({**job, "steps": [{**job["steps"][0], "run": "z"}, job["steps"][1]]})
          and panel_image_steps(job) != panel_image_steps({**job, "runs-on": "y"}))
    check("CI-60: a traced image read of a check-only path fails check (mutant), an image input does not",
          check_image_reads({"panel/main/a.c": ["ninja"], "tools/jobs.py": ["tools/jobs.py"], "panel/test/a.c": ["tools/firmware_headers.py"]}) == []
          and len(check_image_reads({"panel/main/a.c": ["ninja"], "tools/sizereport.py": ["plugin/plugc.py"]})) == 1
          and len(check_image_reads({"panel/test/a.c": ["tools/firmware_headers.py", "ninja"]})) == 1
          and len(check_image_reads(None)) == 1)
    check("CI-60: the committed trace holds no check-only read", check_image_reads(image_reads()) == [])
    def flags(files, published=True):
        head = _commit(scratch, files, "push", on=base)
        result = subprocess.run([sys.executable, str(Path(__file__).resolve()), "classify", base, head]
                                + (["--published-sha", base] if published else []), cwd=scratch, capture_output=True, text=True)
        if result.returncode:
            return {"exit": str(result.returncode)}
        return {key: value for key, value in (line.split("=", 1) for line in result.stdout.splitlines() if "=" in line)
                if key in ("run_panel", "image_panel", "run_probe", "image_probe")}
    check("CI-60: a push of panel tests alone runs the panel and publishes no new image",
          flags({"panel/test/test_a.py": "e\n"}) == {"run_probe": "false", "run_panel": "true", "image_probe": "false", "image_panel": "false"})
    check("CI-60: a push of panel source publishes a new panel image, of probe source a new probe image",
          flags({"panel/main/a.c": "e\n"})["image_panel"] == "true" and flags({"probe/main/a.c": "e\n"})["image_probe"] == "true")
    check("CI-60: a push of board_io builds and publishes both images", set(flags({"components/board_io/a.c": "e\n"}).values()) == {"true"})
    check("CI-60: with no published sha to carry from, the same test push publishes as before",
          flags({"panel/test/test_a.py": "e\n"}, published=False)["image_panel"] == "true")


class Checker(list):
    """Prints ok/FAIL per claim; the list holds the labels that failed."""

    def __call__(self, label, cond):
        print(("ok   " if cond else "FAIL ") + label)
        if not cond:
            self.append(label)


@contextlib.contextmanager
def _scratch():
    with tempfile.TemporaryDirectory(prefix="ci-changes-selftest-") as d:
        tmp = Path(d)
        _git(tmp, "init", "-q")
        _commit(tmp, {
            "README.md": "base\n", "probe/main/logic.c": "int x;\n", "lumilang/engine/lumilang.c": "int y;\n", "lumilang/lib/moved.py": "z = 1\n",
            "requirements.yml": "  - id: PLG-14\n    title: t\n    costs: {a: 1,\n      b: 2}\n",
            ".gitmodules": '[submodule "lumilang-tools"]\n\tpath = lumilang-tools\n\turl = x\n'
                           '[submodule "lumilang-engine"]\n\tpath = lumilang-engine\n\turl = x\n',
        }, "base")
        for module in ("lumilang-tools", ci_trace.ENGINE_PIN):
            _git(tmp, "update-index", "--add", "--cacheinfo", "160000,%s,%s" % ("a" * 40, module))
        _git(tmp, "-c", "user.email=t@t", "-c", "user.name=t", "commit", "-q", "--amend", "--no-edit")
        yield tmp, _head(tmp)


def _selftest_legs(check):
    """The pull request matrices against the gates in build.yml: a leg left out that its gate would run is caught."""
    import ci_reads
    jobs = ci_reads.load_jobs(ci_reads.Repo())
    check("every leg a gate would run is in the pull request matrices", check_legs(jobs) == [])
    probe, panel, absent = legs({"run_probe": "true", "run_panel": "true", "build_p4": "false", "build_esp32c3_4mb": "false",
                                 "build_esp32s3_4mb": "false", "build_esp32_4mb": "false"}, "pull_request")
    check("a pull request that builds no other chip starts only the required legs",
          probe["target"] == ["esp32s3"] and [leg["images"] for leg in panel["include"]] == ["esp32s3"]
          and absent == "esp32p4 esp32p4-rev3 esp32c3-4mb esp32s3-4mb esp32s3-4mb-quad esp32-4mb")
    check("a pull request builds the esp32c3 probe and panel leg only when a file names the chip, and a P4 board file adds the P4",
          one_target(dict.fromkeys(CHIP_ONLY, True), ["lumilang/engine/lumilang.c"]) == dict.fromkeys(CHIP_ONLY, False)
          and one_target(dict.fromkeys(CHIP_ONLY, True), ["panel/sdkconfig.esp32c3-4mb"]) == {**dict.fromkeys(CHIP_ONLY, False), "build_esp32c3_4mb": True}
          and one_target(dict.fromkeys(CHIP_ONLY, False), ["panel/sdkconfig.esp32c3-4mb"]) == dict.fromkeys(CHIP_ONLY, False)
          and legs({"run_probe": "true", "run_panel": "true", "build_p4": "false", "build_esp32c3_4mb": "true", "build_esp32s3_4mb": "false",
                    "build_esp32_4mb": "false"}, "pull_request")[0]["target"] == ["esp32s3", "esp32c3"])
    check("a push starts every leg", legs({"run_probe": "false", "run_panel": "false"}, "push")[1]["include"] == list(PANEL_LEGS))

    def without_esp32p4(flags, event):
        probe, panel, absent = legs(flags, event)
        return {"target": [target for target in probe["target"] if target != "esp32p4"]}, panel, absent
    check("a matrix that drops a leg its gate runs is caught", any("esp32p4" in problem for problem in check_legs(jobs, without_esp32p4)))


def selftest():
    check = Checker()
    with _scratch() as (tmp, base):
        _selftest_buckets(tmp, base, check)
        _selftest_fails_closed(tmp, base, check)
        _selftest_published_base(tmp, base, check)
        _selftest_images(tmp, base, check)
        _selftest_incremental(tmp, base, check)
        _selftest_since_green(tmp, base, check)
        _selftest_classes(tmp, base, check)
        _selftest_workflow(tmp, base, check)
        _selftest_web(tmp, base, check)
        check("each change class runs the groups it needs", ci_classes.selftest() == 0)
        _selftest_replay(check)
        _selftest_check_reads(check)
        _selftest_engine_gate(check)
        _selftest_lumilang_companions(check)
        _selftest_panel_steps(check)
        _selftest_composed(check)
        _selftest_both_abis(check)
        _selftest_legs(check)
    if check:
        print("\nci_changes selftest: %d check(s) failed: %s" % (len(check), ", ".join(check)))
        return False
    print("\nci_changes selftest: ok")
    return True


def _parser():
    ap = argparse.ArgumentParser(prog="ci_changes.py", description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    sub = ap.add_subparsers(required=True, dest="cmd")
    classify = sub.add_parser("classify", help="print the class, g_* and run_* flags for base..head")
    for arg in ("base", "head"):
        classify.add_argument(arg, nargs="?", default="")
    classify.add_argument("--published-sha", metavar="SHA",
                          help="a push: widen base back to SHA, the one the flashing page was last published from")
    classify.add_argument("--full", metavar="REASON", help="no diff: every group and job, as a scheduled or manual run")
    classify.add_argument("--dispatch", action="store_true",
                          help="a manual run: narrow only when the base is on main and under the head and no pull request "
                               "run built the head, else every check")
    classify.add_argument("--narrow-workflow", action="store_true",
                          help="a pull request: a build.yml edit runs the jobs and groups it changed and the "
                               "workflow's own checks, not every job (the push after the merge runs them all)")
    sub.add_parser("check", help="TABLE against build.yml and the code it runs")
    sub.add_parser("legs", help="the bucket step's output on stdin: this run's probe and panel matrices")
    reads = sub.add_parser("image-reads", help="hook DIR | write LOG BUILD...: %s from the shipped build's reads" % PANEL_IMAGE_READS)
    reads.add_argument("action", choices=("hook", "write"))
    reads.add_argument("paths", nargs="+")
    sub.add_parser("selftest", help="break it, and confirm each break is caught")
    return ap


def main(argv=None):
    handlers = {"classify": cmd_classify, "check": run_check, "legs": print_legs, "image-reads": write_image_reads, "selftest": lambda _arguments: 0 if selftest() else 1}
    ns = _parser().parse_args(argv)
    return handlers[ns.cmd](ns)


if __name__ == "__main__":
    raise SystemExit(main())
