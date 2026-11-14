/* Grab areas through render.wasm's resident instance, real LVGL and touch
 * samples at 150 dpi (4 mm is 24 px, 1 mm 6 px): a small key takes a tap a
 * finger's width round it, across rows and past its row's box; the nearest
 * centre wins where grab areas overlap; a drawn box always wins; `zone.pad`
 * replaces the default and 0 turns it off; a thin drag track's pad reaches
 * past its parent; a key drawn over a drag takes a tap, hands a moving press to the drag, and a drag crossing it stays the drag's. @req UI-64 @req UI-57
 *
 *   node panel/test/test_tap_zone.mjs [render.wasm]
 */
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_tap_zone.mjs [render.wasm]\n"
    + "Taps round small keys through render.wasm's resident instance and checks which one fires.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_tap_zone", process.argv[2]);
const doc = (root) => ({ lumilang: 1, id: "zones", root });
const key = (id, zone) => ({ type: "box", id, width: "4mm", height: "4mm", style: { "background-color": "surface-2" },
  on: { tap: `${id}.tap` }, ...(zone ? { zone } : {}) });
const row = (ids) => ({ type: "row", id: `r_${ids[0]}`, width: "hug", gap: "2mm", children: ids.map((id) => key(id)) });

/* The verbs one tap at (x, y) reports. */
function tapAt(p, x, y) {
  const at = `${Math.round(x)},${Math.round(y)}`;
  return [p.frame(50, `${at},1`), p.frame(120, `${at},0`)].flatMap((f) => f.fev).map((e) => e.verb).join(",");
}

async function keypad() {
  const p = await panel(doc({ type: "col", padding: 40, gap: "2mm", children: [row(["k1", "k2", "k3"]), row(["k4", "k5", "k6"])] }));
  const w = p.frame(1000, null, false).w;
  const k1 = w.k1, k2 = w.k2, k5 = w.k5;
  check(tapAt(p, k1.x - 6, k1.y + 12) === "k1.tap", "a tap 1 mm left of a 4 mm key, past its row's box, fires it");
  check(tapAt(p, k1.x - 24, k1.y + 12) === "", "one 4 mm off fires nothing");
  const bottom = k2.y + k2.h - 1;
  check(tapAt(p, k2.x + 12, bottom + 4) === "k2.tap", "in the gap between rows, nearer the upper key's centre: the upper key");
  check(tapAt(p, k2.x + 12, bottom + 9) === "k5.tap", `nearer the lower key's centre: the lower key, across rows (${k5.y})`);
  check(tapAt(p, k1.x + k1.w - 2, k1.y + 12) === "k1.tap", "a tap on a key's own box fires it, inside a neighbour's grab area");
}

async function explicitPads() {
  const p = await panel(doc({ type: "row", padding: 40, gap: "10mm", children: [key("none", { pad: 0 }), key("wide", { pad: "4mm" })] }));
  const w = p.frame(1000, null, false).w;
  check(tapAt(p, w.none.x - 6, w.none.y + 12) === "", "`zone.pad: 0` keeps a key to its box");
  check(tapAt(p, w.wide.x + w.wide.w + 18, w.wide.y + 12) === "wide.tap", "`zone.pad: 4mm` reaches 3 mm past the box, beyond the default");
}

/* A key with only a `hold` answers a press as a tap does: its grab area reaches past its box, so a long press 1 mm outside holds it. */
async function holdOnlyKey() {
  const holder = { type: "box", id: "held", width: "4mm", height: "4mm", style: { "background-color": "surface-2" }, on: { hold: "held.hold" } };
  const screen = await panel(doc({ type: "col", padding: 40, children: [holder] }));
  const box = screen.frame(1000, null, false).w.held;
  const at = `${Math.round(box.x - 6)},${Math.round(box.y + 12)}`;
  const verbs = [screen.frame(50, `${at},1`), screen.frame(700, `${at},1`), screen.frame(50, `${at},0`)].flatMap((frame) => frame.fev).map((e) => e.verb).join(",");
  check(verbs === "held.hold", `a long press 1 mm left of a key with only a hold fires its hold (${verbs})`);
}

async function thinTrack() {
  const track = { type: "box", id: "vol", width: 200, height: "3mm", padding: 0, style: { "background-color": "surface-2" },
    drag: { x: { set: "vol", min: 0, max: 100, step: 1 } }, on: { "drag-end": "vol.set" } };
  const p = await panel(doc({ type: "col", padding: 40, children: [{ type: "row", id: "hug", width: "hug", children: [track] }] }));
  p.setState({ vol: 10 });
  const t = p.frame(1000, null, false).w.vol;
  const y = t.y - 6;
  const f = [p.frame(50, `${t.x + 40},${y},1`), p.frame(50, `${t.x + 80},${y},1`), p.frame(50, `${t.x + 80},${y},0`)];
  const r = f.flatMap((x) => x.fev).map((e) => e.verb).join(",");
  check(r === "vol.set", `a press 1 mm above a 3 mm track, outside the row that hugs it, drags it (${r})`);
}

/* The verbs of a press at (x, y) held through `moves` (dx from the press), then lifted. */
async function pressed(layout, x, y, moves) {
  const screen = await panel(layout);
  screen.setState({ vol: 10 });
  screen.frame(1000, null, false);
  const at = (dx, down) => `${x + dx},${y},${down}`;
  const frames = [screen.frame(50, at(0, 1)), ...moves.map((dx) => screen.frame(50, at(dx, 1))), screen.frame(120, at(moves.at(-1) ?? 0, 0)), screen.frame(400)];
  return frames.flatMap((frame) => frame.fev).map((e) => (e.value === undefined ? e.verb : `${e.verb}:${e.value}`)).join(",");
}

async function keyOverDrag() {
  const track = { type: "box", id: "vol", width: 220, height: "12mm", padding: 0, style: { "background-color": "surface-2" },
    drag: { x: { set: "vol", min: 0, max: 100, step: 1 } }, on: { "drag-end": "vol.set" } };
  const keyOver = { type: "box", id: "over", at: { x: 60, y: 36 }, width: "8mm", height: "8mm", style: { "background-color": "accent" }, on: { tap: "over.tap" } };
  const layout = doc({ type: "box", id: "stage", padding: 40, width: 300, height: 120, children: [track, keyOver] });
  const widgets = (await panel(layout)).frame(1000, null, false).w;
  const x = Math.round(widgets.over.cx), y = Math.round(widgets.over.cy);
  check(x > widgets.vol.x && x < widgets.vol.x + widgets.vol.w && y > widgets.vol.y && y < widgets.vol.y + widgets.vol.h, "the key's centre lies on the track");
  check(await pressed(layout, x, y, []) === "over.tap", "a press on the key held still is the key's tap");
  const moved = await pressed(layout, x, y, [30, 80]);
  check(moved === "vol.set:96", `a press on the key moved along the track is the track's drag, not the key's tap (${moved})`);
  const start = Math.round(widgets.vol.x + 8);
  check(start + 24 < widgets.over.x, "the crossing press starts on the track, clear of the key's grab area");
  const crossed = await pressed(layout, start, y, [x - start, widgets.over.x + widgets.over.w + 24 - start]);
  check(/^vol\.set:\d+$/.test(crossed), `a drag that starts on the track and crosses the key stays the track's, no tap (${crossed})`);
}

for (const scenario of [keypad, explicitPads, holdOnlyKey, thinTrack, keyOverDrag]) await scenario();
console.log(`UI-64 tap zones: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
