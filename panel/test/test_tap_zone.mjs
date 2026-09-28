/* Grab areas through render.wasm's resident instance, real LVGL and touch
 * samples at 150 dpi (4 mm is 24 px, 1 mm 6 px): a small key takes a tap a
 * finger's width round it, across rows and past its row's box; the nearest
 * centre wins where grab areas overlap; a drawn box always wins; `zone.pad`
 * replaces the default and 0 turns it off; a thin drag track's pad reaches
 * past its parent. @req UI-64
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
const key = (id, zone) => ({ type: "box", id, width: "4mm", height: "4mm", style: { background_color: "surface_2" },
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

async function thinTrack() {
  const track = { type: "box", id: "vol", width: 200, height: "3mm", padding: 0, style: { background_color: "surface_2" },
    drag: { x: { set: "vol", min: 0, max: 100, step: 1 } }, on: { drag_end: "vol.set" } };
  const p = await panel(doc({ type: "col", padding: 40, children: [{ type: "row", id: "hug", width: "hug", children: [track] }] }));
  p.setState({ vol: 10 });
  const t = p.frame(1000, null, false).w.vol;
  const y = t.y - 6;
  const f = [p.frame(50, `${t.x + 40},${y},1`), p.frame(50, `${t.x + 80},${y},1`), p.frame(50, `${t.x + 80},${y},0`)];
  const r = f.flatMap((x) => x.fev).map((e) => e.verb).join(",");
  check(r === "vol.set", `a press 1 mm above a 3 mm track, outside the row that hugs it, drags it (${r})`);
}

for (const t of [keypad, explicitPads, thinTrack]) await t();
console.log(`UI-64 tap zones: ${fail.length} failure(s)`);
process.exit(fail.length ? 1 : 0);
