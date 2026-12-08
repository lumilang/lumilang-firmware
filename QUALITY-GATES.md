# Quality gates

Every mechanical check that can fail a PR, in one table: what it catches, why
it exists, and exactly which CI job and command enforce it. `TESTING.md` is
the doctrine a check has to meet before its green counts as evidence — read
that for *why* these are built the way they are. This is the inventory:
*which* gates exist today, so a red check sends a reader here instead of
into `.github/workflows/build.yml`'s 2,700 lines cold.

Built after this repo's `copycheck.py` false-positive on ordinary
`requirements.yml` boilerplate was hit three separate times in one session
before anyone had a single place to check "what does this actually enforce."

## Two shapes

- **Ratchet** — a committed baseline that a PR may only meet or improve; a
  regression fails, a `record` subcommand updates the baseline as its own
  reviewable diff. `complexcheck.py`'s own file is the template every other
  ratchet in this tree follows.
- **Hard check** — a fixed rule with no baseline: either the tree satisfies
  it or it doesn't.

Every gate below that is a Python `tools/*check.py`/`test_*.py` script
carries its own `selftest` (or an equivalent `test_*.py`) proving it can
actually fail before its pass counts — `TESTING.md`'s negative-control rule,
applied. Not repeated per row below; assume it unless stated otherwise.

## The gates

| Gate | Catches | Shape | Enforced in | Requirement |
|---|---|---|---|---|
| `ruff check` | Python lint issues a reader would otherwise have to find by eye | hard check | `probe logic and board data` — *Python, as far as a reader can check it* | — |
| `complexcheck.py` | a function's cyclomatic complexity growing past what was last recorded | ratchet | `probe logic and board data` — *Complexity, held where it is* | — |
| `loopscan.py` | a renderer function (`lumilang/engine/lumilang*`) that loops with no `@cost`, or declares a cost below the loop nesting scanned through its calls; `patsweep.py` (MEA-7) measures the slopes, in labs | ratchet | `probe logic and board data` — *A renderer function that loops states its cost* | CI-26 |
| `tools/commentcheck.py` | a new comment block (3+ `#` or `//` lines, or one `/* */` span) over 100 words, or a baselined one that grew | ratchet | `probe logic and board data` — *Comments, held to one paragraph* | CI-13 |
| `tools/lvobjmark.py check` / `diff --base REF` | an `@lv-obj-del` marker of a deleted lv_obj call that is malformed or misplaced, names a step `tools/lv-obj-deletions.tsv` lacks, a call outside `tools/lv-obj-names.txt` or a function that came back, or lost its taker; `diff` (run per deletion step): calls removed with no marker, a ledger row that disagrees, a marker lost | hard check | `probe logic and board data` — *A deleted lv_obj call keeps a true marker* (`check`; also pre-push) | CI-48 |
| `tools/has_include_check.py check` | a `__has_include` in our own C or C++ (vendor trees not scanned), which the shared ccache's direct mode answers with an object compiled before the probed header appeared; an allowlist entry (`tools/has-include-allowlist.yml`) without a reason or for a file that no longer probes | hard check | `probe logic and board data` — *Our code probes no header with __has_include* (also pre-push) | CI-56 |
| `copycheck.py` | pasted/duplicated code blocks (jscpd-backed, exact Type-1 matches only) | ratchet | `probe logic and board data` — *copycheck* (via `.github/actions/checked-post`) | CI-10 |
| `tools/failopencheck.py` | a command's exit status discarded while its output is used as data — `git … \| wc -l` inside `$( )` with no `pipefail`, or a `subprocess.run(…)` whose `.stdout` is read and whose `returncode` never is | ratchet | `probe logic and board data` — *A command's exit status is not discarded* | CI-14 |
| `tools/namecheck.py check` | a name that added or changed code declares (C, Python, JavaScript) with a part that is no English word and no entry of `tools/name-vocabulary.txt` - `bfp`, `buf`, `ctx`; a name over its word limit; a vocabulary entry with no reason; the existing tree is not judged | advisory over the diff's added lines (0.2 s); one switch, `ENFORCING`, makes it a hard check | `probe logic and board data` - *Names are whole words* | CI-30 |
| `lumilangcheck` (`lumilang-tools/packages/lumilangcheck/`) | a LumiLang document the device would refuse or mis-render, accepted as "safe to send" (depth over `LUMINODE_MAX_DEPTH`, schema violations, capability/budget mismatches, …) | hard check | `lumilang documents` — *Every document must pass before it can ship* | CAP-4 (depth check specifically) |
| `lumilang/examples/check_examples.py` | a committed example document drifting from the generator that produces it | hard check | `lumilang documents` — *lumilang/examples/ stays regenerable and passes lumilangcheck* | UI-27 |
| `tools/keywordcheck.py` + `lumilang/test_vocabulary_refusal.py` + `lumilang/test_keyword_words.mjs` | a key of `names.json` no example uses or no test names, a value no example or no test carries, a (key, value) pair neither carries (an example is a document of `lumilang/examples` or `lumilang/lib`; tested is a fixture or test source holding the key or pair as a member, both defined in the tool's header), and a closed-vocabulary key that accepts a word the schema does not define | ratchet (`tools/keyword-baseline.json`, only shrinks; `record --approve` grows it) | `lumilang documents` — *Every word of the format is in an example and in a test* | FMT-22 |
| `lumilang/uicheck.py` (+ `test_uicheck.py`) | a tap target too small or too close, against a real laid-out screen tree, per `TOUCH.md` | hard check | `lumilang documents` — *Touch rules must hold on a laid-out screen* (host, layout only); `the OS, booted on a host` — *The panel's own screens, and their trees* (real captured screens) | UI-2 |
| `lumilang/test_lumilang.py` | the document schema, the renderer's own reads and the manifest describing three different property sets | hard check | `lumilang documents` — *The schema and the renderer agree* | UI-7 |
| `lumilang/theme.py check` + `test_theme.py` | the host's colour derivation and the panel's C implementation disagreeing on any direction/mode/display-class/seed combination | hard check (byte-for-byte parity across two independent implementations) | `lumilang documents` — *The panel and the host derive the same colours* | UI-11 |
| `plugin/test/test_boundaries.py` | plugin code reaching outside the capability surface its manifest declares | hard check | `probe logic and board data`, `lumilang documents` | — |
| `plugin/wasmcheck.py check` | a WASM module whose memory can grow, or that imports a name its own plugin never published — reach taken by an `import_name` attribute, which no header check can see | hard check | every standalone module build and `plugc.py bundle`, so `the OS, booted on a host` — *Every module through the shared conformance suite*; its `selftest` in `lumilang documents` — *A module reaches only what its plugin publishes* | PLG-63 |
| `lumilang/test_render_boundary.py` | `lumilang.c` treating LVGL as its own responsibility rather than a swappable rendering dependency | hard check | `lumilang documents` — *LVGL is the renderer's dependency, not the panel's* | UI-20 |
| `panel/test/test_lvgl_boundary.py` | code off the LVGL task reaching an `lv_*` call directly — LVGL is not thread-safe, and this has broken twice (#383, #429) | hard check (static call-graph walk, zero runtime cost) | `lumilang documents` — *Only the LVGL task calls into LVGL* | CI-11 |
| `tools/idfcheck.py check` / `pins` | the ESP-IDF image a board's manifest names disagreeing with what `k8s/esp32-lab/idf-image.yml` records | hard check | `probe (esp32)`/`probe (esp32s3)`/`panel app (esp32s3)` — *The toolchain is the one the tree records*; `lumilang documents` — *The image the manifests pin is the image the record names* | LAB-14 |
| `tools/reqtrace.py check` | an `@req <ID>` marker in code with no matching register entry, or vice versa | hard check | `lumilang documents` — *Requirements must stay traceable* | — |
| `tools/registersize.py check` | a register entry whose `need` or `note` passes 150 words, an `accepts` line 60, or the entry as a whole 800 words or 16 lines; an over-budget entry edited without coming within it (warns on before/after figures in `accepts`) | ratchet (`tools/registersize-baseline.json`, only lowers; a raise is `record --approve` with a dated link) | `lumilang documents` — *A register entry stays within its size budget* (1.5 s; also pre-push) | REG-13 |
| `tools/treecheck.py check` | a top-level directory `requirements.yml`'s `trees:` block doesn't classify as ship/support/neither | hard check | `lumilang documents` — *Every tree says whether it ships* | REG-2 |
| `tools/reqidcheck.py check` | two open branches independently allocating the same fresh requirement id (reads every open PR, not just this tree) | hard check | `lumilang documents` — *A requirement id is allocated once, across every open branch* | REG-3 |
| `tools/micropythoncheck.py check` | a MicroPython pin with a patch, at a fork, or off the commit its release tag names upstream; a tracked file in a MicroPython tree or carrying its file header; a `mpconfigport.h` defining or undefining a name outside `MICROPY_*`/`MP_*` | hard check | `lumilang documents` — *MicroPython is built as upstream releases it* | PLG-135 |
| `tools/cibudget.py check` / `measure` | a job timeout above 4 min, a `run:` step with no declared value (`.github/ci-checks.yml`), a step reading a growing set without the shared set, a disabled step with no `until DATE`; `measure`: a job or run over its time budget, read from the last 5 pull-request runs | ratchet (`.github/ci-baseline.json`, only lowers) | `probe logic and board data` — *Job time, scope, declared value and dated-hold expiry* (0.2 s); `measure` in `.github/workflows/ci-budget.yml` | CI-23, CI-24 |
| `tools/ciredundant.py check` | a job re-running a step of a job it `needs:` that always runs, on the same commit | hard check | `lumilang documents` — *No job repeats a step of a job it needs* | CI-18 |
| `tools/ci_hosted.py check` | a workflow job whose `runs-on:` holds no `self-hosted` label (a `# hosted-ok: reason` comment excepts one) | hard check | `lumilang documents` — *Every job names a self-hosted pool*; a copy runs in each of the other four repositories | CI-28 |
| `lumilang/glyphcheck.py` | a document naming a glyph/codepoint the active font's fallback chain can't actually draw | hard check | `the OS, booted on a host` — *Every glyph a document names must exist in the face that draws it* | UI-13 |
| `panel/test/lvglcmp/suite.py check` | a document's rendered pixels, or its RAM/instruction cost, drifting from a previously-accepted baseline | ratchet (framebuffer digest + cost figures) | `lvglcmp ratchet (CAP-3)` — *What a document costs against the same screen written by hand* | CAP-3 |
| `tools/memhistory.py check` | the renderer's LVGL pool high water or heap (live, peak) for the example documents moving from `benchmarks/memory-baseline.json` by more than max(16 B, 0.5%): UP (regression), or DOWN when the change under test made the saving and did not record it | ratchet | `the OS, booted on a host` — *What a document costs the renderer, held to its baseline* | CAP-3 |
| `tools/ceilings.py check ram` / `check instructions` | the renderer's wasm32 LumiLang heap (after the build, peak) and static data, or its wasm32 instructions per phase (parse, build, first draw, patch, eased frames), summed over `benchmarks/ceiling-set.json`, above the cap of `benchmarks/ram-cap.json` / `instruction-cap.json`: main's level x 1.005, never lowered by a tool (`--help`; `critical-fix` + `Critical:` passes loudly) | ceiling (hard check) | `the OS, booted on a host: the browser simulator` - *The renderer's RAM stays under its frozen ceiling*, *...instructions stay under their frozen ceiling* (about 20 s each; a perf gate as the row above; prgate rows `ram ceiling`, `speed ceiling`) | CI-54, CI-55 |
| `tools/memhistory.py verify` | the baseline and `benchmarks/memory-history.csv` committed apart (no build) | hard check | `probe logic and board data` — *Memory history tests and baseline agreement* | CAP-3 |
| `tools/poolsweep.py check` | a recorded tightest row of `benchmarks/pool-floor.json` that draws above its record or no longer draws; one under it only warns, so a saving no pull request measured never reddens main | ratchet (`poolsweep.py run`, then `record`) | `the OS, booted on a host: the browser simulator` - *What a document costs the renderer, held to its baseline* (235 s; main, and a pull request that reaches the shard) | CAP-1, CI-52 |
| `tools/imagebudget.py check` | a shipped image (esp32s3, esp32p4, each 4 MB class) whose flash code, read-only data, static DRAM or IRAM moves past `benchmarks/image-budget.json` by more than its noise (none, read-only data 1 KiB): up without the change recorded (a new reason, a register id or `unknown`, its change, main commit and date; past 256 B code, 1 KiB read-only data or 32 B RAM also a `Budget:` line in the PR body), down without the saving recorded; a baselined figure no longer measured; an image within 64 KiB of its slot | ratchet (`record --why`, one line the check prints) | `panel app` - *Flash, internal RAM and LVGL held to their baselines* (0.5 s an image, the job's own link maps) | CAP-7 |
| `tools/lvglcensus.py check` | a shipped image whose LVGL flash, per module or in total, moves past `benchmarks/lvgl-usage.json` by any byte: up without the change recorded (as the image budget's; past 256 B also a `Budget:` line in the PR body), down without the saving recorded; LVGL code no caller outside LVGL reaches (the default theme's type checks pull it in) that `dead` does not list with a reason | ratchet (`record --why`, one line the check prints) | `panel app` - *Flash, internal RAM and LVGL held to their baselines* (SECONDS s an image, the job's own link maps and objects) | CAP-8 |
| `tools/lumilangcensus.py check` | a shipped image whose LumiLang flash (the engine alone), per part (a source file) or in total, grows past `benchmarks/lumilang-usage.json` by any byte without the change recorded (as the image budget's; past 256 B also a `Budget:` line in the PR body; a saving only warns, and the scheduled run on main lowers it); debug code (the tree dump) linked in an image that `debug` does not list with a reason | ratchet (`record --why`, one line the check prints) | `panel app` - *Flash, internal RAM and LVGL held to their baselines* (2 s an image, the job's own link maps and objects) | CAP-9 |
| `tools/sizereport.py report` | a pull request's size report comment: one, edited in place, for its head; per chip only what moved against main's published figures (`size-figures`, from main's runs); the LumiLang plus LVGL code sum per chip against its cap (`benchmarks/flash-cap.json`; data is left out and shown; for a change to lumilang/ alone, which builds no image, main's sum plus the change of its LumiLang objects' code, named so in the row): a raise of it without the `flash-go` label and a `Cause:` body line, or past the cap on any chip, a saving above 256 B on a chip whose cap the pull request did not lower by 40 % of it (DEC-417), a chip with no figures or no cap, figures not at the merge base; on main, `publish` fails a chip whose sum is over its cap plus the recorded exceptions | report on a pull request (prgate's `measured flash` row fails it), hard check on main | `size report` | CAP-9, CI-53 |
| `tools/firmwarecensus.py check` | a shipped image whose firmware and plugin flash (the lumilang-remote plugin, plug_view.c, plug_doc.c), per part or in total, grows past `benchmarks/firmware-usage.json` by any byte without the change recorded; the same rule as `lumilangcensus.py check`, and CAP-9 says which part is on which side | ratchet (`record --why`, one line the check prints) | `panel app` - *Flash, internal RAM and LVGL held to their baselines* (0.7 s an image, the same link map) | CAP-9 |

**The size baselines are advisory (since 2026-11-09).** The byte-baseline findings of the rows `imagebudget.py`,
`lvglcensus.py`, `lumilangcensus.py`, `firmwarecensus.py`, `lumilangobjects.py` and `lvglcmp/suite.py check` (a figure past its
baseline, one with no baseline, a raise without its record or `Budget:` line) are printed, annotated and summarised as
before but pass (a step within its baselines prints one line, its tables and savings sit in one collapsed log group): `tools/sizeadvisory.py` runs each check and fails the step only on its other rules (a debug part, a
module listed dead or refused, an image within 64 KiB of its slot, differing framebuffers, a broken tool), so a red
baseline neither fails its job nor stops or reddens another. Nothing needs recording. The flash gate meanwhile is
`tools/prgate.py`'s `measured flash` row, read from the pull request's size report, main at its base to its head, and never from
a baseline file. A pull request into another branch is compared with the commit of that branch CI merged it onto, from the report
CI wrote with that commit as its head (that branch's pull request comment, else the job log), and fails when there is none (CI-52).
LumiLang plus LVGL code (the executable sections, a sum per chip, so an LVGL saving pays for LumiLang growth) may not rise on
any chip without the `flash-go` label and a `Cause:` line, nor past the cap frozen in `benchmarks/flash-cap.json` on any chip
(the owner's ceiling of 2026-11-20, CI-53: the label does not lift it; `critical-fix` with a `Critical:` line passes over it, listed for
the owner; main's run fails when its sum exceeds the cap plus the exceptions a person recorded); the firmware's own flash (flash
less both) over about 256 B needs `flash-go`. A change to lumilang/ alone builds no image (CI-23): its figure is the change of the LumiLang
objects compiled alone against main's published objects, LVGL's change taken as 0, and every row says it is that proxy and not the linked
image. A report that is missing, for another head, compared with another commit than the base, without a cap table, or empty for a change
that reaches an image and compiled no LumiLang objects is NO VERDICT: read CI's size table by hand (CI-52, CI-53).
What replaces the baselines: one size report comment per pull request, generated by CI for its head, listing only what
moved against main's published figures and the LumiLang plus LVGL code sums against the cap, read by the same rules; the baseline
files and their `record`/`lower` commands then go. @req CAP-9 @req CI-53

## Built, not yet a gate

- **`tools/doccheck.py`** — a word-count ratchet for agent-facing prose
  (`CLAUDE.md`s, `SKILL.md`s, `lumilang/*.md`). Built, no baseline committed,
  not wired into `build.yml` yet. Issue #310 owns landing it for real.
- **`tools/benchcheck.py`** — enforces `MEASURING.md`'s negative-control
  field on committed `benchmarks/*.yml` records. Run by hand when a decision
  leans on a benchmark figure, not itself a CI step — there's no CI job that
  produces a benchmark record for it to gate.

## Renaming what exists

A line a diff adds that it also removes elsewhere (moved code) is not judged, and a name recurring in a file is reported once with its count.
`namecheck.py` gates added lines only. The owner decided (2026-10-10) that the
existing code is renamed later; `python3 tools/namecheck.py report` sizes it.
Snapshot, 2026-10-10, 1,194 tracked C/Python/JavaScript files: 51,508
declaration sites carry an unknown part, 29,287 of them single letters;
2,211 distinct longer parts. Largest: `len` 690, `err` 416, `cls` 382, `cmd`
348, `tmp` 345, `pts` 345, `args` 323, `buf` 314, `st` 298, `ctx` 280; the
product abbreviation `bfp` has 102 (`panel/main/panel.h`,
`probe/components/board_fp/`). Densest: `lumilang/examples` 9,034, `panel/main`
8,246, `panel/test` 4,798, `plugin/host` 2,648.

**Tree-wide ratchet, later.** `judge()` already takes a file's whole text, so
gating the tree is `check --tree` against `tools/name-baseline.json`: keys
`file::name` with a count, down-only, a baselined name that disappears fails
too (the shape of `commentcheck.py`), `record` naming its cause in the PR
(CI-10). Not created now: nothing is baselined until renames start.

**Rename map**, one TSV per directory PR, reviewed as the PR's first file:
`old<TAB>new<TAB>scope<TAB>reason`, e.g. `bfp<TAB>board_fingerprint<TAB>probe/components/board_fp<TAB>product abbreviation`.
A line maps one identifier part; the tool applies it to `bfp_run`,
`BFP_RECORD_MAX` and `bfpRun` alike (snake, upper, camel), by part and never as
a substring. Wire names, external API names and the vocabulary stay out.

**Mechanical approach.** Rename tokens with word boundaries, not text search:
C by a compile-checked pass (rename, build the host tests and the esp32 and
esp32s3 targets), Python by `ast` or `libcst`, JavaScript by a parser. Follow
the name into macros and headers, Kconfig and sdkconfig symbols, CMake and CI
files (`.github/workflows/build.yml` names `bfp_core.c`), docs and `@req`
text; a published wire key or an ESP-IDF, LVGL or libc name is never touched.
One directory per PR, scheduled when few PRs are open (`gh pr list`), since a
rename conflicts with every open branch that touches the directory.

**Length, in words.** Limits by scope, from the existing tree (words per
name, split at `_` and camelCase): locals and parameters (81,969 declarations)
p99 2, p99.9 3, so 3; fields and file scope (12,246) p99 3, p99.9 4-6, so 4;
non-test functions, macros and classes (13,755) p95 4, p99 5, p99.9 6, so 6;
tests (5,259) are sentences, p95 7, p99 10, p99.9 13, so 12. On the 4 sets of
merged PRs (12,296 added declarations) the length rule adds 5 flags, all test
names of 13-15 words. It cannot judge proportion to meaning: a 6-word name can
be padding and a 2-word name can be too thin; only a reviewer sees which.

**Advisory.** With 42-49 % of added declarations flagged, `ENFORCING` in
`tools/namecheck.py` is False: findings print, a count goes to the step
summary, exit 0. The owner flips it to True to fail the job; the self-test
proves both modes. A check that cannot run still exits 2.

**Findings comment.** `namecheck.py check` prints `path:line:column: message` lines and the `logic` job
posts them through `.github/actions/checked-post` (the copycheck mechanism, CI-10) into the pull request's one
findings comment (`tools/findingscomment.py`): created on the first finding, edited in place on every push, deleted
when none is left, one visible line per check and the list in an HTML comment. `prgate.py` reads the list back and
blocks while it holds any, as the inline threads it replaces did. Tokens: the job's `pull-requests: write` over a
read-only default, the Actions `github.token`; a fork PR or a missing token fails only the post step, and the log
still has the findings.

**How good the check is.** Disjoint sets of merged pull requests, a flag
counted wrong when every unknown part is a real English word, a standard
acronym or a name an external API owns. The last 30 merged (42 files, 832
declarations): 349 flagged (42 %), none wrong that I could find, after
tuning on it. An untouched set of 30 code pull requests (143 files, 3,326
declarations): 1,634 flagged (49 %) with loop variables counted; first run
before loop names were judged, 22 of 1,554 flags were wrong (1.4 %: `fickle`,
`blips`, `oklab`, `bss`). The rest are shortenings, mostly single letters; the
gate will fail much new code until authors write whole words. The long tail of
rare real words is the cost: each is one vocabulary line.

## Adding a gate

Register-first, same as any other change (`CLAUDE.md`). A new `*check.py`
that will run in CI needs: a `check`/`selftest` split (or the `test_*.py`
equivalent), a requirement documenting what it enforces and why, and one row
in the table above.

A step added to `build.yml` also needs a row in `.github/ci-checks.yml` (what it
catches, evidence, cost in seconds, owner, review date; its header says how), or
`cibudget.py check` fails it. A check that loops over `lumilang/examples/*` runs the
shared set instead.
