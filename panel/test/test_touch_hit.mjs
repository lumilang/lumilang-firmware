/* Which node a press reaches, through render.wasm: a node competes only where it is drawn (clipped by every ancestor).
 *
 *   node panel/test/test_touch_hit.mjs [render.wasm]
 *
 * @req UI-64
 */
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_touch_hit.mjs [render.wasm]\nChecks that a press reaches the visible node, not a clipped-out part of another.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_touch_hit", process.argv[2]);

const tapDoc = (id) => ({ type: "button", id, text: id, width: 200, height: 60, on: { tap: { emit: `${id}.tap` } } });
const CLIP = { lumilang: 1, id: "taps", root: { type: "col", gap: 0, padding: 0, children: [
  tapDoc("a"),
  { type: "box", id: "b", width: 200, height: 60, children: [{ ...tapDoc("c"), width: 60, at: [50, 0] }] },
  { type: "col", id: "list", width: 200, height: 80, scroll: "y", children: [tapDoc("i0"), tapDoc("i1"), tapDoc("i2")] },
  { ...tapDoc("d"), height: 50 }] } };

/* A tap at (x, y): down, held, up; the verbs the reports carried. */
function tap(p, x, y) {
  const fev = [];
  for (let i = 0; i < 4; i++) fev.push(...p.frame(33, `${x},${y},1`).fev);
  fev.push(...p.frame(33, `${x},${y},0`).fev);
  for (let i = 0; i < 3; i++) fev.push(...p.frame(33).fev);
  return fev.map((e) => e.verb).join(",");
}

{
  const p = await panel(CLIP, "colour", "480x320");
  const w = p.frame(1000, null, false).w;
  const box = (id) => ({ x: Math.round(w[id].cx - w[id].w / 2), y: Math.round(w[id].cy - w[id].h / 2), w: w[id].w, h: w[id].h });
  const A = box("a"), B = box("b"), L = box("list"), D = box("d");
  const cx = (r) => r.x + (r.w >> 1);
  let got = tap(p, cx(A), B.y - 8);
  check(got === "a.tap", `a press on A, 8 px above the box whose button hangs out of it, reaches A (${got || "nothing"})`);
  got = tap(p, cx(D) - 90, L.y + L.h + 8);
  check(got === "d.tap", `a press on D, below a list whose scrolled-out item is under the finger, reaches D (${got || "nothing"})`);
  got = tap(p, cx(L), L.y + 10);
  check(got === "i0.tap", `a press on a visible list item still reaches it (${got || "nothing"})`);
  got = tap(p, cx(B), B.y + 30);
  check(got === "c.tap", `a press on the visible part of the hanging button reaches it (${got || "nothing"})`);
}

console.log(fail.length ? `\n${fail.length} failed` : "\nall passed");
process.exitCode = fail.length ? 1 : 0;
