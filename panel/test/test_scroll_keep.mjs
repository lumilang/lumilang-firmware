/* Scroll kept by the item in view, through render.wasm's lumilang.c (the board's):
 * a new document into the live tree, a state that grows an `each`, and a list
 * built again by its own class flipping leave every list and carousel on the
 * item it showed, at the same offset into it. @req HA-2 @req UI-15
 *
 *   node panel/test/test_scroll_keep.mjs [render.wasm]
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..");
if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_scroll_keep.mjs [render.wasm]\n"
    + "Scrolls lists, `each` and carousels, then adds, inserts, moves and removes items; the item in view stays.");
  process.exit(0);
}
const { resident } = await import(join(ROOT, "tools", "websim", "wasi.js"));
const wasm = resolve(process.argv[2] || join(ROOT, "tools", "wasmsim", "build", "render.wasm"));
if (!existsSync(wasm)) {
  console.error(`test_scroll_keep: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
  process.exit(2);
}
const module = await WebAssembly.compile(readFileSync(wasm));
const enc = new TextEncoder();
const fail = [];
const check = (ok, what) => { console.log(`${ok ? "ok  " : "FAIL"} ${what}`); if (!ok) fail.push(what); };

/* One resident panel: `show(doc)` a new document into the live tree, `set(state)` a state, `scroll`/`touch` as host_render.c takes them. */
async function panel(doc, state = {}) {
  const inst = await resident(module, { env: ["LUMILANG_THEME=hearth-dark"], files: new Map() });
  let st = state, cold = true;
  function frame({ doc: d, scroll = [], touch, tick = 16 } = {}) {
    const argv = ["--size", "480x320", "--dpi", "165", "--shape", "rect", "--nav", "gesture", "--scale", "1", "--seed", "1",
      "--partial", "--tick", String(cold ? 1000 : tick), "--doc", "/doc.lumi.json", "--state", JSON.stringify(st)];
    if (d) inst.files.set("doc.lumi.json", enc.encode(JSON.stringify(d)));
    if (!cold) argv.push("--resume", ...(d ? [] : ["--same-doc"]));
    for (const s of scroll) argv.push("--scroll", s);
    if (touch) argv.push("--touch", touch);
    inst.files.set("cmd", enc.encode(argv.join("\0")));
    cold = false;
    const out = String(inst.call().stdout);
    return out.split("\n").filter((l) => l.startsWith("@@W ")).map((l) => JSON.parse(l.slice(4)));
  }
  frame({ doc });
  return {
    frame,
    show: (d) => frame({ doc: d }),
    set: (s) => { st = s; return frame(); },
    /* A finger dragged from (x1, y1) to (x2, y2) and let go, paced as test_drag.js is. */
    drag(x1, y1, x2, y2) {
      for (let i = 1; i <= 10; i++) frame({ tick: 66, touch: `${Math.round(x1 + (x2 - x1) * i / 10)},${Math.round(y1 + (y2 - y1) * i / 10)},1` });
      return frame({ tick: 800, touch: `${x2},${y2},0` });
    },
  };
}

/* The first item in view in the container `box` (a name, else the one scrolling container), and the offset into it. */
function inView(ws, box, x = false) {
  const c = box ? ws.find((w) => w.name === box) : ws.find((w) => w.scroll === (x ? "x" : "y"));
  if (!c) return "no container";
  const lo = (w) => (x ? w.x : w.y), len = (w) => (x ? w.w : w.h);
  const at = ws.indexOf(c);
  const items = [];
  for (let i = at + 1; i < ws.length && ws[i].depth > c.depth; i++) if (ws[i].depth === c.depth + 1) items.push(ws[i]);
  const first = items.filter((w) => !w.hidden && lo(w) + len(w) > lo(c)).sort((a, b) => lo(a) - lo(b) || a.x - b.x)[0];
  if (!first) return "nothing in view";
  const label = first.text || first.name || `#${items.indexOf(first)}`;
  return `${label}@${lo(c) - lo(first)}`;
}

/* An `each` by its own logical view (the dump's view_first and offset), not its window's coordinates (#186). */
function listView(ws) {
  const c = ws.find((w) => w.name === "rooms"), lead = ws.find((w) => w.name === `room_${c.view_first}`);
  const pitch = lead?.h ?? 1;
  return `${lead?.text}@${c.virt === "page" ? 0 : c.offset - Math.floor(c.offset / pitch) * pitch}`;
}

const doc = (root) => ({ lumilang: 1, id: "keep", root });
const item = (k, id = true, x = false, tap = true) => ({ type: "box", ...(id ? { id: `i_${k}` } : {}), width: x ? "50mm" : "fill",
  height: x ? "fill" : "12mm", style: { "background-color": "surface-1" }, ...(tap ? { on: { tap: `item.${k}` } } : {}) });
const list = (keys, { id = "list", ids = true, tap = true } = {}) => doc({ type: "col", width: "fill", height: "fill", children: [
  { type: "col", ...(id ? { id } : {}), width: "fill", height: "fill", gap: 0, scroll: "y", children: keys.map((k) => item(k, ids, false, tap)) }] });
const carousel = (keys) => doc({ type: "col", width: "fill", height: "fill", children: [
  { type: "row", id: "cards", width: "fill", height: "30mm", gap: "2mm", scroll: "x", "scroll-snap": "child",
    children: keys.map((k) => item(k, true, true)) }] });
const each = (overflow) => doc({ type: "col", width: "fill", height: "fill", children: [
  { type: "col", id: "rooms", width: "fill", height: "fill", scroll: "y", gap: 0,
    each: { $: "rooms", limit: 60, overflow, overscan: overflow === "page" ? 0 : 1 },
    children: [{ type: "button", id: "room", width: "fill", height: "12mm", text: { $: ".name" } }] }] });
const rooms = (names, keyed = true) => ({ rooms: names.map((n) => (keyed ? { key: n, name: n } : { name: n })) });
/* HA's screen: a title, a scrolling wrapped grid of tiles and a row of page dots. */
const haScreen = (n) => doc({ type: "col", width: "fill", height: "fill", children: [
  { type: "label", width: "fill", text: "Kitchen" },
  { type: "row", id: "grid", width: "fill", height: "fill", wrap: true, gap: "2mm", scroll: "y",
    children: [...Array(n).keys()].map((i) => ({ type: "box", id: `t${i}`, width: "35mm", height: "20mm",
      style: { "background-color": "surface-1" }, on: { tap: `tile.${i}` } })) },
  { type: "row", id: "dots", width: "fill", height: "4mm", justify: "center", gap: "2mm",
    children: [0, 1, 2].map((index) => ({ type: "box", width: "2mm", height: "2mm", style: { "background-color": index ? "muted" : "fg" } })) }] });

const keys = (n, from = 0) => [...Array(n).keys()].map((i) => String.fromCharCode(97 + ((from + i) % 26)) + (from + i));
const K = keys(20);
const without = (a, k) => a.filter((x) => x !== k);

/* Every change to one list, from the same scrolled start: [what, the keys after]. */
const shown = "d3";   // i_d3 is in view, 34 px into it, at list=268 (12 mm is 78 px at 165 dpi)
const EDITS = [
  ["append at the end", [...K, "zz"]],
  ["insert at the start", ["zz", ...K]],
  ["insert just before the item in view", [...K.slice(0, 3), "zz", ...K.slice(3)]],
  ["remove an item before it", without(K, "b1")],
  ["move an item from after it to before it", ["h7", ...without(K, "h7")]],
];
for (const [what, after] of EDITS) {
  const p = await panel(list(K));
  const before = inView(p.frame({ scroll: ["list=268"] }), "list");
  check(before.startsWith(`i_${shown}@`) && !before.endsWith("@0"), `list scrolled into i_${shown} (${before})`);
  check(inView(p.show(list(after)), "list") === before, `list, ids, ${what}: ${before} stays (${inView(p.frame(), "list")})`);
}

/* No item ids: kept by position, which holds for an add after the item. */
{
  const p = await panel(list(K, { ids: false }));
  const before = inView(p.frame({ scroll: ["list=268"] }), "list");
  check(inView(p.show(list([...K, "zz"], { ids: false })), "list") === before, `list, no item ids, append: ${before} stays`);
}
/* No container id: found by its place in the tree, scrolled by a finger on plain boxes, which nothing taps. */
{
  const p = await panel(list(K, { id: null, tap: false }));
  const before = inView(p.drag(240, 280, 240, 60), null);
  check(!before.endsWith("@0"), `a list of plain boxes with no id scrolled by a drag (${before})`);
  check(inView(p.show(list([...K, "zz"], { id: null, tap: false })), null) === before, `list, no container id, append: ${before} stays`);
}
/* Scrolled to its very end: an item added after it does not move the view. */
{
  const p = await panel(list(K));
  const before = inView(p.frame({ scroll: ["list=100000"] }), "list");
  check(inView(p.show(list([...K, "zz", "zy"])), "list") === before, `list at its very end, append: ${before} stays`);
}

/* A virtualised `each`, grown by state: kept by the item's key, else its index. */
for (const [what, names, keyed] of [
  ["keyed, insert at 0", ["zz", ...K], true],
  ["keyed, insert before the item in view", [...K.slice(0, 5), "zz", ...K.slice(5)], true],
  ["keyed, append", [...K, "zz"], true],
  ["no key, append", [...K, "zz"], false],
]) {
  const p = await panel(each("scroll"), rooms(K, keyed));
  const before = listView(p.frame({ scroll: ["rooms=420"] }));
  check(before === "f5@30", `each scrolled (${before})`);
  const after = listView(p.set(rooms(names, keyed)));
  check(after === before, `virtualised each, ${what}: ${before} stays (${after})`);
}

/* A paged `each`: the page shown still holds the item that led it. */
for (const [what, names] of [["insert at 0", ["zz", ...K]], ["append", [...K, "zz"]]]) {
  const p = await panel(each("page"), rooms(K));
  const lead = listView(p.frame({ scroll: ["rooms=320"] })).split("@")[0];
  const ws = p.set(rooms(names)), c = ws.find((w) => w.name === "rooms");
  const page = [...Array(c.view_n).keys()].map((i) => ws.find((w) => w.name === `room_${c.view_first + i}`)?.text);
  check(lead !== "a0" && page.includes(lead), `paged each, ${what}: the page still shows ${lead} (${page.join(",")})`);
}

/* A carousel that snaps to a card. */
for (const [what, after] of [
  ["append", [...keys(6), "zz"]],
  ["insert at the start", ["zz", ...keys(6)]],
  ["insert just before the card in view", [...keys(6).slice(0, 2), "zz", ...keys(6).slice(2)]],
  ["insert just after the card in view", [...keys(6).slice(0, 3), "zz", ...keys(6).slice(3)]],
]) {
  const p = await panel(carousel(keys(6)));
  const ws = p.frame(), third = ws.find((w) => w.name === "i_c2").x - ws.find((w) => w.name === "cards").x;
  const before = inView(p.frame({ scroll: [`cards=${third}`] }), "cards", true);
  check(before === "i_c2@0", `carousel on its third card (${before})`);
  check(inView(p.show(carousel(after)), "cards", true) === before, `carousel, ${what}: ${before} stays`);
}

/* A list whose own conditional class flips: built again in place, it keeps the item in view (#1604). @req UI-15 */
{
  const gated = doc({ type: "col", width: "fill", height: "fill", children: [
    { type: "col", id: "list", width: "fill", height: "fill", gap: 0, scroll: "y", class: { $: "dense", eq: 1, then: "tight" },
      children: K.map((k) => item(k)) }] });
  gated.classes = { tight: { gap: 0 } };
  const p = await panel(gated, { dense: 0 });
  const before = inView(p.frame({ scroll: ["list=268"] }), "list");
  check(!before.endsWith("@0") && inView(p.set({ dense: 1 }), "list") === before, `a list rebuilt by its class flipping: ${before} stays`);
}

/* HA's screen, a tile added to the page. */
{
  const p = await panel(haScreen(12));
  const before = inView(p.frame({ scroll: ["grid=160"] }), "grid");
  check(!before.endsWith("@0"), `HA grid scrolled (${before})`);
  check(inView(p.show(haScreen(13)), "grid") === before, `HA screen, a tile added: ${before} stays`);
}

console.log(fail.length ? `\n${fail.length} FAILED` : "\nevery list and carousel stays on the item it showed");
process.exitCode = fail.length ? 1 : 0;
