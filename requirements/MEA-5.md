# MEA-5 — What each cost-driving document pattern costs is measured per phase on reference documents and held to a baseline

## need

Render cost was traced through real documents (the turntable, the houses, the HA widgets). A real document mixes every pattern, and a figure that moved does not say which pattern moved it: display-fleet#1601 cut a turntable patch by 59 % and nothing recorded which documents it helped. The cost-driving patterns are few and recur: written-out runs, flat and nested repeats, many shapes in a group, many state-reading expressions, point expressions, state-hidden shapes, group and repeat bindings, condition-flipped subtrees, component instances, many widgets, deep nesting, `while` looks, `tick` groups, bound labels, and instruments built of one `shapes` group (a radar's sweep, an attitude dial, needles over ticks), whose per-phase callgrind Ir at the example's size is within 10 % of the example's own (display-fleet#1660). Each needs a small, generated, deterministic reference document at a few sizes, with a defined state, one patch touching the pattern and one not.

## accepts

- `python3 tools/patbench.py list` names every pattern, its sizes and the real documents it was found in; `patbench.py mine DOC...` counts each pattern in real documents. `patbench.py gen OUT` writes the same bytes on every run.
- `patbench.py run` measures every case with rendercost's instruments (`host_render.c --phases`, MEA-3): parse, build, first draw, the touching patch with its frames, the unrelated patch with its frames, and a steady frame, as x86-64 callgrind Ir (labs) and metered wasm32 instructions (CI)
- it also records wasm32 heap, LVGL pool, widget count, nodes and whether the patch rebuilt the screen (`wamr`); every recorded figure is a count or bytes, and two runs agree
- A case whose feature this tree's renderer lacks (nested repeat, `as`) is `skipped`, not measured; any other case whose document the renderer reports ignored or unknown nodes in is `invalid`.
- `benchmarks/pattern-baseline.json` holds the accepted figures; `benchmarks/pattern-history.csv` is appended by `patbench.py record`, never re-sorted (#1606). `patbench.py check` prints every figure past tolerance with the baseline, the current value and the delta: Ir and wasm instructions 1 %, bytes max(16 B, 0.5 %), counts exactly. It warns and passes; `--strict` fails.
- The scheduled `build.yml` run's os-e2e job runs `patbench.py check --tiers meter,wamr` on the module it built (45 s at four jobs, 75 s at one, measured in a lab); a pull request does not run it, because os-e2e is already over CI-12 and runners have no valgrind for the Ir tier.
- Positive control: run at #1601's parent and at #1601, the suite moves only `points_expr` and `hidden_shapes` (touching patch -5 to -26 %, unrelated patch -14 to -47 % Ir) and none of the other 13 patterns; two runs of one tree agree on all 900 integer figures.

## note

Measured on the host tiers only: an instruction is not a cycle and no figure
here is a board time (MEA-1). Wall time is not recorded. The touching patch's
figure includes the 30 frames after it, so a `tick` group's patch is its frames.
