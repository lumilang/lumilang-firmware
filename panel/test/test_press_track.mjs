/* A drag that follows the press from touch-down to release (UI-91), through render.wasm's resident instance:
 * real touch samples, a still finger included. `start: press` writes the value in the frame the finger lands and
 * holds it while the finger stays; `pressed` is 1 from touch-down to release; `release: restore` puts back the
 * value the press replaced, `clear` drops it so the server's shows, and neither reports anything; `keep` reports
 * the value once; a cross start in a scroller still goes to the scroll and takes the value back; a grey panel
 * writes the touch-down value once and puts it back on release. A spring sweeps back to rest over time; a threshold
 * fires once a gesture and not below it; a fling runs on with the finger's speed and lands on a step.
 *
 *   node panel/test/test_press_track.mjs [render.wasm]
 *
 * @req UI-91
 */
import { readFileSync } from "node:fs";
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_press_track.mjs [render.wasm]\nPresses, holds and releases press-tracking drags through render.wasm.");
  process.exit(0);
}
const { panel, check, fail } = await touchPanels("test_press_track", process.argv[2]);
const doc = (root) => ({ lumilang: 1, id: "press", root });
const mid = (b) => [Math.round(b.x + b.w / 2), Math.round(b.y + b.h / 2)];
const at = (b, pct) => Math.round(b.x + (b.w - 1) * pct / 100);
const reports = (frames) => frames.flatMap((f) => f.fev);
/* Shown while `key` is 1: a `while` look, patched in place - a `hidden` flip would rebuild the screen under the finger. */
const lit = (key) => ({ while: [{ $: key, eq: 1, color: "accent", "background-color": "accent" }] });
const isLit = (row, ref) => row.fg !== ref.fg;

/* A graph scrub: the header reads the hour under the finger while it is down, the name otherwise. */
const SCRUB = (release = "restore", extra = {}) => ({
  type: "col", width: "fill", children: [
    { type: "label", id: "name", text: "Humidity" },
    { type: "label", id: "read", text: { $: "hr" }, style: lit("down") },
    { type: "box", id: "graph", width: 230, height: 60, padding: 0,
      drag: { x: { set: "hr", min: 0, max: 23, step: 1 }, start: "press", pressed: "down", release, ...extra } }] });

async function scrub() {
  const p = await panel(doc({ type: "col", padding: 20, children: [SCRUB()] }));
  p.setState({ hr: -1, down: 0 });
  const w0 = p.frame(1000, null, false).w, g = w0.graph;
  const y = mid(g)[1];
  const still = [p.frame(50, `${at(g, 25)},${y},1`)];
  for (let i = 0; i < 12; i++) still.push(p.frame(100, `${at(g, 25)},${y},1`));   // 1.2 s still, past any hold time
  const land = still[0].w;
  check(isLit(land.read, w0.read) && land.read.text === "6",
    `the frame the finger lands, the header reads the hour under it, lit by \`pressed\` (read '${land.read.text}' ${w0.read.fg} -> ${land.read.fg})`);
  const last = still[still.length - 1].w;
  check(isLit(last.read, w0.read) && last.read.text === "6" && (last.graph.state || []).includes("dragging"),
    `a finger held still 1.2 s keeps it, the node \`dragging\` (read '${last.read.text}', ${JSON.stringify(last.graph.state)})`);
  const moved = [p.frame(50, `${at(g, 60)},${y},1`), p.frame(50, `${at(g, 100)},${y},1`)];
  check(moved[0].w.read.text === "14" && moved[1].w.read.text === "23", `it follows the finger (${moved.map((f) => f.w.read.text)})`);
  const up = p.frame(50, `${at(g, 100)},${y},0`);
  const after = p.frame(1000);   // the look's fade out (UI-66)
  check(!isLit(after.w.read, w0.read) && after.w.read.text === "-1" && !(after.w.graph.state || []).includes("dragging"),
    `released, the hour and the flag go back to the server's (read '${after.w.read.text}' ${after.w.read.fg})`);
  const all = reports([...still, ...moved, up, after]);
  check(all.length === 0, `nothing reaches the server, from press to release (${JSON.stringify(all)})`);
  p.setState({ hr: -1, down: 0 });
  const again = [p.frame(50, `${at(g, 50)},${y},1`), p.frame(50, `${at(g, 50)},${y},0`)];
  check(again[0].w.read.text === "12" && reports(again).length === 0, `a quick tap shows its hour for the press and reports nothing (${again[0].w.read.text})`);
}

/* `restore` puts back the local value the press replaced; `clear` drops it, so the server's shows; `keep` reports. */
async function release() {
  const bar = (id, extra) => ({ type: "box", id, width: 200, height: 30, padding: 0, drag: { x: { set: "v", min: 0, max: 100, step: 1 }, ...extra } });
  const p = await panel(doc({ type: "col", padding: 10, gap: 6, children: [
    { type: "label", id: "out", text: { $: "v" } },
    { ...bar("keep", { start: "press" }), on: { "drag-end": "v.set" } },
    bar("restore", { start: "press", release: "restore" }), bar("clear", { start: "press", release: "clear" })] }));
  p.setState({ v: 10 });
  const w = p.frame(1000, null, false).w;
  const tap = (b, pct) => { const y = mid(b)[1]; return [p.frame(50, `${at(b, pct)},${y},1`), p.frame(50, `${at(b, pct)},${y},1`), p.frame(50, `${at(b, pct)},${y},0`), p.frame(50)]; };
  const k = tap(w.keep, 70);
  check(k[0].w.out.text === "70" && reports(k).length === 1 && reports(k)[0].value === 70 && k[3].w.out.text === "70",
    `keep: the still press writes 70 as it lands, the release reports it once and it stays (${k.map((f) => f.w.out.text)}, ${JSON.stringify(reports(k))})`);
  const r = tap(w.restore, 20);
  check(r[0].w.out.text === "20" && r[3].w.out.text === "70" && reports(r).length === 0,
    `restore: 20 while pressed, then the 70 the press replaced, unreported (${r.map((f) => f.w.out.text)})`);
  const c = tap(w.clear, 40);
  check(c[0].w.out.text === "40" && c[3].w.out.text === "10" && reports(c).length === 0,
    `clear: 40 while pressed, then the server's 10, unreported (${c.map((f) => f.w.out.text)})`);
}

/* A slider's bubble shows while the finger is down, from the frame it lands; an x+y pad takes both at the press. */
async function bubbleAndPad() {
  const p = await panel(doc({ type: "col", padding: 10, gap: 8, children: [
    { type: "label", id: "bubble", text: { $: "lvl" }, style: lit("held") },
    { type: "box", id: "lvl", width: 200, height: 30, padding: 0, on: { "drag-end": "lvl.set" },
      drag: { x: { set: "lvl", min: 0, max: 100, step: 1 }, start: "press", pressed: "held" } },
    { type: "row", children: [{ type: "label", id: "px", text: { $: "px" } }, { type: "label", id: "py", text: { $: "py" } }] },
    { type: "box", id: "pad", width: 100, height: 100, padding: 0,
      drag: { x: { set: "px", min: 0, max: 10, step: 1 }, y: { set: "py", min: 0, max: 10, step: 1 }, start: "press" } }] }));
  p.setState({ lvl: 0, held: 0, px: 0, py: 0 });
  const w = p.frame(1000, null, false).w;
  const y = mid(w.lvl)[1];
  const down = p.frame(50, `${at(w.lvl, 30)},${y},1`);
  const held = p.frame(600, `${at(w.lvl, 30)},${y},1`);
  const up = [p.frame(50, `${at(w.lvl, 30)},${y},0`), p.frame(1000)];
  check(isLit(down.w.bubble, w.bubble) && down.w.bubble.text === "30" && isLit(held.w.bubble, w.bubble) && !isLit(up[1].w.bubble, w.bubble),
    `the bubble shows 30 from the frame the finger lands, through a still hold, and goes on release (${[down, held, up[1]].map((f) => f.w.bubble.fg)})`);
  const r = reports([down, held, ...up]);
  check(r.length === 1 && r[0].verb === "lvl.set" && r[0].value === 30 && !r.some((e) => e.from === "held"),
    `and the release reports the value once, never the flag (${JSON.stringify(r)})`);
  const [x, yy] = [Math.round(w.pad.x + (w.pad.w - 1) * 0.3), Math.round(w.pad.y + (w.pad.h - 1) * 0.8)];
  const pad = p.frame(50, `${x},${yy},1`);
  p.frame(50, `${x},${yy},0`);
  check(pad.w.px.text === "3" && pad.w.py.text === "8", `an x+y pad reads both at the press, with no move (${pad.w.px.text}, ${pad.w.py.text})`);
}

/* `pressed` alone: a peek, shown while the finger is down; a vertical start in a scroller goes to the scroll. */
async function peekAndScroll() {
  const tall = Array.from({ length: 5 }, (_, i) => ({ type: "box", id: `pad${i}`, height: 80 }));
  const p = await panel(doc({ type: "col", id: "page", scroll: "y", height: "fill", padding: 10, children: [
    { type: "label", id: "tip", text: "peek", style: lit("peek") },
    { type: "box", id: "eye", width: 120, height: 40, drag: { pressed: "peek" } },
    SCRUB(), ...tall] }));
  p.setState({ hr: -1, down: 0, peek: 0 });
  const w = p.frame(1000, null, false).w;
  const [ex, ey] = mid(w.eye);
  const peek = [p.frame(50, `${ex},${ey},1`), p.frame(700, `${ex},${ey},1`), p.frame(50, `${ex},${ey},0`), p.frame(1000)];
  check(isLit(peek[0].w.tip, w.tip) && isLit(peek[1].w.tip, w.tip) && !isLit(peek[3].w.tip, w.tip) && reports(peek).length === 0,
    `a pressed-only drag shows its peek while the finger is down, past a hold, and not after, unreported (${peek.map((f) => f.w.tip.fg)})`);
  const g = w.graph;
  const [gx, gy] = [at(g, 50), mid(g)[1]];
  const out = [p.frame(50, `${gx},${gy},1`)];
  for (let i = 1; i <= 6; i++) out.push(p.frame(50, `${gx},${gy - i * 12},1`));
  out.push(p.frame(50, `${gx},${gy - 72},0`), p.frame(50));
  const end = out[out.length - 1].w;
  check(out[0].w.read.text === "12" && end.read.text === "-1" && end.graph.y < g.y - 20 && reports(out).length === 0,
    `a scrub tracked from touch-down still gives a vertical start to the page scroll and puts its value back (read '${out[0].w.read.text}', y ${g.y} -> ${end.graph.y})`);
}

/* A grey panel draws no motion: the touch-down value once, put back on release. */
async function grey() {
  const p = await panel(doc({ type: "col", padding: 20, children: [SCRUB()] }), "grey");
  p.setState({ hr: -1, down: 0 });
  const g = p.frame(1000, null, false).w.graph;
  const y = mid(g)[1];
  const f = [p.frame(50, `${at(g, 25)},${y},1`), p.frame(50, `${at(g, 75)},${y},1`), p.frame(50, `${at(g, 75)},${y},0`), p.frame(50)];
  check(f[0].w.read.text === "6" && f[1].w.read.text === "6" && f[3].w.read.text === "-1" && reports(f).length === 0,
    `a grey panel shows the touch-down hour, does not track the move and puts it back (${f.map((x) => x.w.read.text)})`);
}

/* `release: spring`: the value sweeps back to where the press found it over the part's ease, reporting nothing; then
 * the server's value shows again. A joystick springs both parts to its `rest`. */
async function spring() {
  const p = await panel(doc({ type: "col", padding: 10, gap: 6, children: [
    { type: "row", children: [{ type: "label", id: "out", text: { $: "f" } }, { type: "label", id: "jx", text: { $: "jx" } }, { type: "label", id: "jy", text: { $: "jy" } }] },
    { type: "box", id: "fader", width: 200, height: 30, padding: 0,
      drag: { x: { set: "f", min: 0, max: 100, step: 1, ease: { duration: 300 } }, start: "press", release: "spring" } },
    { type: "box", id: "stick", width: 100, height: 100, padding: 0,
      drag: { x: { set: "jx", min: -50, max: 50, step: 1, rest: 0 }, y: { set: "jy", min: -50, max: 50, step: 1, rest: 0 }, start: "press", release: "spring" } }] }));
  p.setState({ f: 10, jx: 0, jy: 0 });
  const w = p.frame(1000, null, false).w;
  const y = mid(w.fader)[1];
  const f = [p.frame(50, `${at(w.fader, 80)},${y},1`), p.frame(50, `${at(w.fader, 80)},${y},0`)];
  const sweep = [];
  for (let i = 0; i < 8; i++) sweep.push(p.frame(50));
  const seen = sweep.map((x) => Number(x.w.out.text));
  const between = seen.filter((v) => v > 10 && v < 80);
  check(f[0].w.out.text === "80" && between.length >= 2 && seen.every((v, i) => i === 0 || v <= seen[i - 1]) && seen[seen.length - 1] === 10,
    `spring: 80 while pressed, then back to 10 over time, never a jump (${seen})`);
  check(reports([...f, ...sweep]).length === 0, "and nothing is reported");
  p.setState({ f: 33, jx: 0, jy: 0 });
  check(p.frame(50).w.out.text === "33", "the server's value shows after the spring: the local one was put back");
  const [sx, sy] = [Math.round(w.stick.x + (w.stick.w - 1) * 0.9), Math.round(w.stick.y + (w.stick.h - 1) * 0.2)];
  const held = p.frame(50, `${sx},${sy},1`);
  p.frame(50, `${sx},${sy},0`);
  const mid1 = p.frame(100).w, end = p.frame(1000).w;
  const [hx, hy] = [Number(held.w.jx.text), Number(held.w.jy.text)];
  check(Math.abs(hx - 40) <= 1 && Math.abs(hy + 30) <= 1 && Number(mid1.jx.text) < hx && Number(mid1.jx.text) > 0 && end.jx.text === "0" && end.jy.text === "0",
    `a joystick springs both parts to its rest 0 (${held.w.jx.text},${held.w.jy.text} -> ${mid1.jx.text},${mid1.jy.text} -> ${end.jx.text},${end.jy.text})`);
}

/* A threshold fires on.threshold once a gesture, only past it, from the side the press began on; `past` lights while past. */
async function threshold() {
  const p = await panel(doc({ type: "col", padding: 10, gap: 6, children: [
    { type: "label", id: "arm", text: "armed", style: lit("armed") },
    { type: "label", id: "n", text: { $: "n" } },
    { type: "label", id: "arm2", text: { $: "armed2" } },
    { type: "box", id: "reset", width: 200, height: 30, padding: 0, on: { threshold: "r" },
      drag: { x: { set: "r", min: 0, max: 100, threshold: 50 }, start: "press", past: "armed2", release: "restore" } },
    { type: "box", id: "slide", width: 200, height: 30, padding: 0, on: { threshold: "door.open" },
      drag: { x: { set: "s", min: 0, max: 100, step: 1, rest: 0, threshold: 90 }, mode: "relative", past: "armed", release: "spring" } },
    { type: "box", id: "count", width: 200, height: 30, padding: 0, on: { threshold: { set: { n: { expr: "n + 1" } }, emit: "count" } },
      drag: { x: { set: "c", min: 0, max: 100, threshold: 50 }, start: "press", release: "restore" } }] }));
  p.setState({ s: 0, armed: 0, n: 0, c: 0, r: 0, armed2: 0 });
  const w = p.frame(1000, null, false).w;
  const y = mid(w.slide)[1];
  const walk = (pcts) => pcts.map((x, i) => p.frame(30, `${at(w.slide, x)},${y},${i === pcts.length - 1 ? 0 : 1}`));
  const short = walk([0, 30, 60, 85, 85]);
  check(reports(short).length === 0 && !isLit(short[3].w.arm, w.arm), `short of 90 nothing fires and nothing lights (${JSON.stringify(reports(short))})`);
  p.frame(1000);
  const over = walk([0, 40, 80, 95, 60, 95, 98, 98]);
  const fired = reports(over);
  check(fired.length === 1 && fired[0].verb === "door.open" && fired[0].from === "s",
    `past 90 it fires once a gesture, however often the finger crosses back (${JSON.stringify(fired)})`);
  check(isLit(over[6].w.arm, w.arm), "and `past` lights the look while past it");
  const after = p.frame(1000).w;
  check(!isLit(after.arm, w.arm), "the look goes on release");
  const tap = walk([96, 96, 96]);
  p.frame(1000);
  check(reports(tap).length === 0, `a tap at the end of a relative slide confirms nothing (${JSON.stringify(reports(tap))})`);
  const ry = mid(w.reset)[1];
  const r0 = [p.frame(30, `${at(w.reset, 10)},${ry},1`), p.frame(30, `${at(w.reset, 80)},${ry},1`), p.frame(30, `${at(w.reset, 80)},${ry},0`), p.frame(1000)];
  check(r0[1].w.arm2.text === "1" && r0[3].w.arm2.text === "0", `\`past\` is put back by a restore release too (${r0[1].w.arm2.text} -> ${r0[3].w.arm2.text})`);
  const yc = mid(w.count)[1];
  const c = [p.frame(30, `${at(w.count, 20)},${yc},1`), p.frame(30, `${at(w.count, 70)},${yc},1`), p.frame(30, `${at(w.count, 70)},${yc},0`)];
  const r = reports(c);
  check(c[2].w.n.text === "1" && r.length === 1 && r[0].verb === "count" && r[0].from === "n" && r[0].value === 1,
    `on.threshold's set writes n + 1 and its emit reports it (${c[2].w.n.text}, ${JSON.stringify(r)})`);
}

/* `release: fling`: a fast flick runs on past the finger, decelerating, and lands on a step; a faster one further;
 * a stopped finger stays; a touch stops a fling where it stands; on.drag-end reports where it lands, once. */
async function fling() {
  const mk = () => panel(doc({ type: "col", padding: 10, children: [
    { type: "label", id: "out", text: { $: "v" } },
    { type: "box", id: "wheel", width: 300, height: 40, padding: 0, on: { "drag-end": "v.set" },
      drag: { mode: "relative", x: { set: "v", min: 0, max: 5000, step: 10 }, release: "fling" } }] }));
  const flick = async (px, still = false) => {
    const p = await mk();
    p.setState({ v: 0 });
    const w = p.frame(1000, null, false).w.wheel;
    const y = mid(w)[1];
    const out = [p.frame(33, `${w.x + 20},${y},1`)];
    for (let i = 1; i <= 4; i++) out.push(p.frame(33, `${w.x + 20 + i * px},${y},1`));
    if (still) for (let i = 0; i < 10; i++) out.push(p.frame(30, `${w.x + 20 + 4 * px},${y},1`));
    out.push(p.frame(33, `${w.x + 20 + 4 * px},${y},0`));
    const released = Number(out[out.length - 1].w.out.text);
    const land = [];
    for (let i = 0; i < 40; i++) land.push(p.frame(50));
    return { p, w, y, released, end: Number(land[land.length - 1].w.out.text), r: reports([...out, ...land]), atRelease: reports(out),
      path: land.map((f) => Number(f.w.out.text)) };
  };
  const slow = await flick(10, true), fast = await flick(6), faster = await flick(12);
  check(slow.end === Math.round(slow.released / 10) * 10 && slow.r.length === 1, `a finger that stopped before lifting stays where it lifted, snapped (${slow.released} -> ${slow.end})`);
  check(fast.end > fast.released + 50 && fast.end % 10 === 0, `a flick runs on past the finger and lands on a step (${fast.released} -> ${fast.end})`);
  check(faster.end - faster.released > fast.end - fast.released, `a faster flick goes further (${fast.end - fast.released} < ${faster.end - faster.released})`);
  /* friction decay: each frame moves less than the one before, and the last move onto the step is a sliver */
  const moves = fast.path.map((v, i) => v - (i ? fast.path[i - 1] : fast.released)).filter((d, i, all) => all.slice(i).some((x) => x !== 0));
  const shrinking = moves.every((d, i) => d >= 0 && (i === 0 || d <= moves[i - 1] + 1e-3));
  const last = moves.filter((d) => d > 0).slice(-3);
  check(shrinking && last.every((d) => d < 0.05 * (fast.end - fast.released)),
    `the fling slows every frame and settles with no stop (${moves.map((d) => d.toFixed(1)).join(" ")})`);
  check(fast.atRelease.length === 0 && fast.r.length === 1 && fast.r[0].value === fast.end && fast.r[0].from === "v",
    `on.drag-end reports where it lands, once, not at the lift (${JSON.stringify(fast.r)})`);
  const p = await mk();
  p.setState({ v: 0 });
  const w = p.frame(1000, null, false).w.wheel;
  const y = mid(w)[1];
  for (let i = 0; i <= 4; i++) p.frame(33, `${w.x + 20 + i * 12},${y},1`);
  const lifted = Number(p.frame(33, `${w.x + 68},${y},0`).w.out.text);
  p.frame(100);
  const caught = [p.frame(33, `${w.x + 150},${y},1`), p.frame(33, `${w.x + 150},${y},1`)];
  const stopped = Number(caught[1].w.out.text);
  const r = reports([...caught, p.frame(33, `${w.x + 150},${y},0`), ...Array.from({ length: 20 }, () => p.frame(50))]);
  check(stopped > lifted && stopped < faster.end && stopped % 10 === 0 && r.length === 1 && r[0].value === stopped,
    `a touch stops a fling where it stands, on a step, and reports it (${stopped}, ${JSON.stringify(r)})`);
}

/* lumilang/examples/press_track as written, a press held and let go twice at one point: the second shows its `pressed`
 * look and the stick springs back as the first did (a reused local slot kept the dropped flag's "1": nothing repainted). */
async function pressedAgain() {
  const ex = (n, dir = "press_track") => JSON.parse(readFileSync(new URL(`../../lumilang/examples/${dir}/${n}`, import.meta.url)));
  const changed = (a, b, [x0, y0, x1, y1]) => {
    let n = 0;
    for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) { const i = (y * 480 + x) * 3; if (a[i] !== b[i] || a[i + 1] !== b[i + 1] || a[i + 2] !== b[i + 2]) n++; }
    return n;
  };
  const twice = async (doc, state, [x, y], boxes, label) => {
    const p = await panel(doc, "colour", "480x320");
    p.setState(state);
    const rest = p.frame(1000, null, false).px;
    const seen = [];
    for (let round = 0; round < 2; round++) {
      const held = p.frame(400, `${x},${y},1`).px;
      p.frame(50, `${x},${y},0`);
      const back = p.frame(1500).px;
      seen.push(...boxes.map((box) => [changed(rest, held, box), changed(rest, back, box)]));
    }
    check(seen.every(([held, back]) => held > 0 && back === 0), `${label}, both presses (changed px held/after: ${JSON.stringify(seen)})`);
  };
  const state = ex("press_track.state.json");
  await twice(ex("press_track.lumi.json"), state, [440, 270], [[320, 170, 480, 320]], "Tomorrow's peek shows while held and goes on release");
  await twice(ex("flight_controls.lumi.json", "flight_controls"), ex("flight_controls.state.json", "flight_controls"), [280, 140], [[80, 25, 128, 58], [128, 10, 350, 240]],
    "the flight stick lights `Stick springs` and tilts the horizon while held, and springs back level");
}

await scrub();
await release();
await bubbleAndPad();
await peekAndScroll();
await grey();
await spring();
await threshold();
await fling();
await pressedAgain();
console.log(`UI-91 press tracking: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
