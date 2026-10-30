/* Touch arbitration - tap over drag over scroll - through render.wasm on lumilang/examples/touch_arbitration:
 * a vertical blind with a tap inside it, a horizontal slider, a tap tile and HA's cover tile in a vertical
 * scroller. Each stroke runs on a fresh panel and every frame is checked: the page's scroll offset, the register's
 * labels (taps, last tap, drag values, the `pressed` flags), the reports and the pressed states after the lift.
 *
 *   node panel/test/test_touch_arbitration.mjs [render.wasm]
 *
 * @req UI-57 @req UI-5
 */
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_touch_arbitration.mjs [render.wasm]\n"
    + "Drives the touch_arbitration example through tap, drag and scroll strokes and checks which one won.");
  process.exit(0);
}
const EX = join(dirname(fileURLToPath(import.meta.url)), "..", "..", "lumilang", "examples", "touch_arbitration");
const DOC = JSON.parse(readFileSync(join(EX, "touch_arbitration.lumi.json"), "utf8"));
const STATE = JSON.parse(readFileSync(join(EX, "touch_arbitration.state.json"), "utf8"));
const { panel, check, fail } = await touchPanels("test_touch_arbitration", process.argv[2]);
const SLOP = 12;   /* 2 mm at the harness's 150 dpi */

/* One stroke: press at `at` (a node's centre, offset), the moves (dx, dy from the press, ms apart), a lift where the
 * last move left the finger. Returns what every frame showed. */
async function run(at, moves, ms = 33) {
  const p = await panel(DOC, "colour", "320x560");
  p.setState(STATE);
  const w0 = p.frame(1000, null, false).w;
  const b = w0[at.node];
  const x0 = Math.round(b.cx + (at.dx || 0)), y0 = Math.round(b.cy + (at.dy || 0));
  const fr = [p.frame(ms, `${x0},${y0},1`)];
  for (const [dx, dy] of moves) fr.push(p.frame(ms, `${x0 + dx},${y0 + dy},1`));
  const [lx, ly] = moves.length ? moves[moves.length - 1] : [0, 0];
  fr.push(p.frame(ms, `${x0 + lx},${y0 + ly},0`));
  fr.push(p.frame(400));   /* the claim ends one timer pass after the lift; an eased snap lands */
  const last = fr[fr.length - 1].w;
  const txt = (f, id) => f.w[id].text;
  return {
    fr, last,
    scrolled: Math.max(...fr.map((f) => f.w.page.scroll_y)),
    scrolledEver: fr.some((f) => f.w.page.scroll_y !== 0),
    taps: Number(last.r_taps.text), lastTap: last.r_last.text,
    blind: Number(last.r_blind.text), h: Number(last.r_h.text), cov: Number(last.r_cov.text),
    heldMid: fr.slice(0, -2).some((f) => txt(f, "r_bon") === "1" || txt(f, "r_hon") === "1"),
    fev: fr.flatMap((f) => f.fev),
    stuck: Object.values(last).filter((r) => (r.state || []).some((s) => s === "pressed" || s === "dragging")).map((r) => r.name),
    heldAfter: last.r_bon.text + last.r_hon.text,
  };
}

const unchanged = (r) => r.blind === STATE.blind && r.h === STATE.h && r.cov === STATE["cov.lvl"];
const tail = (r) => `scroll ${r.scrolled}, taps ${r.taps} (${r.lastTap}), blind ${r.blind}, h ${r.h}, cov ${r.cov}, stuck [${r.stuck}], fev ${JSON.stringify(r.fev.map((e) => e.verb))}`;
/* The lift leaves nothing pressed: no node in `pressed` or `dragging`, the register's flags down. */
const clean = (r) => r.stuck.length === 0 && r.heldAfter === "00";

/* Along an axis: slow (steps under the slop), fast (two long frames apart), a first move past the slop, one under it. */
const along = (ax, sign) => {
  const v = (d) => (ax === "x" ? [d * sign, 0] : [0, d * sign]);
  return {
    slow: [1, 2, 3, 4, 5, 6, 7, 8].map((i) => v(i * 5)),
    fast: [v(30), v(60)],
    "first past the slop": [v(SLOP + 8), v(SLOP + 30), v(SLOP + 45)],
    "first under the slop": [v(4), v(SLOP + 10), v(SLOP + 40)],
    /* a real finger on a slider: out, back most of the way, drifting across the axis by more than the net travel */
    "back and forth, drifting": ax === "x"
      ? [[20 * sign, -2], [45 * sign, -6], [30 * sign, -12], [12 * sign, -18], [6 * sign, -22]]
      : [[2, 20 * sign], [6, 45 * sign], [12, 30 * sign], [18, 12 * sign], [22, 6 * sign]],
  };
};

const DRAGS = [
  { name: "the blind", at: { node: "blind", dy: 40 }, ax: "y", sign: -1, key: "blind" },
  { name: "the blind's stop key", at: { node: "stop" }, ax: "y", sign: -1, key: "blind" },
  { name: "the slider", at: { node: "hdrag", dx: -40 }, ax: "x", sign: 1, key: "h" },
  { name: "HA's cover rail", at: { node: "cov.lvl", dx: -40 }, ax: "x", sign: 1, key: "cov" },
];

/* 1-2. Along the drag's axis, from the drag area and from the tap inside it: the drag writes, the page never scrolls,
 * no tap fires, the finger reads `drag` while it moves and nothing stays pressed. */
for (const d of DRAGS) {
  for (const [how, moves] of Object.entries(along(d.ax, d.sign))) {
    const r = await run(d.at, moves);
    const wrote = r[d.key] !== STATE[d.key === "cov" ? "cov.lvl" : d.key];
    check(wrote && !r.scrolledEver && r.taps === 0 && r.heldMid === (d.key !== "cov") && clean(r),
      `${d.name}, ${how}: the drag writes, the page never scrolls, no tap (${tail(r)})`);
  }
}

/* 3. Across the axis first: a 1-D drag has no claim there - the page scrolls a vertical start off a slider; the
 * blind gives a horizontal start up, and the page cannot scroll sideways: nothing moves. */
for (const d of DRAGS) {
  const moves = d.ax === "x" ? [[2, -(SLOP + 6)], [3, -40], [3, -70]] : [[SLOP + 6, 2], [40, 3], [70, 3]];
  const r = await run(d.at, moves);
  const want = d.ax === "x" ? r.scrolled > 30 : !r.scrolledEver;
  check(want && unchanged(r) && r.taps === 0 && clean(r),
    `${d.name}, a first move across its axis: ${d.ax === "x" ? "the page scrolls" : "nothing moves"}, no write, no tap (${tail(r)})`);
}

/* 4. Plain content and a tap tile, moved: the page scrolls and nothing fires. */
for (const node of ["plain0", "tile"]) {
  const r = await run({ node }, [[0, -6], [0, -20], [0, -50], [0, -80]]);
  check(r.scrolled > 50 && unchanged(r) && r.taps === 0 && clean(r), `${node}, moved up: the page scrolls, no tap, no write (${tail(r)})`);
}

/* 5. Taps without movement, and with a tremor under the slop: the tap fires once, no drag write, no scroll. */
for (const [node, tremor] of [["stop", []], ["stop", [[3, -4], [5, -6]]], ["tile", []], ["tile", [[4, 3]]]]) {
  const r = await run({ node }, tremor);
  check(r.taps === 1 && r.lastTap === node && unchanged(r) && !r.scrolledEver && clean(r),
    `a tap on ${node}${tremor.length ? " with a tremor under the slop" : ""} fires once, no write, no scroll (${tail(r)})`);
}
{
  const r = await run({ node: "cov.head" }, []);
  const taps = r.fev.filter((e) => e.verb === "cov.tap");
  check(taps.length === 1 && unchanged(r) && !r.scrolledEver && clean(r), `a tap on HA's cover head reports cov.tap once, no write (${tail(r)})`);
}

/* 6. A lift in each phase - under the slop, at the claim, mid-scroll - leaves nothing pressed, and the next tap works. */
for (const [what, at, moves] of [
  ["under the slop on the blind", { node: "blind", dy: 40 }, [[0, -4]]],
  ["at the claim on the stop key", { node: "stop" }, [[0, -(SLOP + 2)]]],
  ["mid-scroll from the slider", { node: "hdrag" }, [[0, -(SLOP + 6)], [0, -40]]],
  ["mid-drag on the cover rail", { node: "cov.lvl", dx: -40 }, [[30, 0]]],
]) {
  const p = await panel(DOC, "colour", "320x560");
  p.setState(STATE);
  const w0 = p.frame(1000, null, false).w;
  const b = w0[at.node];
  const x0 = Math.round(b.cx + (at.dx || 0)), y0 = Math.round(b.cy + (at.dy || 0));
  p.frame(33, `${x0},${y0},1`);
  for (const [dx, dy] of moves) p.frame(33, `${x0 + dx},${y0 + dy},1`);
  const [lx, ly] = moves[moves.length - 1];
  p.frame(33, `${x0 + lx},${y0 + ly},0`);
  const after = p.frame(400).w;
  const t = after.tile;
  const ty = Math.round(t.cy), tx = Math.round(t.cx);
  p.frame(33, `${tx},${ty},1`);
  p.frame(33, `${tx},${ty},0`);
  const w = p.frame(400).w;
  const stuck = Object.values(after).filter((r) => (r.state || []).some((s) => s === "pressed" || s === "dragging")).map((r) => r.name);
  check(stuck.length === 0 && after.r_bon.text + after.r_hon.text === "00" && w.r_taps.text === "1" && w.r_last.text === "tile",
    `a lift ${what} leaves nothing pressed and the next tap fires (stuck [${stuck}], taps ${w.r_taps.text} ${w.r_last.text})`);
}

console.log(fail.length ? `\n${fail.length} failed` : "\nall passed");
process.exitCode = fail.length ? 1 : 0;
