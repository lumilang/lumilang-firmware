/* A press survives what is drawn around it, through render.wasm: a state patch that restyles a node over the pressed one
 * (#1761), and a label reading a drag's `pressed` key through an expression is redrawn on the press and the lift (#1749).
 *
 *   node panel/test/test_touch_press.mjs [render.wasm]
 *
 * @req UI-57
 */
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_touch_press.mjs [render.wasm]\nChecks a press outlives a patch over it and an expression label follows `pressed`.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_touch_press", process.argv[2]);
const pressed = (w, id) => (w[id].state || []).includes("pressed");

/* 1761: tiles that hug their content in a scroller, a mark in each whose class a state key picks structurally (padding). */
const tile = (i) => ({ type: "col", id: `t${i}`, width: "fill", on: { tap: { emit: `t${i}.tap` } },
  children: [{ type: "label", text: `tile ${i}` }, { type: "box", id: `m${i}`, class: { $: `hov${i}`, eq: 1, then: "lit", else: "dim" }, width: "fill", height: 20 }] });
const SCROLL = { lumilang: 1, id: "scroller", classes: { lit: { "background-color": "accent", padding: 6 }, dim: { "background-color": "surface-2" } },
  root: { type: "col", width: "fill", height: 200, scroll: "y", id: "page", children: [0, 1, 2, 3, 4, 5, 6, 7].map(tile) } };

async function scrollAfter(patch) {
  const p = await panel(SCROLL, "colour", "320x240");
  p.setState({});
  const w0 = p.frame(1000, null, false).w;
  const x = Math.round(w0.t1.cx), y = Math.round(w0.t1.cy);
  p.frame(33, `${x},${y},1`);
  if (patch) p.setState({ hov1: 1 });
  const held = p.frame(33, `${x},${y - 2},1`).w;
  let w = held;
  for (const dy of [14, 28, 42, 56, 70]) w = p.frame(33, `${x},${y - dy},1`).w;
  const up = p.frame(33, `${x},${y - 70},0`).w;
  const after = p.frame(400).w;
  return { stillPressed: pressed(held, "t1"), scroll: w.page.scroll_y, bg0: w0.m1.bg, bgHeld: w.m1.bg, bgAfter: after.m1.bg };
}
{
  const a = await scrollAfter(false), b = await scrollAfter(true);
  check(a.scroll > 30, `control, no patch: the drag scrolls the page (scroll_y ${a.scroll})`);
  check(b.stillPressed && b.scroll > 30, `a patch restyling a mark in the pressed tile, mid-press: the tile stays pressed and the drag scrolls (pressed ${b.stillPressed}, scroll_y ${b.scroll})`);
  check(b.bgAfter !== b.bg0, `and the mark shows the patch once the finger lifts (${b.bg0} -> ${b.bgAfter})`);
}

/* 1749: an expression label over two drags' pressed keys. */
const DRAGS = { lumilang: 1, id: "flags", root: { type: "col", width: "fill", height: "fill", gap: 4, children: [
  { type: "label", id: "plain", text: { $: "h_on" } },
  { type: "label", id: "expr", text: { expr: "blind_on + h_on > 0", then: "drag", else: "-" } },
  { type: "box", id: "hdrag", width: "fill", height: 40, drag: { x: { set: "h", min: 0, max: 100, step: 1 }, pressed: "h_on" } },
  { type: "box", id: "blind", width: "fill", height: 80, drag: { y: { set: "blind", min: 0, max: 100, step: 1 }, pressed: "blind_on" } }] } };
{
  const p = await panel(DRAGS, "colour", "320x240");
  p.setState({ h: 10, blind: 10, h_on: 0, blind_on: 0 });
  const w0 = p.frame(1000, null, false).w;
  const x = Math.round(w0.hdrag.cx), y = Math.round(w0.hdrag.cy);
  const seen = [p.frame(33, `${x},${y},1`).w];
  for (const dx of [10, 20, 30]) seen.push(p.frame(33, `${x + dx},${y},1`).w);
  const up = [p.frame(33, `${x + 30},${y},0`).w, p.frame(400).w];
  const t = (ws, id) => ws.map((w) => w[id].text).join(" ");
  check(seen.every((w) => w.expr.text === "drag") && seen.every((w) => w.plain.text === "1"),
    `the expression label reads drag in every frame of the press, as the plain one reads 1 (expr: ${t(seen, "expr")}; plain: ${t(seen, "plain")})`);
  check(up.every((w) => w.expr.text === "-"), `and reads - after the lift (${t(up, "expr")})`);
}
/* A server change of the same key still fades through: the label is not yet changed one frame on, and is by the end of it. */
{
  const p = await panel(DRAGS, "colour", "320x240");
  p.setState({ h: 10, blind: 10, h_on: 0, blind_on: 0 });
  p.frame(1000, null, false);
  p.setState({ h: 10, blind: 10, h_on: 1, blind_on: 0 });
  const first = p.frame(33).w.expr.text, end = p.frame(400).w.expr.text;
  check(first === "-" && end === "drag", `a server change of the key still fades the label through (${first} then ${end})`);
}
console.log(fail.length ? `\n${fail.length} failed` : "\nall passed");
process.exitCode = fail.length ? 1 : 0;
