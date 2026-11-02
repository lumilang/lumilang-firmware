/* A press on a 3D item (`hit-items`, UI-104) lands where the item shows: through render.wasm, a red box behind a green one on a
 * turning stage. Points are found by colour in each frame: a tap on red reaches the red target, a tap on red that the
 * green box covers reaches green, the floor reaches neither (the stage's turn), and after a turn the target follows.
 *
 *   node panel/test/test_scene3d_touch.mjs [render.wasm]
 *
 * @req UI-104 @req UI-88 @req UI-57
 */
import { touchPanels } from "./touch_panel.mjs";

const { panel, check, fail } = await touchPanels("test_scene3d_touch", process.argv[2]);
const SIZE = "320x240", W = 320, H = 240;
const box = (id, at, size, cls, extra = {}) => ({ type: "cuboid", id, class: cls, position: at, size: size, ...extra });
const target = (id, item, extra = {}) => ({ type: "box", id, "hit-items": item, at: [50, 50], width: "100%", height: "100%",
  on: { tap: `${item}.tap` }, ...extra });
const DOC = {
  lumilang: 1, id: "scene3d_touch",
  classes: { red0: { "fill-color": "#c02020" }, red1: { "fill-color": "#ff3030" },
             grn0: { "fill-color": "#20a020" }, grn1: { "fill-color": "#30f030" } },
  root: { type: "box", width: "fill", height: "fill", style: { "background-color": "#000000", padding: 0 }, children: [
    { type: "box", id: "stage", width: "fill", height: "fill", style: { padding: 0 },   /* room_3d's: targets beside it */
      drag: { mode: "relative", slop: "1mm", x: { set: "yaw", min: -180, max: 180, step: 1, direction: "to-right", travel: "40mm" } },
      children: [{ type: "shapes", width: "100%", height: "100%",
        camera: { angle: { expr: "yaw" }, pitch: 30, scale: [3, 4], at: [50, 60], light: [-0.3, 0.55, 0.78],
                      levels: [0.3] },
        children: [box("red", [0, -3, 0], [8, 3, 8], "red", { hidden: { expr: "show_red == 0" } }),
                   box("grn", [2, 4, 0], [5, 3, 4], "grn", { hidden: { expr: "show_grn == 0" } })] }] },
      target("t_red", "red", { drag: { mode: "relative", y: { set: "lift", min: 0, max: 100, step: 1, direction: "to-top" } } }),
      target("t_grn", "grn"),
      { type: "label", id: "r_lift", at: [5, 5], text: { $: "lift" } }] } };
const STATE = { yaw: 0, show_red: 1, show_grn: 1, lift: 50 };

const isRed = (px, i) => px[i] > 150 && px[i + 1] < 90 && px[i + 2] < 90;
const isGrn = (px, i) => px[i + 1] > 140 && px[i] < 90 && px[i + 2] < 90;
/* The pixel nearest the centre of those `want` holds, at least 3 px inside (its neighbours hold too). */
function find(px, want, not = null) {
  const pts = [];
  for (let y = 3; y < H - 3; y++)
    for (let x = 3; x < W - 3; x++) {
      const ok = (dx, dy) => want(px, 3 * ((y + dy) * W + x + dx)) && (!not || not(x + dx, y + dy));
      if (ok(0, 0) && ok(3, 0) && ok(-3, 0) && ok(0, 3) && ok(0, -3)) pts.push([x, y]);
    }
  if (!pts.length) return null;
  const cx = pts.reduce((s, p) => s + p[0], 0) / pts.length, cy = pts.reduce((s, p) => s + p[1], 0) / pts.length;
  return pts.sort((a, b) => Math.hypot(a[0] - cx, a[1] - cy) - Math.hypot(b[0] - cx, b[1] - cy))[0];
}
async function shown(state) {
  const p = await panel(DOC, "colour", SIZE);
  p.setState(state);
  return { p, f: p.frame(1000, null, false) };
}
/* A stroke at [x, y]: the moves (dx, dy), then a lift; the verbs reported and the state keys written. */
function stroke(p, [x, y], moves = []) {
  const fr = [p.frame(33, `${x},${y},1`)];
  for (const [dx, dy] of moves) fr.push(p.frame(33, `${x + dx},${y + dy},1`));
  const [lx, ly] = moves.length ? moves[moves.length - 1] : [0, 0];
  fr.push(p.frame(33, `${x + lx},${y + ly},0`), p.frame(400));
  return { verbs: fr.flatMap((f) => f.fev.map((e) => e.verb)), fev: fr.flatMap((f) => f.fev) };
}
const taps = (r, v) => r.verbs.filter((x) => x === v).length;

/* 1. Red where it shows: its target alone takes the tap. */
{
  const { p, f } = await shown(STATE);
  const at = find(f.px, isRed);
  const r = at && stroke(p, at);
  check(at && taps(r, "red.tap") === 1 && taps(r, "grn.tap") === 0, `a tap on the red box's pixels reaches red only (${at}, ${r && r.verbs})`);
}
/* 2. Red that green covers: green takes it. The red box alone shows where red lies. */
{
  const alone = (await shown({ ...STATE, show_grn: 0 })).f.px;
  const { p, f } = await shown(STATE);
  const at = find(f.px, isGrn, (x, y) => isRed(alone, 3 * (y * W + x)));
  const r = at && stroke(p, at);
  check(at && taps(r, "grn.tap") === 1 && taps(r, "red.tap") === 0, `a tap where green covers red reaches green, not red (${at}, ${r && r.verbs})`);
}
/* 3. The floor: neither target; a sideways drag there turns the stage. */
{
  const { p } = await shown(STATE);
  const r = stroke(p, [8, 8]);
  check(taps(r, "red.tap") + taps(r, "grn.tap") === 0, `a tap off both boxes reaches neither (${r.verbs})`);
  const q = await shown(STATE);
  stroke(q.p, [8, 120], [[10, 0], [30, 0], [60, 0]]);
  const after = q.p.frame(33);
  const moved = find(after.px, isRed), before = find(q.f.px, isRed);
  check(moved && before && (moved[0] !== before[0] || moved[1] !== before[1]), `a drag on the floor turns the scene (red ${before} -> ${moved})`);
}
/* 4. Turned: the targets follow the projected faces at every quarter. */
for (const yaw of [45, 90, 135, 180, -90]) {
  const { p, f } = await shown({ ...STATE, yaw });
  const at = find(f.px, isRed), r = at && stroke(p, at);
  const g = find(f.px, isGrn), q = g && stroke((await shown({ ...STATE, yaw })).p, g);
  check(at && taps(r, "red.tap") === 1 && taps(r, "grn.tap") === 0 && (!g || (taps(q, "grn.tap") === 1 && taps(q, "red.tap") === 0)),
    `yaw ${yaw}: red at ${at} and green at ${g} each reach their own target`);
}
/* 5. A vertical drag on red writes its key (plain y), and the stage does not turn. */
{
  const { p, f } = await shown(STATE);
  const at = find(f.px, isRed);
  stroke(p, at, [[0, -6], [0, -20], [0, -40]]);
  const g = p.frame(33);
  const now = find(g.px, isRed), lift = Number(g.w.r_lift.text);
  check(now && now[0] === at[0] && now[1] === at[1] && lift > STATE.lift,
    `a vertical drag on red writes its key (lift ${STATE.lift} -> ${lift}) and does not turn the stage (red ${at} -> ${now})`);
}
console.log(fail.length ? `${fail.length} failure(s)` : "scene3d touch: ok");
process.exitCode = fail.length ? 1 : 0;
