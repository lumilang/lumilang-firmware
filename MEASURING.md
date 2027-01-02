# Measuring

What has to be written down beside a number before a decision may rest on it.

Nothing in this tree has been wrecked by a wrong measurement. The failures that
keep happening are quieter: a careful measurement recorded as a bare integer,
quoted weeks later by somebody who could not know what it counted; and a
measurement that passed cleanly while measuring nothing at all. Neither looks
like a defect at any point. The number does not decay — the premise underneath
it does, silently, and the number goes on reading as true.

So this file is not about measuring better. It is about what a number has to
carry with it so that the next person can tell whether it still means anything,
and can disagree with it if it does not.

That second half is the part worth stating first. **A benchmark record is
evidence, not a fact.** Every figure in this tree was produced by somebody who
made choices — what to include, what to hold still, what to leave alone — and
any of those choices can turn out to have been wrong. A record that presents a
bare figure invites belief. A record that states its own error sources invites
the thing that is actually wanted, which is a later reader who can look at it
and say *no, that measured the stub*. The register already asks for this
elsewhere, of a probe session: that "the outcome is stated as a verdict a later
reader can disagree with". A benchmark is held to the same bar.

## Two ways a number goes bad

They need separating, because they are answered by different fields and caught
by different means.

**Stale** — correct when taken, invalidated later by something that moved
underneath it: a toolchain, a target, an `sdkconfig` key, a source tree that
merged. Nothing errors. The figure is simply about a world that no longer
exists. This is answered by `invalidated_by` and, where it is affordable, by
`rederived_by`.

**Wrong when taken** — the measurement never measured what it claimed. It
passed. It produced a plausible number. The thing under test was not there, or
was not the thing. This is answered by `negative_control` and by the `doubt`
block, and it is the more dangerous of the two because re-running it faithfully
reproduces the error.

The rest of this file argues from cases in this repository. None of them is
somebody's carelessness; several of them are the opposite, and the ones that
were caught were caught by controls their authors chose to run.

## Case one: WAMR costs 296 KB, or 170 KB, or 63 KB

The WebAssembly runtime's size is the number this project has leaned on
hardest, and there are four figures for it in the tree. None is a mistake. No
two are the same measurement.

| figure | where it is written | target | what it counts | what it was taken on |
|---:|---|---|---|---|
| **296,368 B** | `PLG-12` `costs.measured_runtime_flash_c3_bytes`, quoted by `PLG-14` and `PLG-27` as "about 296 KB" | esp32c3 | "the runtime's flash cost" — a whole-image delta | "Measured 2026-09-02, on the bench and under QEMU". No IDF version, no sdkconfig, no plugin set. |
| **220,368 B** | `PLG-12` `costs.measured_runtime_flash_s3_bytes` | esp32s3 | the same delta | the same sentence |
| **170,753 B** | `plugin/costs.json`, written by `5b9a082a` | esp32s3 | `libcap_wasm.a` (1,061) + `libespressif__wasm-micro-runtime.a` (169,692), summed — **own archives**, not the closure | esp32s3, `-Og`, 16 MB, with the whole capability base forced into the link by one `-Wl,--undefined=` per exposed symbol |
| **63,346 B** archive / **90,912 B** image delta | no-WASM RAM study, 2026-09-03 | esp32c3 | the WAMR archive alone; and the image delta of adding `calculator-wasm` to `{launcher, calculator}` | tinylab, ESP-IDF `v5.5.5-585-gfd0b33dfda0`, tree at `84fb494`, `panel/sdkconfig.qemu`, `-Os`, `PANEL_SIM=1` |

Two of these can be reconciled. On the S3, 170,753 is a sum of archives and
220,368 is an image delta; the ~50 KB between them is what the runtime drags in
that nothing else did. That is a **boundary** difference, and it is visible only
because `5b9a082a` happened to name the two archives it added up. Had it written
`"bytes": 170753` and nothing else — which is what the file it wrote records —
the two figures would simply disagree.

The other two cannot be reconciled, and that is the finding. 296,368 and 90,912
are both esp32c3, both described as the cost of adding the runtime, and they
differ by a factor of 3.3. Plausible explanations exist — a different
optimisation level, a different WAMR feature set in a different `sdkconfig`, a
different base set, the `--undefined` root-forcing changing what `--gc-sections`
keeps — and **none of them can be chosen from what is written down**. The lab
that produced the smaller figure says so itself, under "what I could not
measure": *"A figure measured at a different optimisation level, on a different
target, or against the pre-merge `plugin-host/` would differ; I cannot reconcile
them without knowing which."*

This matters because a product decision is standing on the largest of them.
`PLG-27` retires the mirrored A/B partition table on the 4 MB board, and its
argument is arithmetic: the app slot is 2,031,616 B, the application is
1,583,008 B, so the plugin budget is 448,608 B — and "PLG-12 puts WAMR at about
296 KB, which is two thirds of that before a single module loads". At 296 KB
that is decisive. At 90,912 B it is a fifth of the budget and the argument does
not survive contact.

**This is not a claim that PLG-27 is wrong.** It is very likely right, and
`PLG-12`'s note is one of the most careful in the register. The claim is that
nobody reading the register can adjudicate it, and being unable to adjudicate is
operationally the same as not knowing. A doctrine in force would not have
produced a better measurement here. It would have produced two records that
could be held against each other — and a `PLG-27` that cited the record rather
than the figure, so that the disagreement was resolvable instead of merely
visible.

## Case two: numbers that outlived the tree they were taken in

This is the stale mode, and it is the commonest one here.

`plugin/costs.json` records `closure_base.image_bytes: 536512` for esp32c3, with
`"measured": "linked in one shared build directory"`. That was true of the
pre-merge `plugin-host/` application. The base panel measures 1,098,064 B today.
The file is stale by roughly a factor of two and nothing noticed, because there
is nothing in it that could have gone red: no date, no tree, no target beyond
the key it is filed under, and — the important omission — no statement of what
change would make it false. `PLG-15`'s `185,332 bytes of internal RAM free on
the C3` is the same number from the same era with the same problem.

The consequence reached the store. `plugin/plugins/calculator/plugin.json` still
tells a plugin author, in its provenance note, that because the calculator asks
for no capabilities "its image carries no lwIP and no mbedTLS — which is the
sharing claim in PLG-1 as a number you can weigh". The composed panel today
links `liblwip.a` (96,047 B), `libmbedtls.a` (98,164), `libmbedcrypto.a`
(87,998) and the rest **with no plugins at all**; adding a
network-heavy plugin (a TV remote, since removed) grows lwIP by 770 bytes and *shrinks* mbedcrypto by 32.
The manifest was true when written, is false now, and reads identically in both
states.

A measurement that cannot go red is a claim about the past wearing the tense of
the present.

The same holds before a number exists. A benchmark or study of a feature runs
only once it is on `main` (2026-11-07): an open PR's head can still change,
and so can the guide it is judged against. Check `git log origin/main` first;
if the feature is not there, say so and wait. A branch point is measured
once: its baseline (binaries, picture hashes, tables) is saved where later
agents read it, and briefs name that path instead of re-measuring it
(2026-11-11).

## Case three: a default that four commits mistook for a decision

The 64 KB LVGL pool was cited across a whole session as the ceiling on widgets
per screen — `CAP-1` still carries `widgets_at_64kb: 88` in its `costs`. It was
never chosen. `CONFIG_LV_MEM_SIZE_KILOBYTES` did not appear in
`panel/sdkconfig.defaults` at all until `19d22104`; 64 is LVGL's own Kconfig
default, inherited the way you inherit a compiler's warning level.

What followed is what happens when a default is mistaken for a measurement:
`73587e58` tripled the pool to 192 KB, `bb0f44e9` found that a static 192 KB
slab does not fit the real target's internal DRAM, and `c8505ed6` corrected the
record to 128 KB. Four commits chasing one number nobody had ever taken — and
then `eb155aeb` took it: a sweep of the pool against the busiest state this panel
can be driven into puts what ships at 96 KB (`CAP-1`).

This is why `how` is a required field and why it must be an executable recipe
rather than a source. "It is 64 KB" and "we ran this and got 64 KB" look the
same on the page and are opposite claims. The second can be re-run; the first is
a rumour with a unit attached.

## Case four: three passes that measured nothing

The "wrong when taken" mode, three times in one session, on three different
mechanisms. All three passed. None measured what it claimed. Two of the three
were caught **only** because somebody ran a deliberately broken control first.

**Seventy-two bytes of Wi-Fi.** The esp32c3 rows in `no-wasm-tight-ram.md` come
from a `PANEL_SIM=1` build, because `plugc build --target esp32c3` forces it —
the C3 is the QEMU bench and the panel does not compile for real C3 hardware. In
that link, `libesp_wifi.a` is **72 bytes**. Taken at face value that is a
spectacular finding: the network stack costs nothing. It means the opposite. The
driver was not linked, and any conclusion from those rows about what the network
costs on a C3 would have inverted. That report says so, in bold, which is why it
is a good report and not a disaster — but it says so in prose a person has to
read, and nothing structural distinguishes "we measured the Wi-Fi driver and it
is negligible" from "the Wi-Fi driver was not there to measure".

**The replayed compile command.** Two cheap single-TU checks were used to verify
a change on the TLS path, and both were abandoned as unsound. One split
`compile_commands.json`'s command on whitespace and mangled
`-DMBEDTLS_CONFIG_FILE`; the other reused a stored command that predated the
`esp_timer.h` include and carried stale copies of `cap_https.h` and `cap_tcp.h`.
Both reported clean. Both were caught by their own controls rather than by
inspection: *a reconstruction whose baseline fails is worth nothing, which is
what the baseline was for.*

**The configuration that was never applied.** Compiling the `#else` arm of the
PSRAM path needed an `esp32s3` build with `CONFIG_SPIRAM=n`. Passing it through
`SDKCONFIG_DEFAULTS` reported a clean build — but `panel/sdkconfig` already
existed from an earlier build and wins outright over `SDKCONFIG_DEFAULTS`, so
SPIRAM stayed on and the arm was never compiled. **Only the deliberately-broken
variant revealed it, by also building clean.** The fix was to pin `-DSDKCONFIG`
and assert on `CONFIG_SPIRAM`'s absence from the *generated* `sdkconfig.h` —
checking what was compiled rather than what was asked for.

The pattern this tree already has for the honest reporting of the first case is
`tools/idfcheck.py`, whose exit codes are **0 they agree, 1 they do not, 2 the
question could not be asked**, with the comment that 2 is deliberately not 0
because "I could not check" and "I checked and it is fine" are different answers
and CI should be able to tell them apart. A benchmark record needs the same
three-valued honesty, in a field rather than in a paragraph.

## The record

Every number a decision leans on gets a record: a YAML file in `benchmarks/`,
one per measurement. `benchmarks/TEMPLATE.yml` is the skeleton with every field
present and a placeholder in each, so that omitting one is a visible hole rather
than a silent absence. `benchmarks/wasm-closure-esp32c3.yml` is a filled-in one,
and it is deliberately the number that went wrong.

| field | what it says | the case it answers |
|---|---|---|
| `why` | the question this was taken to answer, and the decision waiting on it | a number without its premise is arithmetic somebody did once |
| `measured` / `unit` | the quantity | — |
| `boundary` | own archive or transitive closure; flash or static DRAM; peak or retained; what is deliberately excluded | one: the S3's 50 KB |
| `outcome` / `value` | the figure, **or** an explicit `could-not-measure` with the reason | four: 72 bytes |
| `baseline` | what it is a delta against, or `none:` with why it is an absolute | one: two of the four figures are deltas that do not say against what |
| `where` | host, target, toolchain, tree, config — and which of those were asserted from the build's own output | one and four |
| `how` | the exact commands, runnable by somebody else | three |
| `negative_control` | how the harness was shown able to fail, before this pass was believed | four, all of it |
| `doubt` | confidence, what was assumed, what was not controlled, what could make this wrong | the whole "evidence, not fact" argument |
| `invalidated_by` | what change makes this false | two |
| `rederived_by` | the command that re-derives it, or `none:` with why not | two |
| `committed_because` | why this record earned a place in the repository | below |
| `cites` | the requirement ids this number decides or contradicts | one: `PLG-27` |
| `artifacts` | where the raw output lives, which may be outside this tree | — |

Six of them need arguing.

### `boundary`

Case one is the whole argument. "The runtime costs X" is not a measurement until
it says whether X is the archive, the archive plus what it drags in, or the
difference between two linked images; and whether X is flash, static DRAM, heap
at peak, or heap retained. Three of the four WAMR figures are the same kind of
quantity measured at three different boundaries, and one is a different kind
entirely.

The test for whether the field is done: could a reader who disagrees with the
number reproduce the *disagreement*? If they would first have to guess what you
counted, it is not done.

### `outcome`, and why zero is not an answer

`value` may be absent. What may not be absent is the reason. A record carries
either `outcome: measured` with a figure, or `outcome: could-not-measure` with
`unmeasurable_because:` saying what was in the way. A record with neither is
rejected by the checker rather than read as zero.

Note what the rule actually buys: it does not stop you measuring a stub. It
stops the stub's output travelling as if it were a measurement. `where.asserted`
exists for the same reason and is the generalisation of the `SDKCONFIG_DEFAULTS`
case — say which configuration claims were read back out of the artefact the
build produced rather than out of the flags you passed.
`panel/sdkconfig.defaults` sets `CONFIG_SPIRAM_MODE_OCT=y` on a part that has no
such symbol, and the build prints a warning and carries on.

### `doubt`

This is the field that makes the record evidence rather than a fact, and it has
four parts because they fail differently.

`confidence` is a verdict — `high`, `medium` or `low` — followed by the reason
for it. It is not a mood. It is the author saying how hard this would be to
overturn, so a later reader knows whether to re-run it or to argue with it.

`assumed` is what was taken as given without checking. `not_controlled` is what
was known to vary and was left varying anyway. `error_sources` is the one that
matters most: **what could make this number wrong, as opposed to stale.** The
author is better placed than anyone to write it, and least motivated to, which
is exactly why it is a required field with a placeholder the checker refuses.

Case four is the standing argument. Every one of those three would have been
honestly served by an `error_sources` line naming the mechanism — the build was
`PANEL_SIM`, the command was replayed rather than re-derived, the config was
requested rather than asserted — and in two of the three the author found the
mechanism anyway, by running a control.

### `negative_control`

**A harness must be shown able to fail before a pass from it counts.**

A green result from a harness nobody has seen go red is not evidence; it is the
absence of evidence, formatted like evidence. This is not a theoretical
position. Two of case four's three were caught by nothing else, and the third —
the `SDKCONFIG_DEFAULTS` build — is the sharpest, because the control *also*
built clean and that was the entire signal.

The field takes a sentence saying what was broken on purpose and what the
harness said when it was. The bar is deliberately low. For a size measurement it
is usually enough to link the set without the thing and confirm the figure
moves; for a checker, that a malformed input is refused; for a test, that the
assertion fails when the behaviour is removed. What is not acceptable is
skipping it, because "obviously it would have failed" is precisely what all
three of those passes also looked like.

### `committed_because`, and where a record lives

**Benchmarks are primarily for research.** Notes outside this repository are where they belong by
default: a lab session takes hundreds of readings and most of them are notes to
self, answering a question that will be closed by the end of the afternoon.
Nothing here asks for those to be filed.

Research is committed into this repository when **a decision rests on the number
and will later have to be defended.** That is the trigger, and it is a sharper
one than "a requirement mentions it": the moment a figure stops being a note to
self is the moment somebody else's decision starts leaning on it. From then on
the question "how do you know?" has a second asker, and the answer has to
survive without its author in the room.

So `committed_because` is a field rather than a habit. It says which decision
made this record worth keeping. If it cannot be written, the record probably
belongs in such notes and this is the check that surfaces that.

What is committed is the **record** — the small structured file. The long-form
report, the raw `idf.py size-components` dumps, the corpus scripts may stay
outside the tree, and `artifacts:` is where the record says where. This
repository is public and serves the store from GitHub Pages; wholesale import of
lab notebooks is a disclosure question, not a filing one.

### `cites`, and citing the record rather than the figure

This repository already traces `@req` in both directions, which is what makes a
requirement retractable: `reqtrace impact <ID>` names everything that exists
only because of it. A cited number needs the same property. `cites: [PLG-27]` is
what turns "somebody should check whether this affects anything" into a list.

The obligation runs the other way too, and case one is why. `PLG-27` quotes
"about 296 KB" with no link to how it was measured — so when a later lab found
90,912 B, there was nothing to hold the two against. **A requirement quoting a
number should name the record it came from**, not just the figure. With a record
named, the disagreement is resolvable: two boundaries, two configs, two dates,
and an argument that can be settled. Without one it is two integers and a shrug.

## Checking

`python3 tools/benchcheck.py check` reads every record in `benchmarks/` and
fails one that omits a required field, leaves a `TEMPLATE.yml` placeholder in
place, carries no `value` without saying it could not be measured, opens
`confidence` with something outside the vocabulary, answers `baseline` or
`rederived_by` with a bare `none` and no reason, or `cites` a requirement id
that `requirements.yml` does not define.

Its exit codes copy `idfcheck`'s for the reason `idfcheck` gives: **0** every
record is well-formed, **1** at least one is not, **2** the question could not be
asked — no `benchmarks/` directory, no register to resolve `cites` against. 2 is
not 0.

What it cannot check is whether the fields are *true*. It cannot tell a real
`boundary` from a plausible sentence, cannot tell whether the `negative_control`
was actually run, and cannot tell an honest `error_sources` from an empty
gesture. That is not a defect for a better checker to fix later; the fields are
prose because the failures they answer are judgements. The checker's job is to
make the omission of a judgement impossible to do by accident, and it does not
pretend to more.

## The benchmark set: what a CPU proof of a LumiLang change runs

`tools/lvbase.py`'s band (the empty document, every sixth corpus document and three controls: 96 documents) is a systematic
sample of the corpus and measures a static frame. `tools/benchset.py` holds a chosen set instead, in two tiers, in the files
`benchmarks/bench-set/quick.txt` (23 documents) and `benchmarks/bench-set/benchmark.txt` (43; it contains the quick tier), one
document path a line, `EMPTY` the empty document. The band and the gate are not changed by it; which one a proof uses is
decided apart from this tool, and a tool that sums over "the benchmark set" reads these two files.

```
python3 tools/benchset.py bench --tier quick --out base.json    # at the base tree
python3 tools/benchset.py bench --tier quick --base base.json   # at the head: every slower row, in Ir and in its share of the row
```

`--tree DIR` measures another checkout (build it first: `bench --build`), `--no-motion`, `--no-wasm` and `--no-variants`
leave out the tier-2 build's drag and scroll steps, the wasm32 heap and the run-mode rows.

**What a row is.** Callgrind Ir [host, 480x480, lumen-dark, the band's own native render, measured environment and path map] of
the render harness' `--phases` stages: `build`, `draw` (the first full refresh), `intro` (the 30 frames after it, 33 ms apart),
`patch` (one scalar state key changed: the band's pick, or for a document with no state file a key it reads, set to 1 or 40,
whichever draws pixels), `settle` (the 30 frames after the patch) and `steady` (one idle frame; it draws no pixel unless the
document animates, and the report names an idle frame that drew). On the documents that move, the tier-2 host renderer
adds `drag_step` (one finger move of a 12-frame drag along the node's axis, `--drag-xy`) and `sweep_step` (one 24 px step of a
scroller's whole range, `--sweep`, the frame that shows the start taken off), and the phases run itself gives `anim_step` (an
`intro` frame that drew) and `ease_step` (a `settle` frame that drew). An Ir count divided by 2,500,000 is a proto frame. Each
document's wasm32 LumiLang heap plus LVGL pool after the build, after the first draw and at the peak through the patch and its
settle frames is measured too, and a run mode (density 2, the e-paper face) of the documents that run the most Ir in code the
plain run does not is a row `document@density2` or `document@epaper`. The tier-2 build's two figures are not the native
render's: the steps are compared with themselves, never with a phase.

**How the set is chosen** (`profile`, `select`, `variants`; the data is not in the tree). `profile` runs every corpus
document at main under callgrind with `--dump-before=ph_*`, so each phase's self Ir per function is kept. `select` is a greedy
weighted set cover. The elements: every (phase, function) holding at least 2 % (quick) or 0.5 % (benchmark) of the corpus' Ir
in that phase, wanted in more documents the larger its share (up to 2 and 4); and every feature of the format the table
`FEATURES` names (gradients by shape, fill patterns, grain, glow, shadow, arcs, images, faces, the 3D scene, shapes groups, line,
polygon, polyline and path, repeat, components, scale, masks and clips, see-through layers, rotate, scroll, drag, ease, state
looks, cache, borders, layout, bindings, flow routes) and the motion the render showed (a drag or a sweep that draws, an ease,
an animation). A document touches a function when it spends at least 0.5 % of a phase's Ir (and 2,000 Ir) in it. It starts
with the documents that are always in: `EMPTY`, the panel's shipped screens (`panel/main/screens`, `lumilang/home.lumi.json`) and
the heaviest document of each phase (two in the benchmark tier); each step takes the document with the most uncovered weight, a
cheaper document winning a tie; a function no document spends a share of its phase in goes to the document that holds the most
of it. Generated fuzz seeds are never chosen. The benchmark tier contains the quick tier and three documents (`--also`) that
the replays below asked for twice. `selection.json` holds the reason each document is in, the features and the share of the
corpus' Ir each tier touches; `spec.json` the patches, the gestures and the run modes. To choose again after a change that
moves what the corpus runs: `profile` at the new main, `select`, `variants`.

**What it can and cannot see** (`replay`, `validate`). `replay` measures the corpus at each commit of a list in one worktree;
`validate` takes base and head pairs of such files (or lvbase band files) and, for each change, compares the corpus' summed Ir change per phase
with what a tier predicts and counts which slower corpus rows the tier shows. Two predictions are made: `nearest` (every
document takes the relative change of the tier document most like it in that phase's function profile) and `paths` (each
function's relative change over the tier documents that run it is applied to every document's own Ir in that function, Ir
gained in functions with no ratio counted as replacing Ir lost in functions that fell). A corpus row is slower when it rose by
more than 0.05 % of itself and 500 Ir. The figures of the 25 replayed changes are in the pull request that added the tool. A
change that moves a path no tier document runs is not seen: a tier is a chosen sample and says so, and a change that makes some
documents faster and others slower through one function is the hardest for it.
