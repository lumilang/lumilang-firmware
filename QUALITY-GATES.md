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
| `loopscan.py` | a renderer function (`panel/main/lumilang*`) that loops with no `@cost`, or declares a cost below the loop nesting scanned through its calls; `patsweep.py` (MEA-7) measures the slopes, in labs | ratchet | `probe logic and board data` — *A renderer function that loops states its cost* | CI-26 |
| `copycheck.py` | pasted/duplicated code blocks (jscpd-backed, exact Type-1 matches only) | ratchet | `probe logic and board data` — *copycheck* (via `.github/actions/checked-post`) | CI-10 |
| `tools/failopencheck.py` | a command's exit status discarded while its output is used as data — `git … \| wc -l` inside `$( )` with no `pipefail`, or a `subprocess.run(…)` whose `.stdout` is read and whose `returncode` never is | ratchet | `probe logic and board data` — *A command's exit status is not discarded* | CI-14 |
| `lumilangcheck` (`lumilang-tools/packages/lumilangcheck/`) | a LumiLang document the device would refuse or mis-render, accepted as "safe to send" (depth over `LUMINODE_MAX_DEPTH`, schema violations, capability/budget mismatches, …) | hard check | `lumilang documents` — *Every document must pass before it can ship* | CAP-4 (depth check specifically) |
| `lumilang/examples/check_examples.py` | a committed example document drifting from the generator that produces it | hard check | `lumilang documents` — *lumilang/examples/ stays regenerable and passes lumilangcheck* | UI-27 |
| `lumilang/uicheck.py` (+ `test_uicheck.py`) | a tap target too small or too close, against a real laid-out screen tree, per `TOUCH.md` | hard check | `lumilang documents` — *Touch rules must hold on a laid-out screen* (host, layout only); `the OS, booted on a host` — *The panel's own screens, and their trees* (real captured screens) | UI-2 |
| `lumilang/test_lumilang.py` | the document schema, the renderer's own reads and the manifest describing three different property sets | hard check | `lumilang documents` — *The schema and the renderer agree* | UI-7 |
| `lumilang/theme.py check` + `test_theme.py` | the host's colour derivation and the panel's C implementation disagreeing on any direction/mode/display-class/seed combination | hard check (byte-for-byte parity across two independent implementations) | `lumilang documents` — *The panel and the host derive the same colours* | UI-11 |
| `plugin/test/test_boundaries.py` | plugin code reaching outside the capability surface its manifest declares | hard check | `probe logic and board data`, `lumilang documents` | — |
| `plugin/wasmcheck.py check` | a WASM module whose memory can grow, or that imports a name its own plugin never published — reach taken by an `import_name` attribute, which no header check can see | hard check | every standalone module build and `plugc.py bundle`, so `the OS, booted on a host` — *Every module through the shared conformance suite*; its `selftest` in `lumilang documents` — *A module reaches only what its plugin publishes* | PLG-63 |
| `lumilang/test_render_boundary.py` | `lumilang.c` treating LVGL as its own responsibility rather than a swappable rendering dependency | hard check | `lumilang documents` — *LVGL is the renderer's dependency, not the panel's* | UI-20 |
| `panel/test/test_lvgl_boundary.py` | code off the LVGL task reaching an `lv_*` call directly — LVGL is not thread-safe, and this has broken twice (#383, #429) | hard check (static call-graph walk, zero runtime cost) | `lumilang documents` — *Only the LVGL task calls into LVGL* | CI-11 |
| `tools/idfcheck.py check` / `pins` | the ESP-IDF image a board's manifest names disagreeing with what `k8s/esp32-lab/idf-image.yml` records | hard check | `probe (esp32)`/`probe (esp32s3)`/`panel app (esp32s3)` — *The toolchain is the one the tree records*; `lumilang documents` — *The image the manifests pin is the image the record names* | LAB-14 |
| `tools/reqtrace.py check` | an `@req <ID>` marker in code with no matching register entry, or vice versa | hard check | `lumilang documents` — *Requirements must stay traceable* | — |
| `tools/treecheck.py check` | a top-level directory `requirements.yml`'s `trees:` block doesn't classify as ship/support/neither | hard check | `lumilang documents` — *Every tree says whether it ships* | REG-2 |
| `tools/reqidcheck.py check` | two open branches independently allocating the same fresh requirement id (reads every open PR, not just this tree) | hard check | `lumilang documents` — *A requirement id is allocated once, across every open branch* | REG-3 |
| `tools/cibudget.py check` / `measure` | a job timeout above 4 min, a `run:` step with no declared value (`.github/ci-checks.yml`), a step reading a growing set without the shared set, a disabled step with no `until DATE`; `measure`: a job or run over its time budget, read from the last 5 pull-request runs | ratchet (`.github/ci-baseline.json`, only lowers) | `probe logic and board data` — *Job time, scope, declared value and stopgap expiry* (0.2 s); `measure` in `.github/workflows/ci-budget.yml` | CI-23, CI-24 |
| `tools/ciredundant.py check` | a job re-running a step of a job it `needs:` that always runs, on the same commit | hard check | `lumilang documents` — *No job repeats a step of a job it needs* | CI-18 |
| `tools/ci_hosted.py check` | a workflow job whose `runs-on:` holds no `self-hosted` label (a `# hosted-ok: reason` comment excepts one) | hard check | `lumilang documents` — *Every job names a self-hosted pool*; a copy runs in each of the other four repositories | CI-28 |
| `lumilang/glyphcheck.py` | a document naming a glyph/codepoint the active font's fallback chain can't actually draw | hard check | `the OS, booted on a host` — *Every glyph a document names must exist in the face that draws it* | UI-13 |
| `panel/test/lvglcmp/suite.py check` | a document's rendered pixels, or its RAM/instruction cost, drifting from a previously-accepted baseline | ratchet (framebuffer digest + cost figures) | `lvglcmp ratchet (CAP-3)` — *What a document costs against the same screen written by hand* | CAP-3 |
| `tools/memhistory.py check` | the renderer's LVGL pool high water or heap (live, peak) for the example documents moving from `benchmarks/memory-baseline.json` by more than max(16 B, 0.5%): UP (regression), or DOWN when the change under test made the saving and did not record it | ratchet | `the OS, booted on a host` — *What a document costs the renderer, held to its baseline* | CAP-3 |
| `tools/memhistory.py verify` | the baseline and `benchmarks/memory-history.csv` committed apart (no build) | hard check | `probe logic and board data` — *Memory history tests and baseline agreement* | CAP-3 |

## Built, not yet a gate

- **`tools/doccheck.py`** — a word-count ratchet for agent-facing prose
  (`CLAUDE.md`s, `SKILL.md`s, `lumilang/*.md`). Built, no baseline committed,
  not wired into `build.yml` yet. Issue #310 owns landing it for real.
- **`tools/benchcheck.py`** — enforces `MEASURING.md`'s negative-control
  field on committed `benchmarks/*.yml` records. Run by hand when a decision
  leans on a benchmark figure, not itself a CI step — there's no CI job that
  produces a benchmark record for it to gate.

## Adding a gate

Register-first, same as any other change (`CLAUDE.md`). A new `*check.py`
that will run in CI needs: a `check`/`selftest` split (or the `test_*.py`
equivalent), a requirement documenting what it enforces and why, and one row
in the table above.

A step added to `build.yml` also needs a row in `.github/ci-checks.yml` (what it
catches, evidence, cost in seconds, owner, review date; its header says how), or
`cibudget.py check` fails it. A check that loops over `lumilang/examples/*` runs the
shared set instead.
