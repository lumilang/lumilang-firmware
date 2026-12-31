/* The drag gesture through render.wasm's resident instance: real touch
 * samples on the real LVGL click path, a press, moves and a release a frame
 * apart, the state re-sent every frame as the docs page sends it.
 *
 *   node panel/test/test_drag_gesture.mjs [render.wasm]
 *
 * A slider follows the finger with no report, holds a server value sent
 * mid-drag, and reports the snapped value once on release; a tap below the
 * slop sets a slider where it landed, and moves no knob or relative fader; in a scroller a vertical start
 * goes to the scroll and a vertical flick after the drag took the press stays the drag's; a drag from a scroller's plain content scrolls it, and a tap
 * and a slider drag straight after work; a thin track is grabbed in its pad; a fader narrower than its padding follows the finger both ways; a
 * 270-degree knob maps twelve o'clock to the middle of 16-30 in 0.5 steps; a
 * relative knob holds in its dead zone and leaves it without a jump; a
 * finger circling a padded knob on its rim turns it by the angle alone; a
 * finger that leaves a knob and goes up or down beside it, either side, raises or lowers it by height alone; a
 * relative `travel` fader; a window dragged by its own title bar follows the finger exactly; a cyclic ring spun relative wraps and keeps its
 * children's taps below the slop; `on.drag` is throttled; a grey panel tracks nothing until release; `set` writes
 * local state on a tap, an expression `set` steps and clamps a value in the
 * tap's frame and the `emit` beside it reports it; one press sends one gesture's commands, a drag's, a hold's or a tap's; an arc bound to a dragged key, eased or not, draws
 * the dragged value in the same frame and still eases a server change; a
 * component-instanced slider beside expression flags follows every move; an instance whose scoped key is too long is not dragged, and never writes the shared one;
 * a `hidden` a drag flips shows and goes mid-drag; a fast flick from rest turns turntable_house. @req UI-57 @req UI-68 @req UI-58 @req UI-15
 */
import { readFileSync } from "node:fs";
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_drag_gesture.mjs [render.wasm]\n"
    + "Drives drag sequences (press, move, release, cancel) through render.wasm's resident instance.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_drag", process.argv[2]);

const SLIDER = (extra = {}) => ({
  type: "box", id: "vol", width: 200, height: 40, padding: 0,
  style: { "background-color": "surface-2" },
  drag: { x: { set: "vol", min: 0, max: 100, step: 1 } }, on: { "drag-end": "vol.set", ...extra },
  children: [
    { type: "box", id: "fill", height: "fill", width: "{vol * 1%}", style: { "background-color": "accent" } },
    { type: "box", id: "thumb", width: 10, height: 10, at: { x: "{vol}", y: 50 } }] });
const doc = (root) => ({ lumilang: 1, id: "drag", root });

/* A press at `x`% of the track, a walk to `to`%, and a release. */
function stroke(p, box, from, to, { steps = 4, ms = 50, before } = {}) {
  const y = Math.round(box.y + box.h / 2);
  const px = (pct) => `${Math.round(box.x + (box.w - 1) * pct / 100)},${y}`;
  const out = [p.frame(ms, `${px(from)},1`)];
  for (let i = 1; i <= steps; i++) out.push(p.frame(ms, `${px(from + (to - from) * i / steps)},1`));
  if (before) before();
  out.push(p.frame(ms, `${px(to)},1`));
  out.push(p.frame(ms, `${px(to)},0`));
  return out;
}

async function slider() {
  const p = await panel(doc({ type: "col", padding: 20, children: [SLIDER()] }));
  p.setState({ vol: 10 });
  const box = p.frame(1000, null, false).w.vol;
  check(box.gesture === "exclude", `a drag node claims its rectangle from the gesture strips (${box.gesture})`);
  const tap = stroke(p, box, 50, 50, { steps: 0 });
  const tapped = tap.flatMap((x) => x.fev);
  check(Math.abs(tap[1].w.fill.w - 20) <= 2 && Math.abs(tap[2].w.fill.w - 100) <= 2 && tapped.length === 1 && tapped[0].value === 50,
    `a tap sets the slider where it landed and reports it once on release (fill ${tap[1].w.fill.w} -> ${tap[2].w.fill.w}, ${JSON.stringify(tapped)})`);
  p.setState({ vol: 50 });   /* the server reaches the tap's 50 (#1468), then moves on */
  p.frame(50);
  p.setState({ vol: 10 });
  p.frame(50);
  const f = stroke(p, box, 25, 75, { before: () => p.setState({ vol: 90 }) });
  check(Math.abs(f[0].w.fill.w - 20) <= 2 && f[0].fev.length === 0, `a press below the slop leaves the fill at 10, with no report (fill ${f[0].w.fill.w})`);
  const mid = f[2];
  check(Math.abs(mid.w.fill.w - 100) <= 2, `the fill follows the finger mid-drag (fill ${mid.w.fill.w}, want 100)`);
  check((mid.w.thumb.state || []).includes("dragging") && !(f[f.length - 1].w.thumb.state || []).includes("dragging"),
    `the thumb inside the drag is \`dragging\` while the finger moves it, and not after (${JSON.stringify(mid.w.thumb.state)})`);
  const held = f[f.length - 2];
  check(Math.abs(held.w.fill.w - 150) <= 2, `a server value sent mid-drag is held back (fill ${held.w.fill.w}, want 150, server said 90)`);
  const reports = f.flatMap((x) => x.fev);
  check(reports.length === 1 && reports[0].verb === "vol.set" && reports[0].from === "vol" && reports[0].value === 75,
    `release reports the snapped value once, from its key (${JSON.stringify(reports)})`);
  check(Math.abs(f[f.length - 1].w.fill.w - 150) <= 2, "released, the local value stays");
  p.setState({ vol: 75 });
  check(Math.abs(p.frame(50).w.fill.w - 150) <= 2, "the server's echo changes nothing on the glass");
  p.setState({ vol: 30 });
  check(Math.abs(p.frame(50).w.fill.w - 60) <= 2, "a later server value shows again");
}

async function cancel() {
  const tall = Array.from({ length: 6 }, (_, i) => ({ type: "box", id: `pad${i}`, height: 80 }));
  const dragPanel = await panel(doc({ type: "col", id: "page", scroll: "y", height: "fill", padding: 20, children: [SLIDER({ "drag-cancel": "vol.cancel" }), ...tall] }));
  dragPanel.setState({ vol: 40 });
  const box = dragPanel.frame(1000, null, false).w.vol;
  const x = Math.round(box.x + box.w * 0.6), y = Math.round(box.y + box.h / 2);
  const out = [dragPanel.frame(50, `${x},${y},1`)];
  check(Math.abs(out[0].w.fill.w - 80) <= 2, `in a scroller an absolute press waits for the slop (fill ${out[0].w.fill.w}, want 80)`);
  for (let step = 1; step <= 6; step++) out.push(dragPanel.frame(50, `${x},${y - step * 12},1`));
  out.push(dragPanel.frame(50, `${x},${y - 72},0`));
  const handed = out.flatMap((f) => f.fev);
  const page = out[out.length - 1].w.vol;
  check(handed.length === 0 && page.y < box.y - 20 && Math.abs(out[out.length - 1].w.fill.w - 80) <= 2,
    `a vertical start goes to the page scroll, with no report and the fill unchanged (${JSON.stringify(handed)}, y ${box.y} -> ${page.y})`);
  dragPanel.setState({ vol: 40 });
  const released = dragPanel.frame(1000, null, false).w.vol;
  const y2 = Math.round(released.y + released.h / 2);
  const flick = [dragPanel.frame(50, `${x},${y2},1`), dragPanel.frame(50, `${x + 24},${y2},1`)];
  for (let step = 1; step <= 6; step++) flick.push(dragPanel.frame(50, `${x + 24},${y2 - step * 12},1`));
  flick.push(dragPanel.frame(50, `${x + 24},${y2 - 72},0`));
  const cancels = flick.flatMap((f) => f.fev).filter((e) => e.verb === "vol.cancel");
  const ends = flick.flatMap((f) => f.fev).filter((e) => e.verb === "vol.set");
  check(Math.abs(flick[1].w.fill.w - 144) <= 3, `past the slop along the track the drag takes the press (fill ${flick[1].w.fill.w}, want 144)`);
  check(cancels.length === 0 && ends.length === 1 && flick.every((frame) => frame.w.vol.y === released.y),
    `a vertical flick after it took the press stays the drag's: no scroll, no cancel, one report (${JSON.stringify(flick.flatMap((f) => f.fev))})`);
}

/* A drag that starts on a scroller's plain content scrolls it; a tap straight after, and a slider scrolled into view, work. @req UI-5 */
async function scrolled() {
  const pads = (k) => Array.from({ length: 4 }, (_, i) => ({ type: "box", id: `${k}${i}`, height: 80, children: [{ type: "text", text: "card" }] }));
  const p = await panel(doc({ type: "col", id: "page", scroll: "y", height: "fill", padding: 20, children: [
    ...pads("a"), { type: "box", id: "key", width: 120, height: 40, on: { tap: "key.tap" } }, SLIDER(), ...pads("b")] }));
  p.setState({ vol: 40 });
  const first = p.frame(1000, null, false).w;
  const x = Math.round(first.a1.x + first.a1.w / 2), y = Math.round(first.a1.y + first.a1.h / 2);
  const out = [];
  for (let n = 0; n < 2; n++) {   // twice: the second starts where the first left other content
    out.push(p.frame(33, `${x},${y},1`));
    for (let i = 1; i <= 10; i++) out.push(p.frame(33, `${x},${y - i * 12},1`));
    out.push(p.frame(33, `${x},${y - 120},0`));
  }
  const at = out[out.length - 1].w;
  check(first.a1.clickable === false && at.key.y < first.key.y - 200 && out.every((f) => f.fev.length === 0),
    `two drags from a scroller's plain content each scroll it, with no report (key y ${first.key.y} -> ${at.key.y})`);
  const k = [at.key.x + at.key.w / 2, at.key.y + at.key.h / 2].map(Math.round);
  const tap = [p.frame(33, `${k},1`), p.frame(33, `${k},0`)].flatMap((f) => f.fev);
  check(tap.length === 1 && tap[0].verb === "key.tap", `a tap straight after the scroll ends reports once (${JSON.stringify(tap)})`);
  const dragged = stroke(p, at.vol, 25, 75, { ms: 33 }).flatMap((f) => f.fev);
  check(dragged.length === 1 && dragged[0].verb === "vol.set" && dragged[0].value === 75,
    `a slider scrolled into view follows a drag and reports once (${JSON.stringify(dragged)})`);
}

/* A 3 mm track and a 7 mm one: the default pad grows the thin one's grab area to 7 mm. */
async function pad() {
  const thin = (id, height, zone) => ({ ...SLIDER({ "drag-end": `${id}.set` }), id, height, ...(zone ? { drag: { zone, x: SLIDER().drag.x } } : {}) });
  const p = await panel(doc({ type: "col", padding: 40, gap: 60, children: [thin("a", "3mm"), thin("b", "3mm", { pad: 0 }), thin("c", "7mm")] }));
  p.setState({ vol: 10 });
  const w = p.frame(1000, null, false).w;
  const grab = (b, above) => {
    const y = b.y - above, x = b.x + 40;
    const f = [p.frame(50, `${x},${y},1`), p.frame(50, `${x + 30},${y},1`), p.frame(50, `${x + 30},${y},0`)];
    return f.flatMap((z) => z.fev).map((e) => e.verb).join(",");
  };
  check(grab(w.a, 6) === "a.set", "a press 1 mm off a 3 mm track drags it");
  check(grab(w.a, 24) === "", "one 4 mm off does not");
  check(grab(w.b, 6) === "", "`zone.pad: 0` keeps the grab area to the box");
  check(grab(w.c, 6) === "", "a 7 mm track gets no pad");
}

/* A fader narrower than its padding (audio_mixer on a 320x240 panel: 11 px wide, 2.5 mm padded) has no content width; its drag still follows the finger down its height, both ways, and a tap lands where it was made. */
async function narrowFader() {
  const FADER = { type: "box", id: "fader", width: 11, height: 120, padding: "2.5mm",
    drag: { y: { set: "v", min: -60, max: 10, step: 0.5, direction: "to-top" } }, on: { "drag-end": "v.set" },
    children: [{ type: "box", id: "cap", width: 30, height: 10, at: { x: 50, y: "{(10 - v) * 100 / 70}" } }] };
  const p = await panel(doc({ type: "col", padding: 20, children: [FADER] }));
  p.setState({ v: -25 });
  const box = p.frame(1000, null, false).w.fader;
  const x = Math.round(box.x + box.w / 2), pad = 15, top = box.y + pad, high = box.h - 2 * pad;
  const at = (v) => Math.round(top + high * (10 - v) / 70);
  const tap = (y) => { p.frame(50, `${x},${y},1`); return p.frame(50, `${x},${y},0`).fev.map((e) => e.value); };
  for (const [v, what] of [[10, "the top"], [-7.5, "a quarter down"], [-42.5, "three quarters down"], [-60, "the bottom"]]) {
    const got = tap(v === 10 ? box.y + 3 : v === -60 ? box.y + box.h - 3 : at(v));
    check(got.length === 1 && Math.abs(got[0] - v) <= 1.5, `a tap ${what} of a narrow padded fader reads ${v} (${JSON.stringify(got)})`);
  }
  const walk = (from, to) => {
    const rows = [p.frame(50, `${x},${from},1`)];
    for (let i = 1; i <= 8; i++) rows.push(p.frame(50, `${x},${Math.round(from + (to - from) * i / 8)},1`));
    return rows;
  };
  for (const [from, to, what] of [[at(0), at(-50), "down"], [at(-50), at(0), "up"]]) {
    const rows = walk(from, to).slice(2);
    const centre = (f) => f.w.cap.y + f.w.cap.h / 2;
    const near = rows.every((f, i) => Math.abs(centre(f) - Math.round(from + (to - from) * (i + 2) / 8)) <= 4);
    check(near, `the cap stays under a finger going ${what} a narrow padded fader (${rows.map((f) => Math.round(centre(f))).join(",")})`);
    p.frame(50, `${x},${to},0`);
  }
}

async function knob() {
  const k = { type: "box", id: "sp", width: 160, height: 160, padding: 0,
    drag: { angle: { gesture: "circle", set: "sp", min: 16, max: 30, step: 0.5, "min-angle": 135, "max-angle": 45 } }, on: { "drag-end": "heat.setpoint" },
    children: [{ type: "label", id: "sp_txt", text: "{sp}", at: [50, 50] },
      { type: "box", id: "dot", width: 8, height: 8, at: { radius: 42, angle: "{135 + (sp - 16) / 14 * 270}" } }] };
  const p = await panel(doc({ type: "col", padding: 20, children: [k] }));
  p.setState({ sp: 20 });
  const b = p.frame(1000, null, false).w.sp;
  const cx = b.x + b.w / 2, cy = b.y + b.h / 2;
  const at = (deg, r = 60) => `${Math.round(cx + r * Math.cos(deg * Math.PI / 180))},${Math.round(cy + r * Math.sin(deg * Math.PI / 180))}`;
  const f0 = p.frame(50, `${at(250)},1`);
  const f1 = p.frame(50, `${at(270)},1`);
  check(f0.w.sp_txt.text === "20" && f1.w.sp_txt.text === "23",
    `a press moves nothing; past the slop at twelve o'clock it reads the middle of 16-30 (${f0.w.sp_txt.text}, ${f1.w.sp_txt.text})`);
  p.frame(50, `${at(0)},1`);
  p.frame(50, `${at(30)},1`);
  const f2 = p.frame(50, `${at(60)},1`);
  const f3 = p.frame(50, `${at(90)},1`);
  check(f2.w.sp_txt.text === f3.w.sp_txt.text && Number(f3.w.sp_txt.text) > 29.5,
    `a finger going on into the gap stays at max (${f2.w.sp_txt.text}, ${f3.w.sp_txt.text})`);
  const end = p.frame(50, `${at(90)},0`).fev;
  check(end.length === 1 && end[0].value === 30, `release snaps and reports 30 (${JSON.stringify(end)})`);
  p.frame(50, `${at(180)},1`);
  const g = p.frame(50, `${at(200)},1`);
  const v = Number(g.w.sp_txt.text);
  check(v * 2 === Math.round(v * 2), `mid-drag the readout shows the snapped value (${g.w.sp_txt.text})`);
  const up = p.frame(50, `${at(200)},0`).fev;
  check(up.length === 1 && up[0].value === Math.round(v * 2) / 2 && up[0].value * 2 === Math.round(up[0].value * 2),
    `a release snaps to 0.5 steps (${v} -> ${JSON.stringify(up)})`);
  const tapKnob = [p.frame(50, `${at(90)},1`), p.frame(50, `${at(90)},0`)];
  check(tapKnob.every((f) => f.fev.length === 0 && f.w.sp_txt.text === String(up[0].value)),
    `a tap on a knob moves nothing and reports nothing (${tapKnob[1].w.sp_txt.text})`);
  const dead = p.frame(50, `${Math.round(cx + 3)},${Math.round(cy)},1`);
  check(dead.w.sp_txt.text === String(up[0].value), `a press in the dead zone changes nothing (${dead.w.sp_txt.text})`);
  p.frame(50, `${Math.round(cx + 3)},${Math.round(cy)},0`);
}

/* A padded knob (the thermostat's shape): a finger circling on the box's rim, outside the content box's circle, still turns it by the angle alone. */
async function knobPadded() {
  const k = { type: "box", id: "sp", width: 200, height: 200, padding: 20,
    drag: { angle: { gesture: "circle", set: "sp", min: 16, max: 30, step: 0.01, "min-angle": 135, "max-angle": 45 } },
    children: [{ type: "label", id: "sp_txt", text: "{sp}", at: [50, 50] }] };
  const p = await panel(doc({ type: "col", padding: 20, children: [k] }));
  p.setState({ sp: 16 });
  const b = p.frame(1000, null, false).w.sp;
  const cx = b.x + b.w / 2, cy = b.y + b.h / 2;
  const at = (deg, down = 1) => `${Math.round(cx + 95 * Math.cos(deg * Math.PI / 180))},${Math.round(cy + 95 * Math.sin(deg * Math.PI / 180))},${down}`;   // 1.19 radii of the 160 px content box, 0.95 of the box
  p.frame(33, at(135));
  let off = 0;
  for (let a = 135; a <= 405; a += 10) off = Math.max(off, Math.abs(Number(p.frame(33, at(a)).w.sp_txt.text) - (16 + (a - 135) / 270 * 14)));
  check(off < 0.3, `on the box's rim a full turn follows the finger's angle (worst ${off.toFixed(2)} of 14)`);
  p.frame(33, at(405, 0));
}

/* A knob whose padding leaves no content box on either axis maps over its whole box. */
async function knobEmptyBox() {
  const k = { type: "box", id: "sp", width: 60, height: 60, padding: 35,
    drag: { angle: { gesture: "circle", set: "sp", min: 16, max: 30, step: 0.5, "min-angle": 135, "max-angle": 45 } },
    children: [{ type: "label", id: "sp_txt", text: "{sp}", at: [50, 50] }] };
  const p = await panel(doc({ type: "col", padding: 20, children: [k] }));
  p.setState({ sp: 20 });
  const b = p.frame(1000, null, false).w.sp;
  const cx = b.x + b.w / 2, cy = b.y + b.h / 2;
  const at = (deg, down = 1) => `${Math.round(cx + 26 * Math.cos(deg * Math.PI / 180))},${Math.round(cy + 26 * Math.sin(deg * Math.PI / 180))},${down}`;
  p.frame(50, at(225));
  const up = p.frame(50, at(270)).w.sp_txt.text;
  check(up === "23", `a knob with an empty content box reads twelve o'clock as the middle of 16-30 (${up})`);
  p.frame(50, at(270, 0));
}

/* A small knob with a 2 mm grab pad (audio_mixer's): a finger circling on the pad's edge turns it its way and turns back when it reverses; the height never fights it. */
async function knobGrabPad() {
  const k = { type: "box", id: "k", width: "12mm", height: "12mm", padding: 0,
    drag: { mode: "relative", zone: { pad: "2mm", ring: { inner: "3.5mm" } }, angle: { gesture: "circle", set: "v", min: -12, max: 12, step: 0.01, "min-angle": 120, "max-angle": 60 } },
    on: { "drag-end": "v.set" }, children: [{ type: "label", id: "t", text: "{v}", at: [50, 50] }] };
  const p = await panel(doc({ type: "col", padding: 20, children: [k] }));
  p.setState({ v: 0 });
  const b = p.frame(1000, null, false).w.k;
  const cx = b.x + b.w / 2, cy = b.y + b.h / 2, rad = b.w / 2 + 11;
  const at = (deg) => `${Math.round(cx + rad * Math.cos(deg * Math.PI / 180))},${Math.round(cy + rad * Math.sin(deg * Math.PI / 180))},1`;
  const read = (deg) => Number(p.frame(50, at(deg)).w.t.text);
  const path = (from, to) => Array.from({ length: Math.abs(to - from) / 10 }, (_, i) => read(from + Math.sign(to - from) * 10 * (i + 1)));
  read(0);
  const there = path(0, -150), back = path(-150, -60);
  const steady = (a, sign, from) => a.every((v, i) => sign * (v - (i ? a[i - 1] : from)) >= 0);
  check(steady(there, -1, 0) && there[there.length - 1] < -4, `turned counter-clockwise on the pad's edge the value only falls (${there})`);
  check(steady(back, 1, there[there.length - 1]) && back[back.length - 1] > there[there.length - 1] + 2, `and turned back from the middle it only rises again (${back})`);
}

/* audio_mixer's own knob (#1377): a vertical drag moves the value by its finger travel's share of the range, up raising it, from the press (the slop's travel counts); a tap or a still press moves and reports nothing. */
async function exampleKnob() {
  const dir = new URL("../../lumilang/examples/audio_mixer/", import.meta.url);
  const p = await panel(JSON.parse(readFileSync(new URL("audio_mixer.lumi.json", dir))), "colour", { size: "800x480", dpi: 130 });
  p.setState(JSON.parse(readFileSync(new URL("audio_mixer.state.json", dir))));
  const pxmm = 130 / 25.4, k = p.frame(1000, null, false).w["ch1.gain.k"];
  const x = Math.round(k.x + k.w / 2), y = Math.round(k.y + k.h / 2);
  const reports = (dyMm) => {
    const ys = Array.from({ length: 9 }, (_, i) => Math.round(y + dyMm * pxmm * i / 8));
    ys.forEach((py) => p.frame(50, `${x},${py},1`));
    return p.frame(50, `${x},${ys[8]},0`).fev.filter((e) => e.verb === "ch1.gain.v.set").map((e) => e.value);
  };
  const [lo, hi, travel] = [-12, 12, 30];
  let v = 3;
  for (const [dy, label] of [[-10, "up"], [10, "down"], [-10, "up"]]) {
    const r = reports(dy), want = v - dy / travel * (hi - lo);   /* from the press: the slop's travel counts */
    check(r.length === 1 && Math.abs(r[0] - want) <= 0.75, `10 mm ${label} on the knob moves it ${label} by a third of its range: ${v} -> ${r} (want ${want})`);
    v = r[0];
  }
  check(reports(35)[0] === lo, "30 mm down and more runs it to its bottom and holds there");
  const strokes = [reports(-12), reports(-12), reports(-12), reports(-12)];
  check(strokes[0][0] > lo && strokes[1][0] > strokes[0][0] && strokes[3][0] === hi, `short strokes up re-grab it and climb, never jump: ${strokes} (a relative knob near the top of the glass)`);
  const tap = reports(0), held = [p.frame(50, `${x},${y},1`), p.frame(1500, `${x},${y},1`), p.frame(50, `${x},${y},0`)].flatMap((f) => f.fev);
  check(tap.length === 0 && held.length === 0, `a tap and a press held still report nothing (${tap}, ${JSON.stringify(held)})`);
}

/* A relative knob driven through its centre: held inside, re-anchored out. */
async function relKnob() {
  const k = { type: "box", id: "sp", width: 160, height: 160, padding: 0,
    drag: { mode: "relative", zone: { ring: { inner: "3.5mm" } },
      angle: { gesture: "circle", set: "sp", min: 16, max: 30, step: 0.5, "min-angle": 135, "max-angle": 45 } }, on: { "drag-end": "heat.setpoint" },
    children: [{ type: "label", id: "sp_txt", text: "{sp}", at: [50, 50] }] };
  const p = await panel(doc({ type: "col", padding: 20, children: [k] }));
  p.setState({ sp: 20 });
  const b = p.frame(1000, null, false).w.sp;
  const cx = b.x + b.w / 2, cy = b.y + b.h / 2;
  const at = (deg, r = 60) => `${Math.round(cx + r * Math.cos(deg * Math.PI / 180))},${Math.round(cy + r * Math.sin(deg * Math.PI / 180))}`;
  const seen = [[at(270), 1], [at(300), 1], [at(330), 1], [`${Math.round(cx + 3)},${Math.round(cy)}`, 1], [at(150), 1], [at(180), 1], [at(180), 0]]
    .map(([pt, down]) => p.frame(50, `${pt},${down}`));
  const txt = seen.map((f) => f.w.sp_txt.text);
  check(txt[1] === "21.5" && txt[2] === "23", `a relative knob moves by the angle turned since the press, not to the finger (${txt.slice(0, 3)})`);
  check(txt[3] === "23" && txt[4] === "23", `it holds in the dead zone and leaves it on the far side with no jump (${txt.slice(2, 5)})`);
  const through = [[at(0), 1], [`${Math.round(cx + 10)},${Math.round(cy)}`, 1], [at(180), 1], [at(200), 1], [at(200), 0]]
    .map(([pt, down]) => p.frame(50, `${pt},${down}`));
  check(through[4].fev.length === 1 && through[4].fev[0].value === 25.5,
    `a press that crosses the dead zone before the drag takes it moves by the 20 degrees after it, not from the press (${JSON.stringify(through[4].fev)}, want 25.5)`);
  check(txt[5] === "24.5" && seen[6].fev.length === 1 && seen[6].fev[0].value === 24.5, `then it moves by the turn alone (${txt[5]}, ${JSON.stringify(seen[6].fev)})`);
}

/* A finger leaves a knob and the touch stays its own: beside it, height still moves it, either side (#1268). */
async function knobBeside() {
  for (const side of [-1, 1]) {
    const name = side < 0 ? "left" : "right";
    const k = { type: "box", id: "sp", width: 160, height: 160, padding: 0,
      drag: { angle: { set: "sp", travel: 180, min: 16, max: 30, step: 0.5 } }, on: { "drag-end": "heat.setpoint" },
      children: [{ type: "label", id: "sp_txt", text: "{sp}", at: [50, 50] }] };
    const p = await panel(doc({ type: "col", padding: 20, children: [k] }));
    p.setState({ sp: 20 });
    const b = p.frame(1000, null, false).w.sp;
    const cx = Math.round(b.x + b.w / 2), cy = Math.round(b.y + b.h / 2), R = b.w / 2;
    const val = (f) => Number(f.w.sp_txt.text);
    const at = (dx, dy, down = 1) => `${Math.round(cx + side * dx)},${cy + dy},${down}`;
    for (const [dx, dy] of [[40, 0], [40, -20], [40, 0], [100, 0]]) p.frame(50, at(dx, dy));   // up first: a sideways start is the parent's scroll
    const out = p.frame(50, at(1.9 * R, 0));
    check(val(out) === 20, `${name}: leaving the knob sideways moves nothing (${out.w.sp_txt.text})`);
    const rise = [];
    for (let i = 1; i <= 9; i++) rise.push(val(p.frame(50, at(1.9 * R, -10 * i))));
    check(rise.every((v, i) => v >= (i ? rise[i - 1] : 20)) && Math.abs(rise[8] - 27) <= 0.6,
      `${name}: 90 px up beside the knob, the touch still its own, only raises it, by half the range (${rise})`);
    const fall = [];
    for (let i = 1; i <= 9; i++) fall.push(val(p.frame(50, at(1.9 * R, -90 + 10 * i))));
    check(fall.every((v, i) => v <= (i ? fall[i - 1] : rise[8])) && Math.abs(fall[8] - 20) <= 0.6,
      `${name}: and back down it only lowers it, to where it began (${fall})`);
    const end = p.frame(50, at(1.9 * R, 0, 0)).fev;
    check(end.length === 1 && Math.abs(end[0].value - 20) <= 0.6, `${name}: release reports once (${JSON.stringify(end)})`);
  }
}

/* A relative fader whose `travel` is 40 mm over a 100 px box: the finger keeps it past the edge. */
async function travel() {
  const p = await panel(doc({ type: "col", padding: 20, children: [
    { type: "box", id: "trk", width: 100, height: 40, padding: 0, on: { "drag-end": "v.set" },
      drag: { mode: "relative", x: { set: "v", min: 0, max: 100, step: 1, travel: "40mm" } } }] }));
  p.setState({ v: 10 });
  const t = p.frame(1000, null, false).w.trk;
  const y = t.y + 20;
  const tapped = [p.frame(50, `${t.x + 80},${y},1`), p.frame(50, `${t.x + 80},${y},0`)].flatMap((f) => f.fev);
  check(tapped.length === 0, `a tap on a relative fader moves nothing and reports nothing (${JSON.stringify(tapped)})`);
  [10, 22, 140].forEach((x) => p.frame(50, `${t.x + x},${y},1`));
  const end = p.frame(50, `${t.x + 140},${y},0`).fev;
  const want = 10 + Math.round(130 * 100 / 237);   /* from the press, the slop's travel too */
  check(end.length === 1 && Math.abs(end[0].value - want) <= 1, `40 mm of travel is the whole range, past the node's edge (${JSON.stringify(end)}, want ${want})`);
}

/* A window placed by `at` and dragged by its own title bar (#4186), its travel the desk's size: the bar moves under the
 * finger at every step, and the window still moves exactly as far as the finger. @req UI-57 */
async function ownGrip() {
  const screen = await panel(doc({ type: "col", padding: 20, children: [
    { type: "box", id: "desk", width: 200, height: 120, padding: 0, children: [
      { type: "col", id: "win", width: 40, height: 40, padding: 0, at: { x: "{wx}", y: "{wy}" }, children: [
        { type: "box", id: "bar", width: "fill", height: 16, padding: 0, on: { "drag-end": "win.set" },
          drag: { mode: "relative", x: { set: "wx", min: 0, max: 100, travel: 200 }, y: { set: "wy", min: 0, max: 100, travel: 120 } } }] }] }] }));
  screen.setState({ wx: 10, wy: 20 });
  const start = screen.frame(1000, null, false).w, x = start.bar.x + 20, y = start.bar.y + 8;
  const finger = "0/0 40/12 80/24 120/36 160/48";   /* x/y px from the press, one sample a step */
  const moved = [0, 1, 2, 3, 4].map((step) => screen.frame(50, `${x + 40 * step},${y + 12 * step},1`).w.win)
    .map((win) => `${win.x - start.win.x}/${win.y - start.win.y}`).join(" ");
  const end = screen.frame(50, `${x + 160},${y + 48},0`).fev.map((report) => `${report.from}=${report.value}`).join(" ");
  check(moved === finger && end === "wx=90 wy=60",
    `a window dragged by its own title bar moves with the finger: finger ${finger} px, window ${moved} px; drag-end ${end}, want wx=90 wy=60`);
}

/* A relative fader 200 px wide, 0-100, at `v`: a stroke of samples at px from its left edge, the last one the release; what drag-end reports. */
async function relStroke(v, xs, extra = {}) {
  const p = await panel(doc({ type: "col", padding: 20, children: [
    { type: "box", id: "trk", width: 200, height: 40, padding: 0, on: { "drag-end": "v.set" },
      drag: { mode: "relative", x: { set: "v", min: 0, max: 100 }, ...extra } }] }));
  p.setState({ v });
  const t = p.frame(1000, null, false).w.trk;
  xs.slice(0, -1).forEach((x) => p.frame(50, `${t.x + x},${t.y + 20},1`));
  const end = p.frame(50, `${t.x + xs.at(-1)},${t.y + 20},0`).fev;
  return end.length === 1 ? end[0].value : NaN;
}

/* The finger owns the value from the press to the release: the slop's travel counts, an end overrun is
 * come back across, and the release sample is read. @req UI-57 */
async function wholeStroke() {
  const near = (got, want) => Math.abs(got - want) <= 0.6;
  let got = await relStroke(20, [40, 44, 48, 52, 56, 60, 80, 100, 100]);
  check(near(got, 50), `a relative fader with the default 2 mm slop moves by the whole 60 px from the press, slop included (${got}, want 50)`);
  got = await relStroke(40, [40, 60, 120, 200, 140, 140]);
  check(near(got, 90), `run 40 px past max and back 60 in one stroke, it is 20 px short of max, as the finger (${got}, want 90)`);
  got = await relStroke(40, [40, 60, 120, 200, 180, 180]);
  check(near(got, 100), `and back only 20 of the 40 it overran, still at max (${got}, want 100)`);
  got = await relStroke(20, [40, 60, 180]);
  check(near(got, 90), `a flick whose last 120 px are in the release sample alone moves all 140 (${got}, want 90)`);
  const p = await panel(doc({ type: "col", padding: 20, children: [SLIDER()] }));
  p.setState({ vol: 10 });
  const box = p.frame(1000, null, false).w.vol;
  const y = Math.round(box.y + box.h / 2), x = (pct) => Math.round(box.x + (box.w - 1) * pct / 100);
  p.frame(50, `${x(20)},${y},1`);
  p.frame(50, `${x(30)},${y},1`);
  const abs = p.frame(50, `${x(90)},${y},0`).fev;
  check(abs.length === 1 && Math.abs(abs[0].value - 90) <= 1, `an absolute slider released at 90% after a move to 30% reports 90 (${JSON.stringify(abs)})`);
}

/* A drag node's hit shape is in render.wasm's dump, so a checker grades its overlap by the shape, not the box (UI-88). */
async function shapedDump() {
  const p = await panel(doc({ type: "col", padding: 20, children: [
    { type: "box", id: "h", width: 120, height: 120, padding: 0, hit: { shape: "poly", points: [[0, 0], [30, 0], [0, 30]] },
      drag: { mode: "relative", angle: { set: "a", min: 0, max: 90 } }, on: { "drag-end": "a.set" } }] }));
  const h = p.frame(1000, null, false).w.h;
  check(h.drag === true && h.hit?.length === 1 && h.hit[0].poly?.length === 6 && Math.max(...h.hit[0].poly) === 3000,
    `a shaped drag node's @@W row carries its hit pieces (${JSON.stringify(h.hit)})`);
}

async function ring() {
  const apps = ["a", "b", "c", "d"];
  const r = { type: "box", id: "ring", width: 200, height: 200, padding: 0,
    drag: { mode: "relative", angle: { gesture: "circle", set: "spin", min: 0, max: 360, step: 90, cyclic: true, "min-angle": 0, "max-angle": 360 } },
    children: [{ type: "repeat", count: 4, binding: { verb: { $: "verbs" } }, children: [
      { type: "box", id: "app", width: 30, height: 30, style: { "background-color": "accent" },
        on: { tap: { emit: { $: "verb" } } }, at: { radius: 40, angle: "{i * 90 + spin}" } }] }] };
  const p = await panel(doc({ type: "col", padding: 10, children: [r] }));
  p.setState({ spin: 0, verbs: apps.map((a) => `app.${a}`) });
  const w0 = p.frame(1000, null, false).w;
  const a0 = w0.app_0, c = w0.ring;
  const tap = `${Math.round(a0.x + a0.w / 2)},${Math.round(a0.y + a0.h / 2)}`;
  p.frame(50, `${tap},1`);
  const t = p.frame(120, `${tap},0`).fev;
  check(t.length === 1 && t[0].verb === "app.a", `a child's tap below the slop is its tap (${JSON.stringify(t)})`);
  const cx = c.x + c.w / 2, cy = c.y + c.h / 2;
  const at = (deg) => `${Math.round(cx + 80 * Math.cos(deg * Math.PI / 180))},${Math.round(cy + 80 * Math.sin(deg * Math.PI / 180))}`;
  const out = [p.frame(50, `${at(0)},1`)];
  for (const d of [10, 20, 40, 60, 80, 100]) out.push(p.frame(50, `${at(d)},1`));
  const mid = out[out.length - 1].w.app_0;
  out.push(p.frame(50, `${at(100)},0`));
  const settled = p.frame(1000).w.app_0;
  const taps = out.flatMap((f) => f.fev);
  check(taps.length === 0, `a spin is not a tap on the child it started on (${JSON.stringify(taps)})`);
  const angOf = (w) => (Math.atan2(w.y + w.h / 2 - cy, w.x + w.w / 2 - cx) * 180 / Math.PI + 360) % 360;
  check(Math.abs(angOf(mid) - 100) < 4, `past the slop at 10 degrees the ring turns with the finger, from the press (app_0 at ${angOf(mid).toFixed(1)}, want 100)`);
  const ang = angOf(settled);
  check(Math.abs(ang - 90) < 3, `released, the ring snaps to the 90-degree step (app_0 at ${ang.toFixed(1)})`);
  const again = `${Math.round(settled.x + settled.w / 2)},${Math.round(settled.y + settled.h / 2)}`;
  p.frame(50, `${again},1`);
  const t2 = p.frame(120, `${again},0`).fev;
  check(t2.length === 1 && t2[0].verb === "app.a", `the next tap after a spin is a tap again (${JSON.stringify(t2)})`);
  p.setState({ spin: 0, verbs: apps.map((a) => `app.${a}`) });
  const kept = p.frame(50).w.app_0;
  check(Math.abs(kept.x - settled.x) <= 1, "a purely local spin survives a state re-sent unchanged");
}

async function throttle() {
  const p = await panel(doc({ type: "col", padding: 20, children: [SLIDER({ drag: "vol.preview" })] }));
  p.setState({ vol: 0 });
  const box = p.frame(1000, null, false).w.vol;
  const tapped = stroke(p, box, 40, 40, { steps: 0 }).flatMap((x) => x.fev).map((e) => e.verb);
  check(tapped.join() === "vol.set", `a tap reports on.drag-end alone, not on.drag (${tapped})`);
  const f = stroke(p, box, 10, 90, { steps: 16, ms: 50 });
  const previews = f.flatMap((x) => x.fev).filter((e) => e.verb === "vol.preview");
  check(previews.length >= 2 && previews.length <= 5, `on.drag over ~850 ms of travel is throttled to 250 ms (${previews.length} reports)`);
}

async function grey() {
  const p = await panel(doc({ type: "col", padding: 20, children: [SLIDER()] }), "grey");
  p.setState({ vol: 10 });
  const box = p.frame(1000, null, false).w.vol;
  const f = stroke(p, box, 20, 80);
  check(Math.abs(f[2].w.fill.w - 20) <= 2, `a grey panel does not track live (fill ${f[2].w.fill.w}, want 20)`);
  check(Math.abs(f[f.length - 1].w.fill.w - 160) <= 2, `and writes once on release (fill ${f[f.length - 1].w.fill.w})`);
}

/* A `set` computed from state, with an `emit` beside it reporting the value. */
async function setStep() {
  const step = (d, id) => ({ type: "box", id, width: 60, height: 40,
    on: { tap: { set: { sp: `{clamp(sp ${d}, 16, 30)}` }, emit: "heat.setpoint" } } });
  const p = await panel(doc({ type: "row", padding: 20, gap: 20, children: [
    step("- 0.5", "down"), { type: "label", id: "shown", text: "{sp}" }, step("+ 0.5", "up")] }));
  p.setState({ sp: 16.5 });
  const w = p.frame(1000, null, false).w;
  const tap = (b) => {
    const c = `${Math.round(b.x + b.w / 2)},${Math.round(b.y + b.h / 2)}`;
    p.frame(50, `${c},1`);
    const f = p.frame(120, `${c},0`);
    return { shown: f.w.shown.text, fev: f.fev };
  };
  const got = [tap(w.down), tap(w.down), tap(w.up), tap(w.up)];
  check(got.map((g) => g.shown).join(" ") === "16 16 16.5 17",
    `an expression \`set\` steps the value in the tap's frame and clamps at the end (${got.map((g) => g.shown).join(" ")})`);
  const fev = got.flatMap((g) => g.fev);
  check(fev.length === 4 && fev.every((e) => e.verb === "heat.setpoint" && e.from === "sp")
    && fev.map((e) => e.value).join(" ") === "16 16 16.5 17",
    `the emit beside it reports each written value, from its key (${JSON.stringify(fev)})`);
}

async function setAction() {
  const p = await panel(doc({ type: "col", padding: 20, children: [
    { type: "box", id: "go", width: 60, height: 40, on: { tap: { set: { mode_n: 3 } } } },
    { type: "label", id: "shown", text: "{mode_n}" }] }));
  p.setState({ mode_n: 1 });
  const b = p.frame(1000, null, false).w.go;
  const c = `${Math.round(b.x + b.w / 2)},${Math.round(b.y + b.h / 2)}`;
  p.frame(50, `${c},1`);
  const f = p.frame(120, `${c},0`);
  const after = p.frame(50);
  check(after.w.shown.text === "3" && f.fev.length === 0, `a tap's set writes local state with no report (label ${after.w.shown.text})`);
}

/* One press, one gesture's commands: a drag that took the press silences its
 * hold, and a hold that fired leaves no tap and no below-slop set behind. */
async function owner() {
  const track = (id, mode, on) => ({ ...SLIDER(), id, drag: { mode, x: { set: id, min: 0, max: 100, step: 1 } }, on, children: [] });
  const cover = { "drag-end": "cover.set", hold: "cover.toggle" };
  const p = await panel(doc({ type: "col", padding: 20, gap: 10, children: [
    track("rel", "relative", cover), track("abs", "absolute", cover), track("plain", "absolute", { "drag-end": "plain.set" }),
    { type: "row", gap: 20, children: [
      { type: "box", id: "both", width: 60, height: 30, on: { tap: "both.tap", hold: "both.hold" } },
      { type: "box", id: "taps", width: 60, height: 30, on: { tap: "taps.tap" } },
      { type: "box", id: "sets", width: 60, height: 30, on: { tap: { set: { n: 2 } }, hold: { set: { n: 3 } } } },
      { type: "label", id: "n", text: "{n}" }] }] }));
  p.setState({ rel: 10, abs: 10, plain: 10, n: 1 });
  const w = p.frame(1000, null, false).w;
  const at = (box, pct) => `${Math.round(box.x + (box.w - 1) * pct / 100)},${Math.round(box.y + box.h / 2)}`;
  /* A press at `from`%, `rest` ms still, a walk to `to`% in `steps` of 50 ms, `stay` ms there, a release: every report of it. */
  const press = (box, from, to, rest, stay, steps = 4) => {
    const out = [p.frame(50, `${at(box, from)},1`)];
    for (let t = 0; t < rest; t += 100) out.push(p.frame(100, `${at(box, from)},1`));
    for (let i = 1; to !== from && i <= steps; i++) out.push(p.frame(50, `${at(box, from + (to - from) * i / steps)},1`));
    for (let t = 0; t < stay; t += 100) out.push(p.frame(100, `${at(box, to)},1`));
    out.push(p.frame(50, `${at(box, to)},0`), p.frame(50));
    return out.flatMap((f) => f.fev.map((r) => (r.value === undefined ? r.verb : `${r.verb}=${r.value}`))).join(" ");
  };
  const is = (got, want, what) => check(got === want, `${what} (${got || "nothing"}; want ${want})`);
  is(press(w.rel, 25, 75, 0, 0, 12), "cover.set=60", "a relative drag still moving at the hold time is the drag's: no hold");
  is(press(w.abs, 25, 75, 0, 0, 12), "cover.set=75", "an absolute drag still moving at the hold time is the drag's: no hold");
  is(press(w.rel, 75, 25, 0, 0), "cover.set=10", "a fast relative drag reports its set alone");
  is(press(w.rel, 25, 75, 0, 700), "cover.set=60", "a drag held still past the hold time stays the drag's: no hold");
  is(press(w.abs, 25, 75, 0, 700), "cover.set=75", "an absolute drag held still past the hold time reports its set alone");
  is(press(w.abs, 25, 25, 900, 0), "cover.toggle", "a hold on an absolute drag is the hold alone: no below-slop set");
  is(press(w.abs, 40, 40, 0, 0), "cover.set=40", "and the tap after it sets the slider again");
  is(press(w.rel, 25, 25, 900, 0), "cover.toggle", "a hold on a relative drag is the hold alone");
  is(press(w.rel, 25, 75, 600, 0), "cover.toggle", "a hold that fired below the slop keeps the press: the travel after it reports nothing");
  is(press(w.rel, 75, 25, 0, 0), "cover.set=10", "and moved nothing: the next drag starts from the same value");
  is(press(w.plain, 25, 25, 900, 0), "plain.set=25", "a slider with no hold still takes a slow tap where it landed");
  is(press(w.both, 50, 50, 600, 0), "both.hold", "a hold on a node with tap and hold is not also its tap");
  is(press(w.both, 50, 50, 0, 0), "both.tap", "the tap after a hold is a tap");
  is(press(w.taps, 50, 50, 600, 0), "taps.tap", "a slow tap on a node with no hold is still its tap");
  press(w.sets, 50, 50, 600, 0);
  is(p.frame(50).w.n.text, "3", "a hold's set is not overwritten by the tap's on release");
  press(w.sets, 50, 50, 0, 0);
  is(p.frame(50).w.n.text, "2", "and the tap's set writes on the next tap");
}

/* An arc's pixels, named by the value a fresh render draws them at. */
const crop = (px, b) => {
  const rows = [];
  for (let y = b.y; y < b.y + b.h; y++) rows.push(Buffer.from(px.subarray((y * 320 + b.x) * 3, (y * 320 + b.x + b.w) * 3)).toString("hex"));
  return rows.join("");
};

async function arcFollows(ease) {
  /* A 101 px track over 0-100, 100 px from its first pixel to its last: the finger's pixel is the value. */
  const d = doc({ type: "col", padding: 10, gap: 10, children: [
    { type: "box", id: "trk", width: 101, height: 30, padding: 0, drag: { slop: 0, x: { set: "v", min: 0, max: 100 } } },
    { type: "arc", id: "ring", width: 120, height: 120, value: { $: "v", min: 0, max: 100, ...ease } }] });
  const ref = await panel(d);
  const drawn = new Map();
  let box;
  for (let v = 0; v <= 100; v += 10) {
    ref.setState({ v });
    const f = ref.frame(1000, null, false);
    box = f.w.ring;
    drawn.set(crop(f.px, box), v);
  }
  const shows = (f) => drawn.get(crop(f.px, box)) ?? "between";
  const p = await panel(d);
  p.setState({ v: 10 });
  const t = p.frame(1000, null, false).w.trk;
  const seen = [10, 20, 30, 40, 50, 60, 70, 80].map((x) => shows(p.frame(50, `${t.x + x},${t.y + 15},1`)));
  p.frame(50, `${t.x + 80},${t.y + 15},0`);
  const tag = ease.ease ? "an eased arc" : "an arc";
  check(seen.every((v, i) => v === 10 + i * 10), `${tag} draws the dragged value in the same frame (${seen.join(" ")})`);
  p.setState({ v: 80 });   /* the server reaches the release (#1468), then sends a change */
  p.frame(50);
  p.setState({ v: 20 });
  check(shows(p.frame(50)) === "between", `${tag} still eases a server change`);
}

async function otherEase() {
  const p = await panel(doc({ type: "col", padding: 10, gap: 10, children: [
    { type: "box", id: "trk", width: 100, height: 30, padding: 0, drag: { slop: 0, x: { set: "v", min: 0, max: 100 } } },
    { type: "arc", id: "ring", width: 120, height: 120, value: { $: "w", min: 0, max: 100, ease: { duration: 600 } } }] }));
  p.setState({ v: 10, w: 0 });
  const t = p.frame(1000, null, false).w.trk;
  p.setState({ v: 10, w: 100 });
  const box = p.frame(50).w.ring;
  const seen = new Set([20, 30, 40, 50].map((x) => crop(p.frame(50, `${t.x + x},${t.y + 15},1`).px, box)));
  check(seen.size === 4, `a drag leaves another key's server sweep running (${seen.size} of 4 frames moved)`);
}

/* Seven instances of a component slider beside expression flags, 35 bound
 * properties: its fill and thumb follow every move, not only the release. */
async function instanced() {
  const vol = { params: { lo: 0, hi: 200 }, root: { type: "row", width: 300, height: 30, gap: 4, children: [
    { type: "box", id: "mute", width: 20, height: 20, checked: "{muted}",
      children: [{ type: "label", text: "m", hidden: "{muted == 0}" }] },
    { type: "label", id: "txt", text: "{v}" },
    { type: "box", id: "trk", width: 200, height: 20, padding: 0,
      drag: { x: { set: "v", min: { param: "lo" }, max: { param: "hi" }, step: 1 } }, on: { "drag-end": "set" },
      children: [
        { type: "box", id: "fill", height: "fill", width: "{(v - lo) * 100 / (hi - lo) * 1%}" },
        { type: "box", id: "thumb", width: 4, height: "fill", at: { x: "{(v - lo) * 100 / (hi - lo)}", y: 50 } }] }] } };
  const ids = ["a", "b", "c", "d", "e", "f", "g"];
  const p = await panel({ lumilang: 1, id: "drag", components: { vol },
    root: { type: "col", padding: 4, gap: 2, children: ids.map((id) => ({ type: "vol", id })) } });
  p.setState(Object.fromEntries(ids.flatMap((id) => [[`${id}.v`, 20], [`${id}.muted`, 0]])));
  const box = p.frame(1000, null, false).w["b.trk"];
  const f = stroke(p, box, 20, 80, { steps: 6 });
  const moves = f.slice(1, -1);
  const fills = moves.map((x) => x.w["b.fill"].w), thumbs = moves.map((x) => x.w["b.thumb"].x);
  const grows = (a) => a.slice(1).every((v, i) => v > a[i]);
  check(grows(fills.slice(0, -1)) && grows(thumbs.slice(0, -1)) && moves.every((x) => x.fev.length === 0),
    `an instanced slider's fill and thumb follow each move before release (fill ${fills.join(" ")}; thumb ${thumbs.join(" ")})`);
  const end = f[f.length - 1];
  check(end.fev.length === 1 && end.fev[0].verb === "b.set" && end.fev[0].from === "b.v" && end.w["a.fill"].w === f[0].w["a.fill"].w,
    `release reports b.set once and leaves instance a alone (${JSON.stringify(end.fev)})`);
}

/* Instances whose composed key is long, one past the 31 bytes the local store holds, beside short ones: a drag on
 * one writes its own key or nothing, never the shared `v` every instance would read as `/v`. @req UI-58 */
async function longKeys() {
  const vol = { root: { type: "row", width: 300, height: 30, gap: 4, children: [
    { type: "label", id: "txt", text: "{v}" },
    { type: "box", id: "trk", width: 200, height: 20, padding: 0,
      drag: { x: { set: "v", min: 0, max: 100, step: 1 } }, on: { "drag-end": "set" },
      children: [{ type: "box", id: "fill", height: "fill", width: "{v * 1%}" }] }] } };
  const ids = ["a", "b_very_long_instance_identifier", "mid_instance_name_x", "c"];
  const p = await panel({ lumilang: 1, id: "drag", components: { vol },
    root: { type: "col", padding: 4, gap: 2, children: [{ type: "label", id: "shared", text: "{/v}" },
      ...ids.map((id) => ({ type: "vol", id }))] } });
  const state = Object.fromEntries([["v", 7], ...ids.map((id) => [`${id}.v`, 20])]);
  p.setState(state);
  for (const id of ["b_very_long_instance_identifier", "mid_instance_name_x", "c"]) {
    const box = p.frame(1000, null, false).w[`${id}.trk`];
    const f = stroke(p, box, 20, 80, { steps: 4 });
    const end = f[f.length - 1], keys = f.flatMap((x) => x.fev.map((e) => e.from));
    check(keys.every((k) => k === `${id}.v`) && (keys.length > 0 || id.length > 20) && f.every((x) => x.w.shared.text === "7"),
      `${id}: a drag writes only its own key, or none, never the shared v (reports from ${JSON.stringify(keys)}, shared ${end.w.shared.text})`);
  }
}

/* A drag on instance c while a state change rebuilds the document between samples. @req UI-58 */
async function rebuildDuring() {
  const vol = { root: { type: "row", width: 300, height: 30, gap: 4, children: [
    { type: "box", id: "trk", width: 200, height: 20, padding: 0,
      drag: { x: { set: "v", min: 0, max: 100, step: 1 } }, on: { "drag-end": "set" },
      children: [{ type: "box", id: "fill", height: "fill", width: "{v * 1%}" }] }] } };
  const ids = ["a", "b", "c", "d"];
  const p = await panel({ lumilang: 1, id: "drag", components: { vol },
    root: { type: "col", padding: 4, gap: 2, children: [
      { type: "repeat", id: "rows", count: "{/n}", template: { type: "label", id: "row", text: "r" } },
      ...ids.map((id) => ({ type: "vol", id }))] } });
  const st = (n) => ({ n, v: 7, ...Object.fromEntries(ids.map((id) => [`${id}.v`, 20])) });
  p.setState(st(1));
  const box = p.frame(1000, null, false).w["c.trk"];
  const y = Math.round(box.y + box.h / 2), px = (pct) => `${Math.round(box.x + (box.w - 1) * pct / 100)},${y}`;
  const out = [p.frame(50, `${px(20)},1`)];
  for (let i = 1; i <= 6; i++) {
    p.setState(st(1 + i));   /* a row more: the document builds again under the finger */
    out.push(p.frame(50, `${px(20 + 10 * i)},1`));
  }
  out.push(p.frame(50, `${px(80)},0`));
  const keys = [...new Set(out.flatMap((x) => x.fev.map((e) => e.from)))];
  check(keys.length > 0 && keys.every((k) => k === "c.v"), `a drag on c across rebuilds writes c.v only (${JSON.stringify(keys)})`);
}

/* A drag that flips a `hidden` beside it: the node shows on the move that flips it and goes on the one
 * that flips it back, with the finger still down, rather than waiting for the release (#1604). @req UI-15 @req UI-57 */
async function flipDuring() {
  const p = await panel(doc({ type: "box", width: 280, height: 200, padding: 0, children: [SLIDER(),
    { type: "box", id: "over", width: 20, height: 20, at: [50, 90], hidden: "{vol < 50}" }] }));
  p.setState({ vol: 10 });
  const box = p.frame(1000, null, false).w.vol;
  const there = (f) => Boolean(f.w.over) && !f.w.over.hidden;   /* hidden again, it may stay built (#1769) */
  const up = stroke(p, box, 25, 75), down = stroke(p, box, 75, 25);
  check(!there(up[1]) && there(up[3]) && there(down[1]) && !there(down[3]) && down[4].fev.length === 0,
    `mid-drag the node shows past 50 and goes below it, before the release (${up.map(there)} / ${down.map(there)})`);
}

/* The real audio_mixer, 100 drags cycling its 14 controls, the server silent between presses as on glass: every
 * drag reports once, and what it moved stays where it was left (the local store held 8 keys, one per control). @req UI-57 @req UI-58 */
async function mixerHundred() {
  const dir = new URL("../../lumilang/examples/audio_mixer/", import.meta.url);
  const mixer = JSON.parse(readFileSync(new URL("audio_mixer.lumi.json", dir), "utf8"));
  const st = JSON.parse(readFileSync(new URL("audio_mixer.state.json", dir), "utf8"));
  const p = await panel(mixer, "colour", "800x480");
  p.setState(st);
  p.frame(1000, null, false);
  const ctl = [];
  for (const c of [1, 2, 3, 4]) for (const k of ["gain", "eq"]) ctl.push({ key: `ch${c}.${k}.v`, box: `ch${c}.${k}.k`, knob: true });
  for (const c of [1, 2, 3, 4]) ctl.push({ key: `ch${c}.fader.v`, box: `ch${c}.fader`, cap: `ch${c}.fader.cap` });
  ctl.push({ key: "master.v", box: "master", cap: "master.cap" }, { key: "xf", box: "xfader", cap: "xf_cap", horizontal: true });
  const last = {}, first = {};
  let emits = 0, kept = 0, firstBad = -1;
  for (let i = 0; i < 100; i++) {
    const c = ctl[i % ctl.length], visit = Math.floor(i / ctl.length), b = p.frame(50, null).w[c.box];
    const cx = b.x + b.w / 2, cy = b.y + b.h / 2, R = b.w / 2, up = visit % 2 === 0;
    let pts;
    if (c.knob) {
      const at = (f) => `${Math.round(cx)},${Math.round(cy + R * f)}`;   /* a vertical drag (#1377): up raises it */
      pts = up ? [0.5, 0.2, -0.2, -0.5] : [-0.5, -0.2, 0.2, 0.5];
      pts = pts.map(at);
    } else if (c.horizontal) {
      const at = (f) => `${Math.round(b.x + b.w * f)},${Math.round(cy)}`;
      pts = up ? [0.3, 0.4, 0.5, 0.6] : [0.6, 0.5, 0.4, 0.3];
      pts = pts.map(at);
    } else {
      const at = (f) => `${Math.round(cx)},${Math.round(b.y + b.h * f)}`;
      pts = up ? [0.7, 0.6, 0.5, 0.4] : [0.4, 0.5, 0.6, 0.7];
      pts = pts.map(at);
    }
    const pos = (x) => (c.horizontal ? x.w[c.cap].cx : x.w[c.cap].cy), was = c.cap ? pos(p.frame(50, null)) : 0;
    const f = [p.frame(50, `${pts[0]},1`), ...pts.slice(1).map((pt) => p.frame(50, `${pt},1`)), p.frame(50, `${pts[3]},0`)];
    const rel = f[f.length - 1], after = p.frame(50, null);
    const ev = f.flatMap((x) => x.fev).filter((e) => e.from === c.key);
    emits += ev.length === 1 ? 1 : 0;
    let ok;
    if (c.knob) {
      const v = ev.length ? ev[0].value : NaN;
      if (!(c.key in first)) first[c.key] = v - st[c.key];
      const want = (c.key in last ? last[c.key] : st[c.key]) + (up ? 1 : -1) * first[c.key];
      ok = Math.abs(v - want) <= 0.51;
      last[c.key] = v;
    } else {
      ok = Math.abs(pos(after) - pos(rel)) <= 2 && Math.abs(pos(rel) - was) >= 3;   /* it moved, and stayed */
    }
    if (ok) kept++;
    else if (firstBad < 0) firstBad = i;
  }
  check(emits === 100, `100 drags over the mixer's 14 controls report once each (${emits} of 100)`);
  check(kept === 100, `what each moved stays where it was left until the next press (${kept} of 100; first lost at drag ${firstBad})`);
}

/* More controls than the local store holds keys: the one just dragged always keeps its value. @req UI-57 */
async function manyKeys() {
  const n = 24, ids = Array.from({ length: n }, (_, i) => `s${i}`);
  const p = await panel(doc({ type: "col", padding: 2, gap: 1, children: ids.map((id) => ({ type: "box", id, width: 200, height: 6, padding: 0,
    drag: { x: { set: id, min: 0, max: 100, step: 1 } }, on: { "drag-end": `${id}.set` },
    children: [{ type: "box", id: `${id}_f`, height: "fill", width: `{${id} * 1%}` }] })) }));
  p.setState(Object.fromEntries(ids.map((id) => [id, 10])));
  p.frame(1000, null, false);
  let lost = -1;
  for (let i = 0; i < n; i++) {
    const b = p.frame(50, null).w[ids[i]], y = Math.round(b.y + b.h / 2);
    const px = (f) => `${Math.round(b.x + (b.w - 1) * f)},${y}`;
    const f = [p.frame(50, `${px(0.1)},1`), p.frame(50, `${px(0.5)},1`), p.frame(50, `${px(0.9)},1`), p.frame(50, `${px(0.9)},0`)];
    const w = p.frame(50, null).w[`${ids[i]}_f`].w;
    if ((f[3].fev.length !== 1 || Math.abs(w - 0.9 * 199) > 3) && lost < 0) lost = i;
  }
  check(lost < 0, `${n} sliders past the store's size: each keeps the value it was just left at (first lost at ${lost})`);
}

const arcs = [() => arcFollows({}), () => arcFollows({ ease: { duration: 300 } }), otherEase];
/* A fast flick on turntable_house's stage from rest: the first move lands in the frame after the press,
 * before LVGL's 33 ms indev read, at every phase of that timer. The press keeps its own point (#1705). */
async function flickFromRest() {
  const dir = new URL("../../lumilang/examples/turntable_house/", import.meta.url);
  for (const settle of [1000, 1010, 1020, 1030]) {
    const d = JSON.parse(readFileSync(new URL("turntable_house.lumi.json", dir)));
    d.root.children.push({ type: "label", id: "yawp", text: "{yaw}" });
    const p = await panel(d);
    p.setState(JSON.parse(readFileSync(new URL("turntable_house.state.json", dir))));
    p.frame(settle, null, false);
    const f = ["100,120,1", "130,120,1", "130,120,1", "130,120,1", "130,120,0"].map((t) => p.frame(16, t));
    const yaw = f.map((x) => x.w.yawp.text);
    check(Number(yaw.at(-1)) !== 0, `a 30 px flick from rest turns the stage, settled ${settle} ms first (yaw ${yaw.join(",")})`);
  }
}

for (const test of [slider, flickFromRest, instanced, mixerHundred, manyKeys, longKeys, rebuildDuring, flipDuring, cancel, scrolled, pad, narrowFader, knob, knobPadded, knobEmptyBox, relKnob, exampleKnob, knobGrabPad, knobBeside, travel, ownGrip, wholeStroke, shapedDump, ring, throttle, grey, setAction, setStep, owner, ...arcs]) await test();
console.log(`UI-57 drag: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
