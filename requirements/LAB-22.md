# LAB-22 — espsim click taps a widget where LVGL's hit test can reach it

## need

`espsim click` tapped the centre of a widget's whole box. LVGL's hit
test never reaches a child outside its parent, so a button overflowing
its column took a tap on the screen instead: sonos-remote's `btn_play`
at aa9ff8ac, read as a renderer defect for weeks (#562).

## accepts

- `python3 panel/test/test_espsim_aim.py`: on sonos-remote's tree recorded at aa9ff8ac, `click btn_play` taps inside every ancestor's box, and a widget wholly outside its parents is refused rather than tapped.
- `espsim tree` prints the same point `click` taps, `- [clipped]` where there is none.
- Full lab, sonos-remote booted: `espsim click btn_play` is followed by `@@VERB {"v":"play"}`.
