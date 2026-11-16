/* A polygon with a press is touchable where it is drawn, and a pad inflates that area, through render.wasm's resident
 * instance: real touch samples through LumiLang's press path. A star and a U (concave) fire inside and not in the notch;
 * `zone.pad` reaches round the outline and no further, a polygon has no default pad, the nearest centre wins where two pads overlap, a drag starts in the pad, and a thousand random taps agree
 * with a reference that never sees the integers. @req UI-88 @req UI-64
 *
 *   node panel/test/test_polygon_touch.mjs [render.wasm]
 */
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_polygon_touch.mjs [render.wasm]\nTaps polygons with a press and a pad through render.wasm's resident instance.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_polygon_touch", process.argv[2]);
const doc = (root) => ({ lumilang: 1, id: "poly", root });
const verbs = (frames) => frames.flatMap((f) => f.fev).map((e) => e.verb).join(",");
const tapAt = (p, x, y) => { const at = `${Math.round(x)},${Math.round(y)}`; return verbs([p.frame(40, `${at},1`), p.frame(100, `${at},0`)]); };

const U = [[0, 0], [25, 0], [25, 50], [75, 50], [75, 0], [100, 0], [100, 100], [0, 100]];
const STAR = (() => {
  const out = [];
  for (let i = 0; i < 10; i++) { const a = -Math.PI / 2 + (i * Math.PI) / 5, r = i % 2 ? 24 : 48; out.push([Math.round(50 + r * Math.cos(a)), Math.round(50 + r * Math.sin(a))]); }
  return out;
})();
const poly = (id, points, w, h, extra = {}) => ({ type: "polygon", id, width: w, height: h, points, class: "p", on: { tap: `${id}.tap` }, ...extra });

/* Reference: the outline in px, a point by its centre, even-odd or within `pad` of an edge. */
function refHit(points, w, h, pad, px, py) {
  const P = points.map(([x, y]) => [Math.round((x * w) / 100), Math.round((y * h) / 100)]);
  const x = px + 0.5, y = py + 0.5;
  let inside = false, near = Infinity;
  for (let i = 0, j = P.length - 1; i < P.length; j = i++) {
    const [ax, ay] = P[i], [bx, by] = P[j];
    if ((ay > y) !== (by > y) && x < ax + ((y - ay) * (bx - ax)) / (by - ay)) inside = !inside;
    const dx = bx - ax, dy = by - ay, t = Math.max(0, Math.min(1, ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy)));
    near = Math.min(near, Math.hypot(x - ax - t * dx, y - ay - t * dy));
  }
  return { inside, near };
}

async function shapes() {
  const p = await panel(doc({ type: "col", padding: 20, gap: 10, children: [poly("star", STAR, 105, 105, { zone: { pad: 0 } }), poly("u", U, 105, 105, { zone: { pad: 0 } })] }));
  const w = p.frame(1000, null, false).w;
  const st = w.star, u = w.u;
  check(tapAt(p, st.x + 52, st.y + 52) === "star.tap" && tapAt(p, st.x + 52, st.y + 8) === "star.tap", "a polygon star fires at its centre and its tip");
  check(tapAt(p, st.x + 3, st.y + 3) === "" && tapAt(p, st.x + 36, st.y + 12) === "", "and not in its box corner or between two arms");
  check(tapAt(p, u.x + 15, u.y + 20) === "u.tap" && tapAt(p, u.x + 52, u.y + 85) === "u.tap", "a concave U polygon fires on an arm and on its base");
  check(tapAt(p, u.x + 52, u.y + 20) === "", "and not in its notch, though the notch is inside its box");
}

async function pads() {
  const p = await panel(doc({ type: "col", padding: 20, gap: 30, children: [
    poly("exact", U, 105, 105, { zone: { pad: 0 } }), poly("padded", U, 105, 105, { zone: { pad: 12 } })] }));
  const w = p.frame(1000, null, false).w;
  const a = w.exact, b = w.padded;
  /* the notch is 52 px wide: a 12 px pad leaves its middle 28 px open; a point 6 px from the left arm is inside the pad */
  check(tapAt(p, a.x + 31, a.y + 20) === "" && tapAt(p, b.x + 31, b.y + 20) === "padded.tap", "6 px off the outline in the notch: not with `pad: 0`, fired with `pad: 12`");
  check(tapAt(p, b.x + 52, b.y + 20) === "", "the middle of the notch, 26 px from both arms, is outside a 12 px pad");
  check(tapAt(p, b.x + 105 + 8, b.y + 20) === "padded.tap" && tapAt(p, b.x + 105 + 16, b.y + 20) === "", "outside the box: 8 px past the right edge fires, 16 px does not");
  check(tapAt(p, a.x + 105 + 3, a.y + 20) === "", "`pad: 0` keeps the exact outline: 3 px past the edge is nothing");
}

/* No automatic pad: a thin polygon is exactly its outline until a pad is stated; a box of the same size is still grown to 7 mm. */
async function noAutoPad() {
  const sq = [[0, 0], [100, 0], [100, 100], [0, 100]];
  const p = await panel(doc({ type: "row", padding: 40, gap: 80, children: [
    poly("thin", sq, 14, 100), poly("stated", sq, 14, 100, { zone: { pad: 14 } }),
    { type: "box", id: "key", width: 14, height: 100, style: { "background-color": "surface-2" }, on: { tap: "key.tap" } }] }));
  const w = p.frame(1000, null, false).w;
  const t = w.thin, s = w.stated, k = w.key;
  check(tapAt(p, t.x - 6, t.y + 50) === "" && tapAt(p, t.x + 7, t.y + 50) === "thin.tap", "a 14 px wide polygon with a press is exactly its outline: 6 px out is nothing");
  check(tapAt(p, s.x - 10, s.y + 50) === "stated.tap" && tapAt(p, s.x - 20, s.y + 50) === "", "with `zone.pad: 14` it is caught 10 px out and not 20");
  check(tapAt(p, k.x - 10, k.y + 50) === "key.tap", "a box of the same size keeps its default pad to 7 mm");
}

/* Two pads that overlap: the press goes to the polygon whose box centre is nearer. */
async function overlap() {
  const p = await panel(doc({ type: "row", padding: 40, gap: 12, children: [
    poly("left", [[0, 0], [100, 0], [100, 100], [0, 100]], 60, 60, { zone: { pad: 20 } }), poly("right", [[0, 0], [100, 0], [100, 100], [0, 100]], 60, 60, { zone: { pad: 20 } })] }));
  const w = p.frame(1000, null, false).w, l = w.left, r = w.right;
  const gap = l.x + l.w + 6;   /* the middle of the 12 px gap */
  check(tapAt(p, gap - 3, l.y + 30) === "left.tap" && tapAt(p, gap + 3, l.y + 30) === "right.tap", "in the gap between two padded polygons the nearer centre wins, from either side");
  check(tapAt(p, r.x + 5, r.y + 30) === "right.tap", "a press on a polygon's own outline is its own, inside the other's pad");
}

/* A drag on a polygon: pressed in the pad it still drags. */
async function drag() {
  const gl = { type: "polygon", id: "glass", width: 63, height: 83, class: "p", points: [[100, 0], [1, 44], [1, 99], [100, 56]],
    drag: { zone: { pad: 12 }, y: { set: "blind", min: 0, max: 100, step: 5, direction: "to-bottom" } }, on: { "drag-end": "blind.set" } };
  const p = await panel(doc({ type: "col", padding: 60, children: [gl] }));
  p.setState({ blind: 0 });
  const g = p.frame(1000, null, false).w.glass;
  const run = (x, y0, y1) => verbs([p.frame(50, `${x},${y0},1`), p.frame(50, `${x},${y0 + (y1 - y0) / 2},1`), p.frame(50, `${x},${y1},1`), p.frame(50, `${x},${y1},0`)]);
  const inside = run(g.x + 30, g.y + 55, g.y + 80), pad = run(g.x - 8, g.y + 55, g.y + 80), out = run(g.x - 30, g.y + 55, g.y + 80);
  check(inside === "blind.set", `a drag on the glass quad reports once (${inside})`);
  check(pad === "blind.set", `a drag pressed 8 px outside the quad, in its pad, still drags (${pad})`);
  check(out === "", `and pressed 30 px outside it starts nothing (${out})`);
}

/* 1000 taps on the star and the U, with and without a pad, against the reference. */
async function random() {
  const p = await panel(doc({ type: "col", padding: 10, gap: 8, children: [poly("s", STAR, 90, 90, { zone: { pad: 9 } }), poly("u", U, 90, 90, { zone: { pad: 0 } })] }));
  const w = p.frame(1000, null, false).w;
  let seed = 11, wrong = 0, inside = 0, ring = 0, first = "";
  const rnd = (n) => { seed = (Math.imul(seed, 1103515245) + 12345) >>> 0; return (seed >>> 8) % n; };
  for (let i = 0; i < 1000; i++) {
    const star = i % 2 === 0, b = star ? w.s : w.u, pad = star ? 9 : 0;
    const x = rnd(b.w + 24) - 12, y = rnd(b.h + 24) - 12;
    const r = refHit(star ? STAR : U, b.w, b.h, pad, x, y);
    if (Math.abs(r.near - pad) < 0.3 || (r.near < 0.3 && pad === 0)) continue;   /* on the edge of the rule: rounding decides */
    const want = r.inside || r.near <= pad, got = tapAt(p, b.x + x, b.y + y) === (star ? "s.tap" : "u.tap");
    inside += r.inside; ring += !r.inside && want;
    if (got !== want) { wrong++; first ||= `${star ? "star" : "u"} (${x},${y}) wanted ${want}`; }
  }
  check(wrong === 0 && inside > 100 && ring > 40, `1000 random taps agree with the reference (${wrong} wrong, ${inside} inside, ${ring} in the pad ${first})`);
}

for (const t of [shapes, pads, noAutoPad, overlap, drag, random]) await t();
console.log(`UI-88 polygon touch: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
