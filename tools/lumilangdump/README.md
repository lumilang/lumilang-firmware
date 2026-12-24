# lumilangdump - the tree dump's internal layout judgements (UI-65)

Internal tooling, outside the lumilang/ and panel/ products. `lumilangdump.c` sets
`lumilang_dump_extra_fn` (lumilang/include/lumilang_dump.h) from a constructor, so every
non-template node of the shipped dump (`lumilang/TREEDUMP.md`: `@@W`/`@@TW`, and
`--dump`'s JSON) gains these keys - each omitted where it does not apply:

| key | meaning |
|---|---|
| `clip` | `[dx, dy]` px the node's box exceeds its parent's (0 inside a scrollable parent) |
| `starved` | a `fill` axis (the record's grow weight) resolved to 0 px |
| `off` | part of the box is outside the panel (not inside a scrollable ancestor) |
| `grab` | `[x, y, w, h]`: the box a press actually lands in, grown by `zone.pad` |
| `glyph_gap` | the text's characters the owning label's font cannot draw |
| `layer_bytes` | bytes of the ARGB layer a transformed node is drawn through, allocated whole: its box and 5 px a side, 4 bytes a pixel (#1173) |

Linked by: the QEMU image and bench images (`CONFIG_PANEL_DEBUG_DUMP`), the
host harness and render_harness with `--lumilangdump`, and render-debug.wasm
(`wasmsim.py build --debug`; built and tested in CI, never uploaded or published).
`python3 tools/lumilangdump/test_lumilangdump.py` holds UI-65's accepts (`--records`: on the records-only build, whose
record rows carry their parent row's box, a scrolling record above them, a starved flex weight and a scaled look's layer).
