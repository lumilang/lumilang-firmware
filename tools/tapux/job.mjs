/* One benchmark job: one document at one size on one render.wasm. Writes a JSON of per-trial outcomes (compare.mjs diffs two).
 *   node job.mjs <render.wasm> <doc.lumi.json> <state.json|-> <480x320|320x240|240r> <out.json> [parts]
 * parts: comma list of tap,edge,pair,slop,hand,drag,scroll,hold,lat (default all). Fake time only; seeded RNG; no wall clock. */
import { readFileSync, writeFileSync } from "node:fs";
import { compile, panel, SIZES, PXMM, rng, sigOf, evKey, evStr } from "./lib.mjs";

const [wasmPath, docPath, statePath, sizeName, outPath, partsArg = "tap,edge,pair,slop,hand,drag,scroll,hold,lat"] = process.argv.slice(2);
const parts = new Set(partsArg.split(","));
const SIGMAS = [1.5, 2.5], N_TAPS = Number(process.env.TAPUX_N || 200);
const module = await compile(wasmPath);
const doc = readFileSync(docPath);
const state = statePath && statePath !== "-" ? JSON.parse(readFileSync(statePath, "utf8")) : {};
const size = SIZES[sizeName], mm = PXMM(size), { W, H } = size;
const docName = docPath.split("/").pop().replace(".lumi.json", "");
const hashStr = (s) => { let h = 2166136261; for (let i = 0; i < s.length; i++) { h ^= s.charCodeAt(i); h = Math.imul(h, 16777619); } return h >>> 0; };
const clampX = (x) => Math.max(0, Math.min(W - 1, Math.round(x)));
const clampY = (y) => Math.max(0, Math.min(H - 1, Math.round(y)));
const onGlass = (x, y) => x >= 0 && y >= 0 && x < W && y < H && (size.shape !== "round" || (x - W / 2) ** 2 + (y - H / 2) ** 2 <= (W / 2) ** 2);

let P = await panel(module, size, doc, state);
let rebuilds = 0;
const sig0 = P.sig;
const list0 = P.list;
const named = list0.filter((w) => w.name);
const live = (w) => !w.hidden && w.clickable && w.enabled !== false && w.w > 0 && w.h > 0;
const inBox = (w, x, y) => x >= w.x && y >= w.y && x < w.x + w.w && y < w.y + w.h;
async function rebuild() { P = null; if (global.gc) global.gc(); P = await panel(module, size, doc, state); rebuilds++; }
async function settleCheck() {
  for (let i = 0; i < 4; i++) P.frame(33);
  const f = P.frame(33, null, true);
  if (sigOf(f.w) !== sig0) await rebuild();
}
/* steps: [{dt, x, y, d}] -> events with the ms they appeared at, and the ms the release frame ended. */
function play(steps) {
  let t = 0, tRel = null, tDown = null; const ev = [];
  for (const s of steps) {
    const f = P.frame(s.dt, s.d === undefined ? null : `${s.x},${s.y},${s.d}`);
    t += s.dt;
    if (s.d === 1 && tDown === null) tDown = t;
    if (s.d === 0 && tRel === null) tRel = t;
    for (const e of f.fev) ev.push({ e, t });
  }
  return { ev, tRel, tDown };
}
const quiet = (n, dt = 33) => Array.from({ length: n }, () => ({ dt }));
function tapSteps(x0, y0, dur, jitPx, r, dt = 16) {
  const s = [{ dt, x: x0, y: y0, d: 1 }];
  let x = x0, y = y0;
  const n = Math.max(1, Math.round(dur / dt));
  for (let i = 0; i < n; i++) {
    if (jitPx > 0 && i % 2 === 0) {
      const a = r.u() * 2 * Math.PI, rad = Math.sqrt(r.u()) * jitPx;
      x = clampX(x0 + Math.cos(a) * rad); y = clampY(y0 + Math.sin(a) * rad);
    }
    s.push({ dt, x, y, d: 1 });
  }
  s.push({ dt, x, y, d: 0 });
  return s;
}
const lineSteps = (x0, y0, x1, y1, n = 12, dt = 33) => {
  const s = [{ dt, x: x0, y: y0, d: 1 }];
  for (let k = 1; k <= n; k++) s.push({ dt, x: clampX(x0 + (x1 - x0) * k / n), y: clampY(y0 + (y1 - y0) * k / n), d: 1 });
  s.push({ dt, x: clampX(x1), y: clampY(y1), d: 0 });
  return s;
};
const evs = (res) => res.ev.map((o) => evStr(o.e)).join(",");

/* ---- targets: tap nodes whose centre tap reports exactly one event ---- */
const out = { doc: docName, size: sizeName, wasm: wasmPath, nWidgets: list0.length, targets: [], excluded: [], dragNodes: [], holdNodes: [] };
const cand = named.filter((w) => live(w) && w.emit && !w.drag && onGlass(w.cx, w.cy));
const targets = [];
for (const w of cand) {
  const res = play([...tapSteps(w.cx, w.cy, 100, 0, rng(1)), ...quiet(5)]);
  const keys = res.ev.map((o) => evKey(o.e));
  if (keys.length === 1) targets.push({ w, key: keys[0] });
  else out.excluded.push({ name: w.name, emit: w.emit, got: keys });
  await settleCheck();
}
out.targets = targets.map((t) => ({ name: t.w.name, key: t.key, box: [t.w.x, t.w.y, t.w.w, t.w.h] }));
for (const w of named) {
  if (live(w) && w.drag) out.dragNodes.push(w.name);
  if (live(w) && w.emit_hold) out.holdNodes.push(w.name);
}
const boxOfOther = (x, y, self) => targets.some((t) => t.w !== self && inBox(t.w, x, y));

/* ---- (a) tap accuracy ---- */
if (parts.has("tap")) {
  out.taps = {};
  for (let ti = 0; ti < targets.length; ti++) {
    const { w, key } = targets[ti];
    const rec = {};
    for (const sg of SIGMAS) {
      const codes = [], bad = [];
      for (let i = 0; i < N_TAPS; i++) {
        const r = rng(hashStr(`${docName}|${sizeName}|${ti}|${w.name}|${sg}|${i}`));
        const x0 = clampX(w.cx + r.gauss() * sg * mm), y0 = clampY(w.cy + r.gauss() * sg * mm);
        const dur = 60 + r.u() * 190, jit = r.u() * mm;
        const res = play([...tapSteps(x0, y0, dur, jit, r), ...quiet(4)]);
        const keys = res.ev.map((o) => evKey(o.e));
        const hit = keys.filter((k) => k === key).length;
        let c = keys.length === 0 ? "N" : hit === 1 && keys.length === 1 ? "S" : hit >= 1 ? "D" : "W";
        const where = inBox(w, x0, y0) ? "b" : boxOfOther(x0, y0, w) ? "o" : "g";
        codes.push(c + where);
        if (c !== "S" && c !== "N") bad.push([i, keys]);
        if (c === "S") (rec.lat ??= []).push([Math.round(res.ev[0].t - res.tDown), Math.round(res.ev[0].t - res.tRel)]);
        if (i % 10 === 9) await settleCheck(); else P.frame(33);
      }
      rec[`s${sg}`] = codes.join(" "); rec[`bad${sg}`] = bad;
    }
    out.taps[w.name + "#" + ti] = rec;
  }
}

/* ---- (a2) edge taps: mid-edge points from 2 mm inside to 4 mm outside ---- */
if (parts.has("edge")) {
  out.edge = {};
  const DIST = [-2, -1, 0, 1, 2, 3, 4];
  for (let ti = 0; ti < targets.length; ti++) {
    const { w, key } = targets[ti];
    const rows = [];
    for (const side of ["L", "R", "T", "B"]) for (const d of DIST) {
      const o = Math.round(d * mm);
      let x, y;
      if (side === "L") { x = w.x - o; y = w.cy; }
      if (side === "R") { x = w.x + w.w - 1 + o; y = w.cy; }
      if (side === "T") { y = w.y - o; x = w.cx; }
      if (side === "B") { y = w.y + w.h - 1 + o; x = w.cx; }
      if (!onGlass(x, y)) { rows.push("?"); continue; }
      const res = play([...tapSteps(x, y, 100, 0, rng(2)), ...quiet(3)]);
      const keys = res.ev.map((q) => evKey(q.e));
      rows.push(keys.length === 0 ? "N" : keys.length === 1 && keys[0] === key ? "S" : "W:" + keys.join("+"));
    }
    out.edge[w.name + "#" + ti] = rows.join(" ");
    await settleCheck();
  }
}

/* ---- (a3) between two neighbours: 21 points c1 -> c2, who wins ---- */
if (parts.has("pair")) {
  out.pairs = [];
  const cands = [];
  for (let i = 0; i < targets.length; i++) for (let j = i + 1; j < targets.length; j++) {
    const a = targets[i].w, b = targets[j].w;
    const gx = Math.max(a.x - (b.x + b.w), b.x - (a.x + a.w), 0), gy = Math.max(a.y - (b.y + b.h), b.y - (a.y + a.h), 0);
    const gap = Math.hypot(gx, gy);
    if (gap <= 7 * mm && targets[i].key !== targets[j].key) cands.push([gap, Math.hypot(a.cx - b.cx, a.cy - b.cy), i, j]);
  }
  cands.sort((p, q) => p[0] - q[0] || p[1] - q[1]);
  out.pairsTotal = cands.length;
  for (const [gap, dist, i, j] of cands.slice(0, 40)) {
    const a = targets[i], b = targets[j], seq = [];
    for (let k = 0; k <= 20; k++) {
      const x = clampX(a.w.cx + (b.w.cx - a.w.cx) * k / 20), y = clampY(a.w.cy + (b.w.cy - a.w.cy) * k / 20);
      const res = play([...tapSteps(x, y, 100, 0, rng(3)), ...quiet(3)]);
      const keys = res.ev.map((q) => evKey(q.e));
      seq.push(keys.length === 0 ? "-" : keys.length > 1 ? "M" : keys[0] === a.key ? "A" : keys[0] === b.key ? "B" : "X");
      P.frame(33);
    }
    out.pairs.push({ a: a.w.name, b: b.w.name, gapMm: +(gap / mm).toFixed(2), distMm: +(dist / mm).toFixed(2), seq: seq.join("") });
    await settleCheck();
  }
}

/* ---- (b1) tap vs drag: movement during the press, 0.5 .. 6 mm, four directions ---- */
if (parts.has("slop")) {
  out.slop = {};
  const MMS = []; for (let d = 0.5; d <= 6.001; d += 0.25) MMS.push(+d.toFixed(2));
  MMS.push(8, 10, 15, 20, 30);
  out.slopMms = MMS;
  const dirs = { R: [1, 0], L: [-1, 0], U: [0, -1], D: [0, 1] };
  for (let ti = 0; ti < targets.length; ti++) {
    const { w, key } = targets[ti];
    const rec = {};
    for (const [dn, [ux, uy]] of Object.entries(dirs)) {
      const row = [];
      for (const d of MMS) {
        const x1 = w.cx + ux * d * mm, y1 = w.cy + uy * d * mm;
        if (!onGlass(x1, y1)) { row.push("?"); continue; }
        const res = play([...lineSteps(w.cx, w.cy, x1, y1, 6, 16), ...quiet(4)]);
        const keys = res.ev.map((q) => evKey(q.e));
        row.push(keys.length === 0 ? "N" : keys.length === 1 && keys[0] === key ? "S" : "W:" + keys.join("+"));
        await settleCheck();
      }
      rec[dn] = row.join(" ");
    }
    out.slop[w.name + "#" + ti] = rec;
  }
}

/* ---- (b2) handover scenarios: drag 7 mm from a tap node over a drag node / alone / from empty space ---- */
if (parts.has("hand")) {
  out.hand = [];
  const dragW = named.filter((w) => live(w) && w.drag);
  const dirs = { R: [1, 0], L: [-1, 0], U: [0, -1], D: [0, 1] };
  const scen = [];
  for (const t of targets) {
    const over = dragW.find((d) => { const x0 = Math.max(t.w.x, d.x), x1 = Math.min(t.w.x + t.w.w, d.x + d.w), y0 = Math.max(t.w.y, d.y), y1 = Math.min(t.w.y + t.w.h, d.y + d.h);
      return x1 > x0 && y1 > y0; });
    if (over) {
      const x0 = Math.max(t.w.x, over.x), x1 = Math.min(t.w.x + t.w.w, over.x + over.w), y0 = Math.max(t.w.y, over.y), y1 = Math.min(t.w.y + t.w.h, over.y + over.h);
      scen.push({ kind: "tap-over-drag", from: t.w.name, under: over.name, x: Math.round((x0 + x1) / 2), y: Math.round((y0 + y1) / 2) });
    } else scen.push({ kind: "tap-alone", from: t.w.name, x: t.w.cx, y: t.w.cy });
  }
  /* empty space: points on no named clickable box (7 mm inflated) */
  const r = rng(hashStr(docName + sizeName + "empty"));
  let found = 0;
  for (let k = 0; k < 400 && found < 6; k++) {
    const x = clampX(r.u() * W), y = clampY(r.u() * H);
    if (!onGlass(x, y)) continue;
    if (named.some((w) => w.clickable && !w.hidden && x >= w.x - 7 * mm && x < w.x + w.w + 7 * mm && y >= w.y - 7 * mm && y < w.y + w.h + 7 * mm)) continue;
    scen.push({ kind: "empty", from: "-", x, y }); found++;
  }
  const lim = (process.env.TAPUX_HAND_MAX ? Number(process.env.TAPUX_HAND_MAX) : 80);
  for (const sc of scen.slice(0, lim)) {
    const res = {};
    for (const [dn, [ux, uy]] of Object.entries(dirs)) {
      const x1 = sc.x + ux * 7 * mm, y1 = sc.y + uy * 7 * mm;
      if (!onGlass(x1, y1)) { res[dn] = "?"; continue; }
      await rebuild();
      res[dn] = evs(play([...lineSteps(sc.x, sc.y, x1, y1, 12), ...quiet(4)])) || "-";
    }
    out.hand.push({ ...sc, res });
  }
  out.handTotal = scen.length;
}

/* ---- (b3) drag nodes: events and values of centre drags and drags from a finger-noisy start ---- */
if (parts.has("drag")) {
  out.drags = {};
  const dragW = named.filter((w) => live(w) && w.drag);
  const dirs = { R: [1, 0], L: [-1, 0], U: [0, -1], D: [0, 1] };
  for (const [di, w] of dragW.entries()) {
    const rec = {};
    const run = async (tag, x0, y0, ux, uy, amt) => {
      const x1 = x0 + ux * amt, y1 = y0 + uy * amt;
      if (!onGlass(x0, y0) || !onGlass(x1, y1)) { rec[tag] = "?"; return; }
      await rebuild();
      rec[tag] = evs(play([...lineSteps(x0, y0, x1, y1, 12), ...quiet(3)])) || "-";
    };
    for (const [dn, [ux, uy]] of Object.entries(dirs)) for (const a of [1, 3, 8, 20]) await run(`c${dn}${a}`, w.cx, w.cy, ux, uy, a * mm);
    for (let k = 0; k < 6; k++) {
      const r = rng(hashStr(`${docName}|${sizeName}|drag|${w.name}|${k}`));
      const x0 = clampX(w.cx + r.gauss() * 2.5 * mm), y0 = clampY(w.cy + r.gauss() * 2.5 * mm);
      for (const [dn, [ux, uy]] of Object.entries(dirs)) await run(`o${k}${dn}`, x0, y0, ux, uy, 8 * mm);
      rec[`o${k}in`] = inBox(w, x0, y0) ? 1 : 0;
    }
    out.drags[w.name + "#" + di] = rec;
  }
}

/* ---- (b4) scroll containers: drag along the axis from the container centre and from a tap node inside it; events and where the content ended ---- */
if (parts.has("scroll")) {
  out.scroll = {};
  const sc = named.filter((w) => live(w) && (w.scroll === "x" || w.scroll === "y") && w.w > 0 && onGlass(w.cx, w.cy));
  for (const [si, c] of sc.entries()) {
    const rec = {};
    const inside = targets.find((t) => t.w.x >= c.x && t.w.y >= c.y && t.w.x + t.w.w <= c.x + c.w && t.w.y + t.w.h <= c.y + c.h && onGlass(t.w.cx, t.w.cy));
    const starts = { centre: [c.cx, c.cy], ...(inside ? { onTap: [inside.w.cx, inside.w.cy] } : {}) };
    for (const [sn, [sx, sy]] of Object.entries(starts)) for (const sign of [1, -1]) for (const a of [1.5, 5, 15, 40]) {
      const x0 = sn === "centre" && c.scroll === "x" ? Math.round(sx - sign * a / 2 * mm) : sx, y0 = sn === "centre" && c.scroll === "y" ? Math.round(sy - sign * a / 2 * mm) : sy;
      const x1 = c.scroll === "x" ? x0 + sign * a * mm : x0, y1 = c.scroll === "y" ? y0 + sign * a * mm : y0;
      if (!onGlass(x1, y1)) { rec[`${sn}${sign > 0 ? "+" : "-"}${a}`] = "?"; continue; }
      await rebuild();
      const r = play([...lineSteps(x0, y0, x1, y1, 12), ...quiet(30)]);
      const f = P.frame(33, null, true);
      rec[`${sn}${sign > 0 ? "+" : "-"}${a}`] = `${evs(r) || "-"} | ${hashStr(sigOf(f.w)).toString(36)}`;
    }
    out.scroll[c.name + "#" + si] = rec;
  }
}

/* ---- (c) hold: long press on every tap/hold node; a 900 ms press on a tap-only node ---- */
if (parts.has("hold")) {
  out.hold = {};
  const hw = named.filter((w) => live(w) && (w.emit || w.emit_hold) && !w.drag && onGlass(w.cx, w.cy));
  for (const [i, w] of hw.entries()) {
    await rebuild();
    const steps = [{ dt: 8, x: w.cx, y: w.cy, d: 1 }]; for (let k = 0; k < 112; k++) steps.push({ dt: 8, x: w.cx, y: w.cy, d: 1 });
    steps.push({ dt: 8, x: w.cx, y: w.cy, d: 0 }, ...quiet(6, 8));
    const res = play(steps);
    out.hold[w.name + "#" + i] = { hold: !!w.emit_hold, ev: res.ev.map((o) => `${evStr(o.e)}@${Math.round(o.t - res.tDown)}ms`).join(",") || "-", relMs: res.tRel - res.tDown };
  }
}

/* ---- (c) latency, 8 ms frames: when does a 100 ms tap report, counted from press and from release ---- */
if (parts.has("lat")) {
  out.lat = {};
  for (const [i, t] of targets.slice(0, 6).entries()) {
    await rebuild();
    const steps = [{ dt: 8, x: t.w.cx, y: t.w.cy, d: 1 }]; for (let k = 0; k < 12; k++) steps.push({ dt: 8, x: t.w.cx, y: t.w.cy, d: 1 });
    steps.push({ dt: 8, x: t.w.cx, y: t.w.cy, d: 0 }, ...quiet(20, 8));
    const res = play(steps);
    out.lat[t.w.name + "#" + i] = res.ev.map((o) => ({ ev: evStr(o.e), sincePressMs: o.t - res.tDown, sinceReleaseMs: o.t - res.tRel }));
  }
}
out.rebuilds = rebuilds;
writeFileSync(outPath, JSON.stringify(out));
console.log(`${docName} ${sizeName}: ${targets.length} targets (${out.excluded.length} excluded), ${out.dragNodes.length} drag, rebuilds ${rebuilds}`);
