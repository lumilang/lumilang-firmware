/* A node's `hit` shape through render.wasm's resident instance: real touch samples through LumiLang's press path.
 * A star and a U as unions of convex pieces are touchable everywhere inside and nowhere in a notch; a circle is round in
 * a wide box; a thousand random taps agree with a reference that never sees the pieces; a stroke across a seam, a press
 * on a seam pixel and a press in one piece with the release in another are one tap (under the 2 mm slop) or one drag; a
 * press leaves the shape through the U's notch and comes back as it would a rectangle, and a shaped node's refusals are
 * logged. @req UI-88
 *
 *   node panel/test/test_hit_shape.mjs [render.wasm]
 */
import { HIT_MAX_PIECES, HIT_MAX_VERTS } from "@lumilang/check/hitshape";
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_hit_shape.mjs [render.wasm]\n"
    + "Taps and strokes a star, a U, a circle and an ellipse through render.wasm's resident instance.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_hit_shape", process.argv[2]);
const doc = (root) => ({ lumilang: 1, id: "hit", root });

/* The reference: box units are 1/100 %, a pixel counts by its centre, edges are inside. */
const unit = (px, py, w, h) => [Math.floor(((2 * px + 1) * 5000) / w), Math.floor(((2 * py + 1) * 5000) / h)];
const pct = (v) => Math.floor(v * 100 + 0.5);
function inRing(ring, [x, y]) {
  let inside = false;
  for (let i = 0, j = ring.length - 1; i < ring.length; j = i++) {
    const [ax, ay] = ring[i], [bx, by] = ring[j];
    const cross = (bx - ax) * (y - ay) - (by - ay) * (x - ax);
    if (cross === 0 && x >= Math.min(ax, bx) && x <= Math.max(ax, bx) && y >= Math.min(ay, by) && y <= Math.max(ay, by)) return true;
    if ((ay > y) !== (by > y) && x < ax + ((y - ay) * (bx - ax)) / (by - ay)) inside = !inside;
  }
  return inside;
}

/* A five-pointed star in percent: its concave ring and its decomposition into the pentagon and five tips. */
function star() {
  const outer = [], inner = [];
  for (let i = 0; i < 5; i++) {
    const a = -Math.PI / 2 + (i * 2 * Math.PI) / 5, b = a + Math.PI / 5;
    outer.push([50 + 48 * Math.cos(a), 50 + 48 * Math.sin(a)]);
    inner.push([50 + 19 * Math.cos(b), 50 + 19 * Math.sin(b)]);
  }
  const ring = outer.flatMap((o, i) => [o, inner[i]]);
  const pieces = [{ shape: "poly", points: inner }, ...outer.map((o, i) => ({ shape: "poly", points: [o, inner[(i + 4) % 5], inner[i]] }))];
  return { ring: ring.map(([x, y]) => [pct(x), pct(y)]), pieces };
}

/* A U in percent: arms 30 wide, a base from 50 down; three pieces that share edges. */
const U = {
  ring: [[0, 0], [30, 0], [30, 50], [70, 50], [70, 0], [100, 0], [100, 100], [0, 100]].map(([x, y]) => [x * 100, y * 100]),
  pieces: [
    { shape: "poly", points: [[0, 0], [30, 0], [30, 50], [0, 50]] },
    { shape: "poly", points: [[0, 50], [100, 50], [100, 100], [0, 100]] },
    { shape: "poly", points: [[70, 0], [100, 0], [100, 50], [70, 50]] }],
};

const node = (id, hit, extra = {}) => ({ type: "box", id, width: 105, height: 105, style: { "background-color": "surface-2" }, hit, on: { tap: `${id}.tap` }, ...extra });
const verbs = (frames) => frames.flatMap((f) => f.fev).map((e) => e.verb).join(",");

/* One tap at (x, y), and what it reported. */
function tapAt(p, x, y) {
  const at = `${x},${y}`;
  return verbs([p.frame(40, `${at},1`), p.frame(100, `${at},0`)]);
}

async function shapes() {
  const s = star();
  const p = await panel(doc({ type: "col", padding: 20, children: [node("star", s.pieces), node("u", U.pieces)] }));
  const w = p.frame(1000, null, false).w;
  const st = w.star, u = w.u;
  check(st.w === 105 && st.h === 105, `the star is a 105 px box (${st.w}x${st.h})`);
  check(tapAt(p, st.x + 52, st.y + 52) === "star.tap", "a tap at the star's centre fires it");
  check(tapAt(p, st.x + 52, st.y + 8) === "star.tap", "a tap near the top tip fires it");
  check(tapAt(p, st.x + 3, st.y + 3) === "", "a tap in the star's box corner, outside the shape, fires nothing");
  check(tapAt(p, st.x + 36, st.y + 12) === "", "a tap in the notch between two arms fires nothing");
  check(tapAt(p, u.x + 15, u.y + 20) === "u.tap" && tapAt(p, u.x + 90, u.y + 20) === "u.tap", "a tap on either arm of the U fires it");
  check(tapAt(p, u.x + 52, u.y + 85) === "u.tap", "a tap on the U's base fires it");
  check(tapAt(p, u.x + 52, u.y + 20) === "", "a tap inside the U's notch fires nothing: it is a U, not its bounding rectangle");
  check(tapAt(p, u.x + 52, u.y + 49) === "" && tapAt(p, u.x + 52, u.y + 52) === "u.tap", "the notch ends at the base: 49 px down is outside, 52 inside");

  let wrong = 0, inside = 0, firstWrong = "";
  let seed = 7;
  const rnd = (n) => { seed = (Math.imul(seed, 1103515245) + 12345) >>> 0; return (seed >>> 8) % n; };
  for (let i = 0; i < 1000; i++) {
    const star_ = i % 2 === 0, b = star_ ? st : u;
    const x = rnd(b.w), y = rnd(b.h);
    const want = inRing(star_ ? s.ring : U.ring, unit(x, y, b.w, b.h));
    const got = tapAt(p, b.x + x, b.y + y) === `${star_ ? "star" : "u"}.tap`;
    inside += want;
    if (got !== want) { wrong++; firstWrong ||= `${star_ ? "star" : "u"} (${x},${y}) wanted ${want}`; }
  }
  check(wrong === 0 && inside > 300 && inside < 800, `1000 random taps on the star and the U agree with a reference that never sees the pieces (${wrong} wrong, ${inside} inside ${firstWrong})`);
}

async function round() {
  const p = await panel(doc({ type: "col", padding: 20, gap: 10, children: [
    node("disc", { shape: "circle", at: [50, 50], radius: 50 }, { width: 160, height: 60 }),
    node("oval", { shape: "ellipse", at: [50, 50], radius: [50, 50] }, { width: 160, height: 60 })] }));
  const w = p.frame(1000, null, false).w;
  const d = w.disc, o = w.oval;
  check(tapAt(p, d.x + 80, d.y + 30) === "disc.tap" && tapAt(p, d.x + 80, d.y + 3) === "disc.tap", "a circle fills the shorter side, top to bottom");
  check(tapAt(p, d.x + 20, d.y + 30) === "" && tapAt(p, d.x + 140, d.y + 30) === "", "and is round in a wide box: its left and right are outside");
  check(tapAt(p, d.x + 80 + 28, d.y + 30) === "disc.tap" && tapAt(p, d.x + 80 + 33, d.y + 30) === "", "its radius is 30 px: 28 px out hits, 33 px out does not");
  check(tapAt(p, o.x + 5, o.y + 30) === "oval.tap" && tapAt(p, o.x + 3, o.y + 3) === "", "an ellipse fills the width and its corner is outside");
}

/* A 100 x 40 box in two halves and a square cut on its diagonal: every pixel of the cut is live. */
async function seams() {
  const halves = [{ shape: "poly", points: [[0, 0], [50, 0], [50, 100], [0, 100]] }, { shape: "poly", points: [[50, 0], [100, 0], [100, 100], [50, 100]] }];
  const diag = [{ shape: "poly", points: [[0, 0], [100, 0], [100, 100]] }, { shape: "poly", points: [[0, 0], [100, 100], [0, 100]] }];
  const p = await panel(doc({ type: "row", padding: 20, gap: 20, children: [
    node("halves", halves, { width: 101, height: 40 }), node("diag", diag, { width: 41, height: 41 })] }));
  const w = p.frame(1000, null, false).w;
  const h = w.halves, g = w.diag;
  let dead = [];
  for (let y = 0; y < h.h; y++) for (const x of [49, 50, 51]) if (tapAt(p, h.x + x, h.y + y) !== "halves.tap") dead.push(`${x},${y}`);
  check(dead.length === 0, `every pixel along the seam of two halves, and one either side, fires (${dead.slice(0, 4)})`);
  dead = [];
  for (let i = 0; i < g.w; i++) for (const d of [-1, 0, 1]) {
    const x = i, y = i + d;
    if (y >= 0 && y < g.h && tapAt(p, g.x + x, g.y + y) !== "diag.tap") dead.push(`${x},${y}`);
  }
  check(dead.length === 0, `every pixel on the diagonal cut of a square, and beside it, fires (${dead.slice(0, 4)})`);
  /* 8 px stays under the 2 mm (12 px at 150 dpi) past which a stroke is no tap (UI-197) */
  const y = h.y + 20, pressAt = `${h.x + 46},${y}`, releaseAt = `${h.x + 54},${y}`;
  const walk = verbs([p.frame(40, `${pressAt},1`), p.frame(40, `${h.x + 48},${y},1`), p.frame(40, `${h.x + 52},${y},1`), p.frame(40, `${releaseAt},1`),
    p.frame(100, `${releaseAt},0`)]);
  check(walk === "halves.tap", `a press in one half, a short walk over the seam and a release in the other is one tap (${walk})`);
  const onSeam = verbs([p.frame(40, `${h.x + 50},${y},1`), p.frame(100, `${h.x + 50},${y},0`)]);
  check(onSeam === "halves.tap", `a press on the seam pixel is one tap (${onSeam})`);
}

/* A hold is the node's too: the finger walks over the seam while the press is held, and one hold reports. */
async function holds() {
  const halves = [{ shape: "poly", points: [[0, 0], [50, 0], [50, 100], [0, 100]] }, { shape: "poly", points: [[50, 0], [100, 0], [100, 100], [50, 100]] }];
  const p = await panel(doc({ type: "col", padding: 20, children: [node("hh", halves, { width: 101, height: 40, on: { hold: "hh.hold" } })] }));
  const b = p.frame(1000, null, false).w.hh, y = b.y + 20;
  const at = (x) => `${b.x + x},${y}`;
  const f = [p.frame(60, `${at(10)},1`), p.frame(60, `${at(40)},1`), p.frame(60, `${at(60)},1`), p.frame(300, `${at(70)},1`), p.frame(300, `${at(70)},1`), p.frame(60, `${at(70)},0`)];
  check(verbs(f) === "hh.hold", `a hold that starts in one piece and walks to the other reports once (${verbs(f)})`);
  const q = verbs([p.frame(60, `${at(10)},1`), p.frame(300, `${at(10)},1`), p.frame(300, `${at(10)},1`), p.frame(60, `${at(10)},0`)]);
  check(q === "hh.hold", `a hold in one piece reports once (${q})`);
}

/* The memory a shaped node takes is under what the cap allows: LumiLang's heap after the build, where a record keeps its
 * shape's pieces, less what the same `hit` costs as document on a node with no press, which keeps its box. lumilangcheck
 * charges a flat pool, so no charge per shape bounds it. */
async function heap() {
  const live = async (hit, pressless) => {
    const p = await panel(doc({ type: "col", children: [node("k", hit, { width: 100, height: 100, ...(pressless ? { on: undefined } : {}) })] }));
    const lumilang = p.frame(1000, null, false).out.split("\n").filter((l) => l.startsWith("@@LUMILANG ")).map((l) => JSON.parse(l.slice("@@LUMILANG ".length)));
    return lumilang[lumilang.length - 1].heap_live;
  };
  const press = await live(undefined) - await live(undefined, true);
  const bound = 32 + 2 * (1 + HIT_MAX_PIECES * (1 + 2 * HIT_MAX_VERTS));   /* the grab block's header, slot and rounding, and its int16 words */
  for (const [what, hit] of [["a circle", { shape: "circle", at: [50, 50], radius: 50 }], ["a U", U.pieces], ["a star", star().pieces]]) {
    const took = (await live(hit)) - (await live(hit, true)) - press;
    check(took > 0 && took <= bound, `${what} takes ${took} B of LumiLang's heap, under the ${bound} B of the largest shape the cap allows`);
  }
}

/* A drag node shaped as a U (its pieces are one area): the stroke goes down the left arm, through the notch and up the right one. */
async function dragUnion() {
  const drag = { x: { set: "vol", min: 0, max: 100, step: 1 } };
  const track = (id, hit, extra = {}) => ({ type: "box", id, width: 105, height: 105, padding: 0, style: { "background-color": "surface-2" }, hit,
    drag, on: { "drag-end": `${id}.set`, "drag-cancel": `${id}.cancel` }, ...extra });
  const p = await panel(doc({ type: "row", padding: 20, gap: 30, children: [track("ud", U.pieces), track("rd", undefined)] }));
  p.setState({ vol: 10 });
  const w = p.frame(1000, null, false).w;
  const u = w.ud, r = w.rd;
  /* what a stroke reports on a box, as `verb=value`, rebased so a U and a rectangle can be compared */
  const run = (b, rel) => {
    p.setState({ vol: 10 });
    const at = rel.map(([x, y]) => `${b.x + x},${b.y + y}`);
    const fr = [p.frame(50, `${at[0]},1`), ...at.slice(1).map((q) => p.frame(50, `${q},1`)), p.frame(50, `${at[at.length - 1]},0`)];
    return fr.flatMap((f) => f.fev).map((e) => `${e.verb.replace(/^[a-z]+\./, "")}=${e.value}`).join(",");
  };
  const same = (what, rel) => {
    const got = run(u, rel), want = run(r, rel);
    check(/^set=\d+$/.test(got) && got === want, `${what}: one drag that reports once, as a rectangle's does ("${got}" vs "${want}")`);
  };
  same("a drag from the left arm through the notch to the right arm", [[10, 20], [30, 20], [50, 20], [70, 20], [90, 20]]);
  same("a drag along the base, over the seams of its pieces", [[10, 85], [40, 85], [50, 85], [60, 85], [90, 85]]);
  same("a drag that leaves through the notch, above the box, and returns", [[10, 20], [30, 20], [50, 5], [80, 90], [90, 20]]);
  const none = run(u, [[52, 20], [60, 20]]);
  check(none === "", `a drag pressed inside the notch starts nothing ("${none}")`);
  const seam = run(u, [[10, 50], [50, 50], [90, 50]]);
  check(/^set=\d+$/.test(seam), `a drag along the seam row between the arms and the base is one drag ("${seam}")`);
}

/* A clickable child in a shaped drag answers a tap as in a rectangular one. */
async function childInNotch() {
  const drag = { x: { set: "vol", min: 0, max: 100, step: 1 } };
  const track = (id, hit) => ({ type: "box", id, width: 105, height: 105, padding: 0, style: { "background-color": "surface-2" }, hit, drag,
    on: { "drag-end": `${id}.set` }, children: [{ type: "box", id: `${id}_kid`, width: 20, height: 20, at: [50, 20], on: { tap: `${id}_kid.tap` } }] });
  const p = await panel(doc({ type: "row", padding: 20, gap: 30, children: [track("ud", U.pieces), track("rd", undefined)] }));
  p.setState({ vol: 10 });
  const w = p.frame(1000, null, false).w;
  const a = tapAt(p, w.ud.x + 52, w.ud.y + 21).replace(/^ud/, "x"), b = tapAt(p, w.rd.x + 52, w.rd.y + 21).replace(/^rd/, "x");
  check(a === b && a !== "", `a clickable child in a U's notch answers a tap as in a rectangle ("${a}" vs "${b}")`);
}

/* A tap node loses the press leaving its shape exactly as a rectangle does: the U along the notch is compared with a box. */
async function leaving() {
  const p = await panel(doc({ type: "row", padding: 20, gap: 30, children: [node("ut", U.pieces), node("rt", undefined)] }));
  const w = p.frame(1000, null, false).w;
  const u = w.ut, r = w.rt;
  const stroke = (b, pts) => verbs([p.frame(40, `${b.x + pts[0][0]},${b.y + pts[0][1]},1`), ...pts.slice(1).map(([x, y]) => p.frame(40, `${b.x + x},${b.y + y},1`)),
    p.frame(100, `${b.x + pts[pts.length - 1][0]},${b.y + pts[pts.length - 1][1]},0`)]);
  const viaNotch = stroke(u, [[10, 20], [30, 20], [50, 20], [70, 20], [90, 20]]);
  const viaOutside = stroke(r, [[10, 20], [-20, 20], [-20, 60], [30, 60], [90, 20]]);
  check(viaNotch.replace(/^ut/, "x") === viaOutside.replace(/^rt/, "x"), `leaving a U through its notch and coming back ends as leaving a rectangle and coming back does ("${viaNotch}" vs "${viaOutside}")`);
  const back = stroke(u, [[26, 20], [34, 20], [26, 20]]), backRect = stroke(r, [[4, 20], [-4, 20], [4, 20]]);
  check(back.replace(/^ut/, "x") === backRect.replace(/^rt/, "x"), `a short slip into the notch and back ends as a short slip off a rectangle and back does ("${back}" vs "${backRect}")`);
  const same = stroke(u, [[15, 46], [15, 50], [15, 54]]);
  check(same === "ut.tap", `a short stroke inside the U from its arm into its base is one tap (${same})`);
}

/* A shaped node takes no grab pad: a 4 mm key is caught 1 mm outside its box, a 4 mm shaped one is not. */
async function noPad() {
  const full = [{ shape: "poly", points: [[0, 0], [100, 0], [100, 100], [0, 100]] }];
  const key = (id, hit) => ({ type: "box", id, width: "4mm", height: "4mm", style: { "background-color": "surface-2" }, on: { tap: `${id}.tap` }, ...(hit ? { hit } : {}) });
  const p = await panel(doc({ type: "row", padding: 40, gap: "10mm", children: [key("plain"), key("shaped", full)] }));
  const w = p.frame(1000, null, false).w;
  check(tapAt(p, w.plain.x - 6, w.plain.y + 12) === "plain.tap", "a plain 4 mm key is caught 1 mm outside its box");
  check(tapAt(p, w.shaped.x - 6, w.shaped.y + 12) === "" && tapAt(p, w.shaped.x + 12, w.shaped.y + 12) === "shaped.tap", "a shaped 4 mm key takes no pad: 1 mm outside is not it, its own area is");
}

/* The device says what it refused, in a named message, and the node keeps its rectangle. */
async function refusals() {
  const bad = (id, hit, extra) => node(id, hit, extra);
  const short = { shape: "poly", points: [[0, 0], [100, 0]] };
  const p = await panel(doc({ type: "row", padding: 10, gap: 6, children: [
    bad("short", short, { width: 60, height: 60 }),
    bad("many", Array.from({ length: 9 }, () => ({ shape: "circle", at: [50, 50], radius: 10 })), { width: 60, height: 60 }),
    bad("noPress", { shape: "circle", at: [50, 50], radius: 50 }, { width: 60, height: 60, on: undefined })] }));
  const f = p.frame(1000, null, false);
  const log = f.out + f.log;
  check(/hit area refused \(fault 4 at piece 0/.test(log), "a poly of two points is logged as code 4 at piece 0, against the cap of 3 to 8");
  check(/hit area refused \(fault 3 at piece 0/.test(log), "nine pieces are logged as code 3, against the cap of eight");
  check(/hit area refused \(fault 1 at piece 0/.test(log), "a hit on a node with no press is logged as code 1");
  const w = f.w;
  check(tapAt(p, w.short.x + 30, w.short.y + 30) === "short.tap", "a refused hit leaves the node its rectangle");
}

for (const t of [shapes, round, seams, holds, heap, noPad, childInNotch, dragUnion, leaving, refusals]) await t();
console.log(`UI-88 hit shapes: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
