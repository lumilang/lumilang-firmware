/* A released local value is pending (#1468, C2): it stays on the glass until
 * the server's value equals it, or until the server's value has moved and
 * LUMILANG_SETTLE_MS (3 s) have passed since the last local write. Through
 * render.wasm's resident instance, the state re-sent every frame as the docs
 * page sends it, so a state that does not change is no new server message.
 *
 *   node panel/test/test_local_pending.mjs [render.wasm]
 *
 * A stepper tapped three times holds its value through the older answers; a
 * slider released into a transition holds through the values on the way; a
 * value the server moved away from and never reached gives way 3 s after the
 * write with no further message; two blinds, the left released while the
 * right is dragged and the server's messages carry the left one travelling,
 * leave the left one where the finger left it; a key the server never sends,
 * or keeps at a default, keeps its local value. @req UI-57
 */
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_local_pending.mjs [render.wasm]\n"
    + "Sends server answers past a released local value through render.wasm's resident instance.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_local_pending", process.argv[2]);
const doc = (root) => ({ lumilang: 1, id: "pending", root });

const slider = (key) => ({
  type: "box", id: key, width: 200, height: 30, padding: 0,
  drag: { x: { set: key, min: 0, max: 100, step: 1 } }, on: { "drag-end": `${key}.set` },
  children: [{ type: "box", id: `${key}_f`, height: "fill", width: { expr: `${key} * 1%` } }] });

/* A press at `from`% of the track, a walk to `to`%, and a lift; `during(i)` runs before each move. */
function stroke(p, box, from, to, during = () => {}) {
  const y = Math.round(box.y + box.h / 2);
  const px = (pct) => `${Math.round(box.x + (box.w - 1) * pct / 100)},${y}`;
  const out = [p.frame(50, `${px(from)},1`)];
  for (let i = 1; i <= 4; i++) {
    during(i);
    out.push(p.frame(50, `${px(from + (to - from) * i / 4)},1`));
  }
  out.push(p.frame(50, `${px(to)},0`));
  return out;
}

const fillOf = (f, key) => Math.round(f.w[`${key}_f`].w / 2);   /* the value the fill draws, of a 200 px track */

async function stepper() {
  const p = await panel(doc({ type: "row", padding: 20, gap: 20, children: [
    { type: "label", id: "shown", text: { $: "sp" } },
    { type: "box", id: "up", width: 60, height: 40, on: { tap: { set: { sp: { expr: "sp + 0.5" } }, emit: "heat.setpoint" } } }] }));
  p.setState({ sp: 21 });
  const b = p.frame(1000, null, false).w.up;
  const c = `${Math.round(b.x + b.w / 2)},${Math.round(b.y + b.h / 2)}`;
  const tap = () => { p.frame(50, `${c},1`); return p.frame(80, `${c},0`).w.shown.text; };
  const tapped = [tap(), tap(), tap()];
  check(tapped.join(" ") === "21.5 22 22.5", `three taps step 21 to 22.5 in their frames (${tapped.join(" ")})`);
  const seen = [];
  for (const sp of [21.5, 22, 22.5]) {
    p.setState({ sp });
    seen.push(p.frame(300).w.shown.text);
  }
  check(seen.join(" ") === "22.5 22.5 22.5", `the answers on the way, 21.5 and 22, leave 22.5 on the glass (${seen.join(" ")})`);
  p.setState({ sp: 20 });
  check(p.frame(50).w.shown.text === "20", "reached, the value gives way: the next server value shows");
}

async function transition() {
  const p = await panel(doc({ type: "col", padding: 20, children: [slider("vol")] }));
  p.setState({ vol: 10 });
  const box = p.frame(1000, null, false).w.vol;
  const f = stroke(p, box, 10, 75);
  check(f[f.length - 1].fev.length === 1 && f[f.length - 1].fev[0].value === 75, "the release reports 75");
  const seen = [];
  for (const vol of [20, 40, 60, 74]) {
    p.setState({ vol });
    seen.push(fillOf(p.frame(400), "vol"));
  }
  check(seen.every((v) => v === 75), `a transition's values on the way leave the fill at 75 (${seen.join(" ")})`);
  p.setState({ vol: 75.0000001 });
  check(fillOf(p.frame(400), "vol") === 75, "75.0000001 reaches 75: numbers equal to 6 significant digits");
  p.setState({ vol: 30 });
  check(fillOf(p.frame(50), "vol") === 30, "reached, the local value gave way: a later server value shows at once");
}

async function settle() {
  const p = await panel(doc({ type: "col", padding: 20, children: [slider("vol")] }));
  p.setState({ vol: 10 });
  const box = p.frame(1000, null, false).w.vol;
  stroke(p, box, 10, 80);
  p.setState({ vol: 40 });   /* the device stopped short; no message after this one */
  const kept = [500, 1000, 1000].map((ms) => fillOf(p.frame(ms), "vol"));
  check(kept.every((v) => v === 80), `inside the settle time the local 80 stays over the server's 40 (${kept.join(" ")})`);
  const late = fillOf(p.frame(800), "vol");
  check(late === 40, `3 s after the write, with no new message, the server's 40 shows (${late})`);
  stroke(p, box, 40, 60);
  p.setState({ vol: 50 });
  const rewrote = [1500, 1000].map((ms) => fillOf(p.frame(ms), "vol"));
  check(rewrote.every((v) => v === 60), `a new write restarts the settle time (${rewrote.join(" ")})`);
  check(fillOf(p.frame(800), "vol") === 50, "and 3 s after it the server's value shows");
}

/* The living room's two blinds (#1468): the left released, the right dragged, HA's full states carrying the left travelling. */
async function blinds() {
  const p = await panel(doc({ type: "col", padding: 20, gap: 20, children: [slider("blind_w"), slider("blind_d")] }));
  let st = { blind_w: 20, blind_d: 20 };
  p.setState(st);
  const w = p.frame(1000, null, false).w;
  stroke(p, w.blind_w, 20, 60);
  const left = [];
  const travel = [25, 30, 25, 40, 35, 50];   /* intermediate and late positions, out of order */
  let k = 0;
  const send = () => {
    st = { blind_w: travel[k++ % travel.length], blind_d: st.blind_d + 3 };
    p.setState(st);
  };
  for (let round = 0; round < 2; round++) {
    const f = stroke(p, w.blind_d, 20 + round * 30, 80 - round * 30, send);
    for (const x of f) left.push(fillOf(x, "blind_w"));
  }
  check(left.every((v) => v === 60), `the released left blind stays at 60 while the right is dragged (${[...new Set(left)].join(" ")})`);
  p.setState({ ...st, blind_w: 60 });
  check(fillOf(p.frame(100), "blind_w") === 60, "and it stays once the server reaches 60");
}

/* A key the server never sends, and one it keeps at a default (a sheet's `0`), keep the local value past the settle time. */
async function neverConfirmed() {
  const p = await panel(doc({ type: "col", padding: 20, children: [
    { type: "box", id: "open", width: 60, height: 40, on: { tap: { set: { sheet: 1, extra: 7 } } } },
    { type: "label", id: "sheet", text: { $: "sheet" } }, { type: "label", id: "extra", text: { $: "extra" } }] }));
  let n = 0;
  p.setState({ sheet: 0, other: n });
  const b = p.frame(1000, null, false).w.open;
  const c = `${Math.round(b.x + b.w / 2)},${Math.round(b.y + b.h / 2)}`;
  p.frame(50, `${c},1`);
  p.frame(50, `${c},0`);
  let f;
  for (let i = 0; i < 5; i++) {
    p.setState({ sheet: 0, other: ++n });   /* unrelated server messages, the sheet's default unchanged */
    f = p.frame(1000);
  }
  check(f.w.sheet.text === "1" && f.w.extra.text === "7",
    `5 s on, a key the server keeps at its default and one it never sends hold their local values (${f.w.sheet.text}, ${f.w.extra.text})`);
}

for (const t of [stepper, transition, settle, blinds, neverConfirmed]) await t();
console.log(`C2 pending local values: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
