/* Instruction cost per touch phase from the metered twin (wasmmeter: exact, deterministic wasm instruction counts).
 *   node cpu.mjs <render.m.wasm> <doc> <state|-> <size> <out.json> */
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { compile, panel, SIZES, PXMM, ROOT } from "./lib.mjs";
const { createMeter } = await import(join(ROOT, "tools", "websim", "meter.js"));
const [wasmPath, docPath, statePath, sizeName, outPath] = process.argv.slice(2);
const module = await compile(wasmPath);
const meter = createMeter(module);
const doc = readFileSync(docPath), state = statePath !== "-" ? JSON.parse(readFileSync(statePath, "utf8")) : {};
const size = SIZES[sizeName], mm = PXMM(size);
const p = await panel(module, size, doc, state, { meter });
const named = p.list.filter((w) => w.name && w.clickable && !w.hidden && w.emit && !w.drag && w.cx >= 0 && w.cx < size.W && w.cy >= 0 && w.cy < size.H);
const phases = ["idle", "press", "hold1", "hold2", "move_in_slop", "move_past_slop", "move_far", "release", "after"];
const acc = Object.fromEntries(phases.map((k) => [k, { n: 0, total: 0, scopes: {} }]));
const add = (k, f) => { const a = acc[k]; a.n++; a.total += f.instr; for (const [s, v] of Object.entries(f.scopes)) a.scopes[s] = (a.scopes[s] || 0) + v; };
const t = (x, y, d) => `${Math.round(x)},${Math.round(y)},${d}`;
for (const w of named) {
  for (let i = 0; i < 4; i++) p.frame(33);
  add("idle", p.frame(33));
  add("press", p.frame(33, t(w.cx, w.cy, 1)));
  add("hold1", p.frame(33, t(w.cx, w.cy, 1)));
  add("hold2", p.frame(33, t(w.cx, w.cy, 1)));
  add("move_in_slop", p.frame(33, t(w.cx + 0.8 * mm, w.cy, 1)));
  add("move_past_slop", p.frame(33, t(w.cx + 3 * mm, w.cy, 1)));
  add("move_far", p.frame(33, t(w.cx + 9 * mm, w.cy, 1)));
  add("release", p.frame(33, t(w.cx + 9 * mm, w.cy, 0)));
  add("after", p.frame(33));
  for (let i = 0; i < 6; i++) p.frame(33);
}
const res = { doc: docPath.split("/").pop(), size: sizeName, wasm: wasmPath, nodes: named.length, phases: {} };
for (const k of phases) { const a = acc[k]; res.phases[k] = { total: a.n ? Math.round(a.total / a.n) : 0, scopes: Object.fromEntries(Object.entries(a.scopes).map(([s, v]) => [s, Math.round(v / a.n)])) }; }
writeFileSync(outPath, JSON.stringify(res));
console.log(res.doc, sizeName, "nodes", res.nodes, JSON.stringify(Object.fromEntries(phases.map((k) => [k, res.phases[k].total]))));
