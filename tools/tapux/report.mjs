/* Before/after tables from two bench.mjs result directories.
 *   node report.mjs <dir_before> <dir_after> [--examples] [--diffs N] */
import { readdirSync, readFileSync, existsSync } from "node:fs";
import { join } from "node:path";
const [A, B] = process.argv.slice(2, 4);
const flag = (k, d) => { const i = process.argv.indexOf(k); return i >= 0 ? (process.argv[i + 1] ?? true) : d; };
const NDIFF = Number(flag("--diffs", 12));
const ids = readdirSync(A).filter((f) => f.endsWith(".json") && !f.startsWith("_")).filter((f) => existsSync(join(B, f)));
const rd = (d, f) => JSON.parse(readFileSync(join(d, f), "utf8"));
const pct = (n, d) => (d ? (100 * n / d).toFixed(2) : "-");
const sum = (o, k, v) => { o[k] = (o[k] || 0) + v; };
const med = (a) => { if (!a.length) return NaN; const s = [...a].sort((x, y) => x - y); return s[Math.floor(s.length / 2)]; };
const pctl = (a, p) => { if (!a.length) return NaN; const s = [...a].sort((x, y) => x - y); return s[Math.min(s.length - 1, Math.floor(p * s.length))]; };

const stat = () => ({ n: 0, S: 0, W: 0, N: 0, D: 0, bn: 0, bS: 0, gW: 0, oW: 0, bW: 0, gS: 0, gn: 0 });
const bump = (st, code) => {
  const c = code[0], where = code[1];
  st.n++; st[c]++;
  if (where === "b") { st.bn++; if (c === "S") st.bS++; if (c === "W") st.bW++; }
  if (where === "g") { st.gn++; if (c === "S") st.gS++; if (c === "W") st.gW++; }
  if (where === "o" && c === "W") st.oW++;
};
const bySig = { 1.5: { A: stat(), B: stat() }, 2.5: { A: stat(), B: stat() } };
const perEx = {}; // example -> sigma -> {A,B}
const trans = {}; // "SbtoNb" -> count
const diffs = [];
const lat = { A: { press: [], rel: [] }, B: { press: [], rel: [] } };
let nodesN = 0, nodesA = 0, targetsMismatch = 0, excludedA = 0, excludedB = 0;
const edge = { A: {}, B: {} }, edgeW = { A: {}, B: {} };
const DIST = [-2, -1, 0, 1, 2, 3, 4];
const pairRows = []; let pairsTot = 0;
const slopRows = []; const slopDirs = { A: [], B: [] }; const slopFar = { A: {}, B: {} };
const hand = []; let handDiff = 0, handN = 0; const handKind = {};
let dragN = 0, dragDiff = 0; const dragDiffs = [];
let holdN = 0, holdDiff = 0; const holdDiffs = [];
const latRows = [];
let scrN = 0, scrDiff = 0; const scrDiffs = [];

for (const f of ids) {
  const a = rd(A, f), b = rd(B, f), ex = a.doc + " " + a.size;
  excludedA += a.excluded.length; excludedB += b.excluded.length;
  const exKey = a.doc;
  if (a.taps && b.taps) for (const nm of Object.keys(a.taps)) {
    if (!b.taps[nm]) { targetsMismatch++; continue; }
    nodesN++;
    for (const sg of [1.5, 2.5]) {
      const ca = a.taps[nm][`s${sg}`].split(" "), cb = b.taps[nm][`s${sg}`].split(" ");
      perEx[exKey] ??= { 1.5: { A: stat(), B: stat() }, 2.5: { A: stat(), B: stat() } };
      for (let i = 0; i < ca.length; i++) {
        bump(bySig[sg].A, ca[i]); bump(bySig[sg].B, cb[i]);
        bump(perEx[exKey][sg].A, ca[i]); bump(perEx[exKey][sg].B, cb[i]);
        if (ca[i] !== cb[i]) {
          const k = `${ca[i][0]}->${cb[i][0]}`; sum(trans, k, 1);
          if (diffs.length < 4000) diffs.push({ f, nm, sg, i, from: ca[i], to: cb[i], k, badA: a.taps[nm][`bad${sg}`].find((q) => q[0] === i)?.[1], badB: b.taps[nm][`bad${sg}`].find((q) => q[0] === i)?.[1] });
        }
      }
    }
    for (const [x, y] of a.taps[nm].lat ?? []) { lat.A.press.push(x); lat.A.rel.push(y); }
    for (const [x, y] of b.taps[nm].lat ?? []) { lat.B.press.push(x); lat.B.rel.push(y); }
  }
  if (a.edge && b.edge) for (const nm of Object.keys(a.edge)) {
    if (!b.edge[nm]) continue;
    for (const [side, tag] of [["A", a], ["B", b]]) {
      const rows = tag.edge[nm].split(" ");
      rows.forEach((r, idx) => {
        const d = DIST[idx % DIST.length];
        edge[side][d] ??= { n: 0, S: 0, N: 0, W: 0 };
        if (r === "?") return;
        edge[side][d].n++; edge[side][d][r[0]]++;
      });
    }
  }
  if (a.pairs && b.pairs) for (const pa of a.pairs) {
    const pb = b.pairs.find((q) => q.a === pa.a && q.b === pa.b);
    if (!pb) continue;
    pairsTot++;
    const cross = (s) => { const iA = s.lastIndexOf("A"), iB = s.indexOf("B"); return iA >= 0 && iB >= 0 ? (iA + iB) / 2 / 20 : NaN; };
    const dead = (s) => [...s].filter((c) => c === "-").length;
    pairRows.push({ ex, a: pa.a, b: pa.b, gap: pa.gapMm, dist: pa.distMm, sa: pa.seq, sb: pb.seq, ca: cross(pa.seq), cb: cross(pb.seq), da: dead(pa.seq), db: dead(pb.seq),
      misA: [...pa.seq].filter((c) => c === "X" || c === "M").length, misB: [...pb.seq].filter((c) => c === "X" || c === "M").length });
  }
  if (a.slop && b.slop) for (const nm of Object.keys(a.slop)) {
    if (!b.slop[nm]) continue;
    for (const dir of ["R", "L", "U", "D"]) {
      const ra = a.slop[nm][dir].split(" "), rb = b.slop[nm][dir].split(" ");
      const first = (r) => { const i = r.findIndex((c) => c !== "S" && c !== "?"); return i < 0 ? Infinity : a.slopMms[i]; };
      const ba = first(ra), bb = first(rb);
      slopDirs.A.push(ba); slopDirs.B.push(bb);
      slopRows.push({ ex, nm, dir, ba, bb, ra: ra.join(""), rb: rb.join("") });
      const lastA = ra[ra.length - 1], lastB = rb[rb.length - 1];
      sum(slopFar.A, lastA === "?" ? "?" : lastA[0], 1); sum(slopFar.B, lastB === "?" ? "?" : lastB[0], 1);
    }
  }
  if (a.hand && b.hand) for (const ha of a.hand) {
    const hb = b.hand.find((q) => q.from === ha.from && q.x === ha.x && q.y === ha.y && q.kind === ha.kind);
    if (!hb) continue;
    handN++; handKind[ha.kind] ??= { n: 0, diff: 0 };
    handKind[ha.kind].n++;
    if (JSON.stringify(ha.res) !== JSON.stringify(hb.res)) { handDiff++; handKind[ha.kind].diff++; hand.push({ ex, ...ha, resB: hb.res }); }
  }
  if (a.drags && b.drags) for (const nm of Object.keys(a.drags)) {
    if (!b.drags[nm]) continue;
    for (const k of Object.keys(a.drags[nm])) {
      dragN++;
      if (a.drags[nm][k] !== b.drags[nm][k]) { dragDiff++; dragDiffs.push({ ex, nm, k, a: a.drags[nm][k], b: b.drags[nm][k] }); }
    }
  }
  if (a.scroll && b.scroll) for (const nm of Object.keys(a.scroll)) {
    if (!b.scroll[nm]) continue;
    for (const k of Object.keys(a.scroll[nm])) { scrN++; if (a.scroll[nm][k] !== b.scroll[nm][k]) { scrDiff++; scrDiffs.push({ ex, nm, k, a: a.scroll[nm][k], b: b.scroll[nm][k] }); } }
  }
  if (a.hold && b.hold) for (const nm of Object.keys(a.hold)) {
    if (!b.hold[nm]) continue;
    holdN++;
    const ja = JSON.stringify(a.hold[nm]), jb = JSON.stringify(b.hold[nm]);
    if (ja !== jb) { holdDiff++; holdDiffs.push({ ex, nm, a: a.hold[nm], b: b.hold[nm] }); }
  }
  if (a.lat && b.lat) for (const nm of Object.keys(a.lat)) if (b.lat[nm]) latRows.push({ ex, nm, a: a.lat[nm], b: b.lat[nm] });
}

const out = [];
const P = (s = "") => out.push(s);
P(`# tap-UX benchmark: ${A} (before) vs ${B} (after); ${ids.length} document x size jobs, ${nodesN} tap nodes (excluded at centre: ${excludedA} before, ${excludedB} after)`);
P();
P("## (a) tap accuracy, all examples, 2-D Gaussian offsets, 0-1 mm jitter, 60-250 ms presses");
P("| sigma | build | taps | success % | wrong-node % | no-event % | double % | success when finger in own box % | wrong when finger in own box | wrong when finger in NO target box (gap) | success in gap % |");
P("|---|---|---|---|---|---|---|---|---|---|---|");
for (const sg of [1.5, 2.5]) for (const [t, s] of [["before", bySig[sg].A], ["after", bySig[sg].B]]) {
  P(`| ${sg} mm | ${t} | ${s.n} | ${pct(s.S, s.n)} | ${pct(s.W, s.n)} | ${pct(s.N, s.n)} | ${pct(s.D, s.n)} | ${pct(s.bS, s.bn)} | ${s.bW} | ${s.gW} | ${pct(s.gS, s.gn)} |`);
}
P();
P("Per-trial transitions before->after (S success, W wrong node, N no event, D double): " + Object.entries(trans).sort().map(([k, v]) => `${k} ${v}`).join(", "));
P();
P("### per example (both sigmas pooled): success % before -> after, wrong-node %, no-event %");
P("| example | taps | success b | success a | d pp | wrong b | wrong a | none b | none a |");
P("|---|---|---|---|---|---|---|---|---|");
for (const [e, v] of Object.entries(perEx).sort()) {
  const s = (w) => { const q = stat(); for (const k of Object.keys(q)) q[k] = v[1.5][w][k] + v[2.5][w][k]; return q; };
  const x = s("A"), y = s("B");
  const d = 100 * (y.S / y.n - x.S / x.n);
  if (process.argv.includes("--all") || Math.abs(d) >= 0.2 || x.W !== y.W || x.N !== y.N || x.D !== y.D)
    P(`| ${e} | ${x.n} | ${pct(x.S, x.n)} | ${pct(y.S, y.n)} | ${d.toFixed(2)} | ${pct(x.W, x.n)} | ${pct(y.W, y.n)} | ${pct(x.N, x.n)} | ${pct(y.N, y.n)} |`);
}
P("(only examples with a difference are listed)");
P();
P("### trial differences, sample");
const byK = {};
for (const d of diffs) (byK[d.k] ??= []).push(d);
for (const [k, arr] of Object.entries(byK)) {
  P(`- ${k}: ${arr.length}${arr.length ? "; e.g. " + arr.slice(0, 3).map((d) => `${d.f.replace(".json", "")} ${d.nm} s${d.sg}#${d.i} (${d.from}->${d.to}${d.badA ? " before:" + d.badA : ""}${d.badB ? " after:" + d.badB : ""})`).join("; ") : ""}`);
}
P();
P("## (a2) edge taps (4 sides, mid-edge), outward distance from the box edge: success % / wrong-node % / none %");
P("| outward mm | n | before S/W/N | after S/W/N |");
P("|---|---|---|---|");
for (const d of DIST) {
  const x = edge.A[d], y = edge.B[d]; if (!x || !y) continue;
  P(`| ${d} | ${x.n} | ${pct(x.S, x.n)} / ${pct(x.W, x.n)} / ${pct(x.N, x.n)} | ${pct(y.S, y.n)} / ${pct(y.W, y.n)} / ${pct(y.N, y.n)} |`);
}
P();
P(`## (a3) neighbour pairs (${pairsTot} pairs, c1 -> c2 in 21 steps): crossover position vs midpoint`);
const finite = (r) => r.filter((p) => Number.isFinite(p.ca) && Number.isFinite(p.cb));
const fr = finite(pairRows);
const meanAbs = (a) => a.length ? (a.reduce((s, x) => s + x, 0) / a.length) : NaN;
P(`pairs with a clean A->B crossover: ${fr.length}; mean |crossover-0.5| in mm of centre distance: before ${meanAbs(fr.map((p) => Math.abs(p.ca - 0.5) * p.dist)).toFixed(2)}, after ${meanAbs(fr.map((p) => Math.abs(p.cb - 0.5) * p.dist)).toFixed(2)}; dead points ('-') total: before ${pairRows.reduce((s, p) => s + p.da, 0)}, after ${pairRows.reduce((s, p) => s + p.db, 0)}; points hitting a third node or two events: before ${pairRows.reduce((s, p) => s + p.misA, 0)}, after ${pairRows.reduce((s, p) => s + p.misB, 0)}; pairs whose sequence changed: ${pairRows.filter((p) => p.sa !== p.sb).length}`);
for (const p of pairRows.filter((q) => q.sa !== q.sb).slice(0, NDIFF)) P(`- ${p.ex} ${p.a} | ${p.b} gap ${p.gap} mm dist ${p.dist} mm: before ${p.sa} after ${p.sb}`);
P();
P("## (b1) tap vs drag: movement during a press on a tap-only node (smallest movement in mm after which the tap no longer fires; Inf = still fires at 30 mm)");
const fin = (a) => a.filter((x) => Number.isFinite(x));
const never = (a) => a.filter((x) => !Number.isFinite(x)).length;
P(`| build | node-directions | breaks <=6 mm: median / p10 / p90 | still a tap at 30 mm | result at 30 mm (S/N/W/off-glass) |`);
P("|---|---|---|---|---|");
for (const [t, s, far] of [["before", slopDirs.A, slopFar.A], ["after", slopDirs.B, slopFar.B]]) {
  const f6 = fin(s);
  P(`| ${t} | ${s.length} | ${f6.length ? med(f6) + " / " + pctl(f6, 0.1) + " / " + pctl(f6, 0.9) : "-"} (${f6.length} do) | ${never(s)} | ${["S", "N", "W", "?"].map((k) => far[k] || 0).join("/")} |`);
}
const changedSlop = slopRows.filter((r) => r.ba !== r.bb);
P(`node-directions whose slop boundary changed: ${changedSlop.length} of ${slopRows.length}`);
const slopEx = {};
for (const r of slopRows) { const e = (slopEx[r.ex] ??= { n: 0, ch: 0, a: [], b: [] }); e.n++; if (r.ba !== r.bb) e.ch++; e.a.push(r.ba); e.b.push(r.bb); }
P("| example size | node-dirs | changed | median boundary before mm | after mm |");
P("|---|---|---|---|---|");
for (const [e, v] of Object.entries(slopEx).sort()) if (v.ch) P(`| ${e} | ${v.n} | ${v.ch} | ${med(v.a)} | ${med(v.b)} |`);
for (const r of changedSlop.slice(0, NDIFF)) P(`- ${r.ex} ${r.nm} dir ${r.dir}: boundary ${r.ba} -> ${r.bb} mm`);
P();
P(`## (b2) handover / drag starting on tap node or empty space: ${handN} scenarios x 4 directions, differing: ${handDiff}`);
for (const [k, v] of Object.entries(handKind)) P(`- ${k}: ${v.n} scenarios, ${v.diff} differ`);
for (const h of hand.slice(0, NDIFF)) P(`- ${h.ex} ${h.kind} ${h.from}${h.under ? " over " + h.under : ""}: before ${JSON.stringify(h.res)} after ${JSON.stringify(h.resB)}`);
P();
P(`## (b3) drag nodes: ${dragN} drags (centre 1/3/8/20 mm x4 dirs, six noisy starts x4 dirs) per drag node; differing event/value strings: ${dragDiff}`);
for (const d of dragDiffs.slice(0, NDIFF)) P(`- ${d.ex} ${d.nm} ${d.k}: before ${d.a} | after ${d.b}`);
P();
P(`## (b4) scroll containers: ${scrN} drags (centre / from a tap node, both ways, 1.5/5/15 mm); differing events or final content position: ${scrDiff}`);
for (const d of scrDiffs.slice(0, NDIFF)) P(`- ${d.ex} ${d.nm} ${d.k}: before ${d.a} | after ${d.b}`);
P();
P(`## (c) hold: ${holdN} nodes pressed 900 ms; differing event lists/timings: ${holdDiff}`);
for (const d of holdDiffs.slice(0, NDIFF)) P(`- ${d.ex} ${d.nm}: before ${JSON.stringify(d.a)} | after ${JSON.stringify(d.b)}`);
P();
P("## (c) latency (harness frames; ms of fake time). Tap trials 60-250 ms: press->event and release->event");
const lp = (arr) => `${med(arr)} / ${pctl(arr, 0.95)} / ${arr.reduce((m, v) => Math.max(m, v), -Infinity)}`;
P("| build | tap events | press->event ms med/p95/max | release->event ms med/p95/max |");
P("|---|---|---|---|");
P(`| before | ${lat.A.press.length} | ${lp(lat.A.press)} | ${lp(lat.A.rel)} |`);
P(`| after | ${lat.B.press.length} | ${lp(lat.B.press)} | ${lp(lat.B.rel)} |`);
const latDiff = latRows.filter((r) => JSON.stringify(r.a) !== JSON.stringify(r.b));
P(`8 ms-frame latency probes (100 ms press, first 6 targets per job): ${latRows.length}, differing: ${latDiff.length}`);
for (const r of latDiff.slice(0, 5)) P(`- ${r.ex} ${r.nm}: before ${JSON.stringify(r.a)} after ${JSON.stringify(r.b)}`);
console.log(out.join("\n"));
