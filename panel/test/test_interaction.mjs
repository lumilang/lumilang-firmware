#!/usr/bin/env node
/* Every drag part and every arc or slider with an `on` in lumilang/examples, swept to both ends through render.wasm on
 * five boards and the docs page's geometry: lumilang/INTERACTION.md's D, R and A invariants, a knob's reach among them, each control's strokes from
 * its own range, step, direction, mode, travel and angle range. A failure is a (document, control, board, invariant)
 * tuple; interaction-known.json holds today's with their issues, and the run fails on a tuple it does not hold and on
 * one it holds that now passes. @req CI-44
 */
import { existsSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { availableParallelism } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { Worker, isMainThread, parentPort, workerData } from "node:worker_threads";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const EXAMPLES = join(ROOT, "lumilang", "examples");
const KNOWN = join(HERE, "interaction-known.json");
const LUMILANGCHECK = join(ROOT, "lumilang-tools", "packages", "lumilangcheck");

const USAGE = `usage: node panel/test/test_interaction.mjs [render.wasm] [--examples a,b] [--only REGEX] [--boards a,b]
                                         [--jobs N] [--record] [--issues] [--list] [--verbose]

Sweeps every drag part and every arc or slider with an \`on\` in lumilang/examples to both ends, on each board,
through render.wasm (default tools/wasmsim/build/render.wasm). Fails on a failure interaction-known.json does not
hold, on a held one that now passes, and on a held one with no issue.
  --examples   example directories, comma or space separated (default: all)
  --only       documents whose file name matches REGEX
  --boards     board names, comma separated (default: BOARD_NAMES)
  --record     rewrite the entries of the documents and boards this run covered, keeping their issues
  --issues     also fail on an entry whose issue is closed (reads GITHUB_REPOSITORY, GH_TOKEN)
  --list       print the controls and their strokes, drive nothing
  --verbose    every script's reports, not only the failures`;

/* TOUCH.md section 13's five boards, and `docs`: the geometry the docs page opens each document on. */
const BOARDS = {
  rect320x240: { size: "320x240", w: 320, h: 240, dpi: 167, shape: "rect" },
  rect480x320: { size: "480x320", w: 480, h: 320, dpi: 165, shape: "rect" },
  rect800x480: { size: "800x480", w: 800, h: 480, dpi: 133, shape: "rect" },
  round240: { size: "240x240", w: 240, h: 240, dpi: 188, shape: "round" },
  round466: { size: "466x466", w: 466, h: 466, dpi: 461, shape: "round" },
  docs: null,   // per document: docsBoard()
};

/* The docs page's geometry for a document: the first renders.conf line drawing it, at render.sh's 150 dpi
 * (docs/src/examples.js); 320x240 when none does. */
function docsBoard(example, documentName) {
  const rendersFile = join(EXAMPLES, example, "renders.conf");
  const lines = existsSync(rendersFile) ? readFileSync(rendersFile, "utf8").split("\n") : [];
  for (const line of lines) {
    const fields = line.replace(/^#\s*size\s+/, "").trim().split(/\s+/);
    if (!/^[0-9]+x[0-9]+r?$/.test(fields[0] ?? "")) continue;
    const screen = fields[5] && fields[5] !== "-" ? `${example}-${fields[5]}` : example;
    if (screen !== documentName) continue;
    const round = fields[0].endsWith("r"), [w, h] = fields[0].replace("r", "").split("x").map(Number);
    return { size: `${w}x${h}`, w, h, dpi: 150, shape: round ? "round" : "rect" };
  }
  return { size: "320x240", w: 320, h: 240, dpi: 150, shape: "rect" };
}

/* lumilang/INTERACTION.md section 2's ids this check fails on. */
const INVARIANTS = {
  D1: "a stroke past an end commits exactly that end, slow and fast",
  D2: "a stroke that stops on the track's last pixel, or a tap on it, commits the end",
  D3: "past an end, a finger that runs on or leaves the track keeps the end; no report lies outside min..max",
  D4: "max lies on the step grid from min",
  D5: "where both ends are missed, they are missed by the same amount",
  D6: "a release after a hold reports the value the last live report showed",
  D7: "the control and both its ends lie on the glass and take a press",
  R1: "relative strokes, as many as the glass needs, reach each end",
  R2: "a relative stroke past an end that leaves the track keeps the end",
  A1: "a turn on the ring past an end commits exactly that end, both ways, slow and fast",
  A2: "a turn just outside the ring, where turning and rising blend, commits the end",
  A3: "a turn into the gap keeps the end; no report lies outside min..max",
  A4: "an end commits as the exact number, not a float residue of it",
  A6: "a relative knob reaches each end within 1.2 travels of turning",
};

const FRAME_MS = 33;        // one move a frame, a 30 Hz touch report
const HOLD_FRAMES = 3;      // 3 x 100 ms: past on.drag's 250 ms throttle, so the last live report is the shown value
const SLOW_MOVES = 8;
const FAST_MOVES = 2;
const INJECTED = "zdrag";   // ids and verbs this test adds to a control that has none
const OFF_GLASS = "an end lies off the glass on this board";
const RING_OFF_GLASS = "its ring leaves the glass on this board";
const CENTRE_OFF_GLASS = "centred off the glass on this board";
const FINDINGS = new Set([OFF_GLASS, RING_OFF_GLASS, CENTRE_OFF_GLASS]);   // D7 findings, not skips (INTERACTION.md 4.4)

const isObject = (value) => value !== null && typeof value === "object" && !Array.isArray(value);
const millimetresToPixels = (millimetres, dpi) => millimetres * dpi / 25.4;

/* ------------------------------------------------------------ the corpus --- */

/* A length the engine reads (px, mm, a bare number as px); null for one it would not. */
function lengthPixels(value, dpi) {
  if (typeof value === "number") return value;
  if (typeof value !== "string") return null;
  const match = /^(-?[0-9.]+)\s*(px|mm)?$/.exec(value.trim());
  if (!match) return null;
  return match[2] === "mm" ? millimetresToPixels(Number(match[1]), dpi) : Number(match[1]);
}

/* Every node of a document with the path it was written at; `visit(node, path)`. */
function walkNodes(value, visit, path = "") {
  if (Array.isArray(value)) {
    value.forEach((item, index) => walkNodes(item, visit, `${path}/${index}`));
    return;
  }
  if (!isObject(value)) return;
  if (typeof value.type === "string") visit(value, path);
  for (const [key, child] of Object.entries(value)) {
    if (key !== "classes" && key !== "looks" && key !== "drag" && key !== "on" && key !== "style") walkNodes(child, visit, `${path}/${key}`);
  }
}

const isDrag = (node) => isObject(node.drag) && ["x", "y", "angle", "radius"].some((part) => isObject(node.drag[part]));
const isTurnable = (node) => (node.type === "arc" || node.type === "slider") && isObject(node.on);

/* The document with an id on every control that lacks one and the verbs a sweep reads; each injected id's path. */
function instrument(doc) {
  const copy = structuredClone(doc);
  const paths = {};
  let next = 0;
  walkNodes(copy, (node, path) => {
    if (!isDrag(node) && !isTurnable(node)) return;
    if (typeof node.id !== "string") {
      node.id = `${INJECTED}${next++}`;
      paths[node.id] = path;
    }
    node.on = isObject(node.on) ? node.on : {};
    const release = node.drag?.release ?? "keep";
    if (isDrag(node) && (release === "keep" || release === "fling")) {
      node.on["drag-end"] ??= `${INJECTED}.end`;
      node.on.drag ??= `${INJECTED}.live`;
    }
    if (isTurnable(node)) node.on.change ??= `${INJECTED}.change`;
  });
  return { copy, paths };
}

/* The verb an `on` entry reports under: a string, or an object's `emit`. */
const verbOf = (action) => (typeof action === "string" ? action : isObject(action) && typeof action.emit === "string" ? action.emit : null);

/* A drag part's numbers as the engine reads them (lumilang_drag.inc drag_axis_read); a reason string when it cannot. */
function partOf(name, part, drag, dpi) {
  const numberOr = (value, fallback) => (value === undefined ? fallback : typeof value === "number" ? value : NaN);
  const min = numberOr(part.min, 0), max = numberOr(part.max, 100), step = numberOr(part.step, 0);
  if ([min, max, step].some(Number.isNaN)) return "range read from state";
  if (typeof part.set !== "string") return "no set key";
  if (part.cyclic === true) return "cyclic: no end";
  if (name === "angle" && part.gesture !== "circle" && !isObject(drag.radius)) {   // a knob: up raises whatever else it states, by its travel (V1, V2, V4)
    const knobTravel = lengthPixels(part.travel ?? "40mm", dpi);
    return knobTravel === null ? "travel not a length" : { axis: "y", knob: true, key: part.set, min, max, step, reverse: true, relative: true, travel: knobTravel };
  }
  const reverse = ["to-left", "to-top", "counter-clockwise", "inward"].includes(part.direction);
  const minAngle = numberOr(part["min-angle"], 0), maxAngle = numberOr(part["max-angle"], part["min-angle"] ?? 0);
  if (Number.isNaN(minAngle) || Number.isNaN(maxAngle)) return "angle range read from state";
  const relative = drag.mode === "relative";
  const sweep = ((maxAngle - minAngle) % 360 + 360) % 360 || 360;
  if (name === "angle" && !relative && sweep >= 360) return "full turn: no end";
  if (name === "radius") return "radius part: no sweep written yet";
  const travel = relative && part.travel !== undefined ? lengthPixels(part.travel, dpi) : null;
  if (relative && part.travel !== undefined && travel === null) return "travel not a length";
  const ringInner = lengthPixels(drag.zone?.ring?.inner, dpi);
  return { axis: name, key: part.set, min, max, step, reverse, minAngle, innerUnits: typeof drag["min-radius"] === "number" ? drag["min-radius"] : null, innerPixels: ringInner, sweep: relative && part["min-angle"] === undefined && part["max-angle"] === undefined ? 270 : sweep, travel };
}

/* Controls of one document: expanded per component instance, each with its parts or the reason it is skipped. */
function controlsOf(docPath, tools) {
  const raw = JSON.parse(readFileSync(docPath, "utf8"));
  const { copy, paths } = instrument("use" in raw ? tools.resolve(raw) : raw);
  const expanded = tools.expand(copy, tools.nodeTypes)?.doc ?? copy;
  const controls = [];
  walkNodes(expanded, (node) => {
    if (!isDrag(node) && !isTurnable(node)) return;
    const injected = node.id.split(".").pop();
    const prefix = node.id.slice(0, node.id.length - injected.length);
    const label = paths[injected] ? `${prefix}@${paths[injected].slice(1)}` : node.id;
    controls.push({ id: node.id, label, type: node.type, node });
  });
  return { doc: copy, controls };
}

/* The parts a control's sweeps judge, for one board's dpi; skipped ones by reason. */
function partsFor(control, dpi) {
  const { node } = control;
  if (isTurnable(node)) {
    const value = node.value;
    const bound = isObject(value) && typeof value.$ === "string";
    const min = bound && typeof value.min === "number" ? value.min : 0;
    const max = bound && typeof value.max === "number" ? value.max : 100;
    if (bound && (value.min !== undefined && typeof value.min !== "number" || value.max !== undefined && typeof value.max !== "number"))
      return { skipped: ["range read from state"] };
    const verb = verbOf(node.on.change);
    if (!verb) return { skipped: ["on.change is not a verb"] };
    const style = isObject(node.style) ? node.style : {};
    const from = typeof style.from === "number" ? style.from : 135, to = typeof style.to === "number" ? style.to : 45;
    const kind = node.type === "arc" ? "arc" : "slider";
    return { parts: [{ axis: kind, key: node.id, min, max, step: 1, reverse: false, minAngle: from, sweep: ((to - from) % 360 + 360) % 360 || 360, verbEnd: verb, verbLive: verb }] };
  }
  const release = node.drag.release ?? "keep";
  if (release !== "keep" && release !== "fling") return { skipped: [`release ${release}: nothing committed`] };
  const verbEnd = verbOf(node.on["drag-end"]), verbLive = verbOf(node.on.drag);
  if (!verbEnd) return { skipped: ["on.drag-end is not a verb"] };
  const parts = [], skipped = [];
  for (const name of ["x", "y", "angle", "radius"]) {
    if (!isObject(node.drag[name])) continue;
    const part = partOf(name, node.drag[name], node.drag, dpi);
    if (typeof part === "string") skipped.push(part);
    else parts.push({ relative: node.drag.mode === "relative", ...part, verbEnd, verbLive });
  }
  return { parts, skipped };
}

/* ------------------------------------------------------------ the sweeps --- */

const clampTo = (value, low, high) => Math.max(low, Math.min(high, value));

/* A point kept on the glass: inside the screen, and inside the disc on a round one. */
function onGlass(board, x, y) {
  let px = clampTo(x, 0, board.w - 1), py = clampTo(y, 0, board.h - 1);
  if (board.shape === "round") {
    const centre = board.w / 2, radius = board.w / 2 - 1, dx = px - centre, dy = py - centre, distance = Math.hypot(dx, dy);
    if (distance > radius) [px, py] = [centre + dx * radius / distance, centre + dy * radius / distance];
  }
  return [Math.round(px), Math.round(py)];
}

const glassHas = (board, [x, y]) => { const [glassX, glassY] = onGlass(board, x, y); return Math.abs(glassX - x) <= 1 && Math.abs(glassY - y) <= 1; };

const between = (from, to, count) => Array.from({ length: count }, (_, index) => [
  from[0] + (to[0] - from[0]) * (index + 1) / count, from[1] + (to[1] - from[1]) * (index + 1) / count]);

/* Where the glass ends on a line: the screen's edge, or the disc's on a round panel. `across`: the line runs along x
 * at `side` (else along y); [first, last] along it, a pixel in. */
function glassSpan(board, across, side) {
  const length = across ? board.w : board.h;
  if (board.shape !== "round") return [1, length - 2];
  const centre = board.w / 2, radius = board.w / 2 - 2, off = side - centre;
  if (Math.abs(off) >= radius) return [centre, centre];
  const half = Math.sqrt(radius * radius - off * off);
  return [centre - half, centre + half];
}

/* A linear part's strokes toward `script.end`, each pressed on the visible part of the control and kept on its line:
 * absolute from its far end to past this one, to its last pixel or a tap there (`script.stop`), relative by as many
 * strokes of the room up to the glass's edge as cover the travel and a quarter. A reason string when none fits. */
function linearStrokes(part, box, board, script) {
  const across = part.axis === "x" || (part.axis === "slider" && box.w >= box.h);
  const growsForward = part.axis === "slider" ? across : !part.reverse;   // toward +x or +y; a vertical slider grows up
  const sign = (script.end === "max") === growsForward ? 1 : -1;
  const [low, high] = across ? [box.clip.x1, box.clip.x2] : [box.clip.y1, box.clip.y2];
  const length = across ? box.w : box.h, thickness = across ? box.h : box.w;
  const middle = across ? (box.clip.y1 + box.clip.y2) / 2 : (box.clip.x1 + box.clip.x2) / 2;
  const [glassFirst, glassLast] = glassSpan(board, across, middle);
  const point = (along, side = middle) => (across ? [Math.round(along), Math.round(side)] : [Math.round(side), Math.round(along)]);
  const press = clampTo(sign > 0 ? low + 1 : high - 1, glassFirst, glassLast);
  const contentEnd = sign > 0 ? (across ? box.x : box.y) + length - 1 : (across ? box.x : box.y);
  if (!part.relative && (contentEnd < glassFirst || contentEnd > glassLast)) return OFF_GLASS;
  if (script.stop === "tap") return contentEnd >= low && contentEnd <= high ? [[point(contentEnd)]] : "its last pixel is clipped by an ancestor";
  const overshoot = script.stop === "pixel" ? 0 : Math.max(length / 4, millimetresToPixels(5, board.dpi));
  const target = sign > 0 ? Math.min(contentEnd + overshoot, glassLast) : Math.max(contentEnd - overshoot, glassFirst);
  const room = Math.abs(target - press);
  if (room < millimetresToPixels(4, board.dpi)) return "no room on the glass for a stroke";
  const strokeCount = part.relative ? Math.ceil((part.travel ?? length) * 1.25 / room) : 1;
  if (strokeCount > 12) return "its travel takes more than 12 strokes of the glass";
  const moves = script.speed === "fast" ? FAST_MOVES : SLOW_MOVES;
  const strokes = Array.from({ length: strokeCount }, () => [point(press), ...between([press], [target], moves).map(([along]) => point(along))]);
  if (!script.offTrack) return strokes;
  const away = thickness * 1.5 + millimetresToPixels(5, board.dpi);
  const leave = [middle + away, middle - away].map((side) => point(target, side)).find((spot) => glassHas(board, spot));
  if (!leave) return "no room on the glass to leave the track";
  strokes.at(-1).push(leave);
  return strokes;
}

/* Where a finger can take a knob: the child a hit-shaped knob takes its press through, else the first of its centre and
 * the spots nearer its sides that no control drawn over it covers; its centre when every one is covered. */
function knobPress(box) {
  if (box.grips?.[0]) return box.grips[0];
  const { x1, y1, x2, y2 } = box.clip, at = (across, down) => [x1 + (x2 - x1) * across, y1 + (y2 - y1) * down];
  const covered = ([x, y]) => box.above.some(({ order, clip, owners }) => order > box.order && !owners.includes(box) && x >= clip.x1 && x <= clip.x2 && y >= clip.y1 && y <= clip.y2);
  const spots = [[0.5, 0.5], [0.12, 0.5], [0.88, 0.5], [0.04, 0.5], [0.96, 0.5], [0.5, 0.96], [0.5, 0.04]].map(([across, down]) => at(across, down));
  return spots.find((spot) => !covered(spot)) ?? spots[0];
}

/* One vertical stroke of a knob from where a finger can take it to the
 * glass's edge: up toward the max. `script.offTrack` leaves the line sideways at the end. A reason string with no room. */
function knobStroke(box, board, script) {
  const [pressX, pressY] = knobPress(box);
  const [glassFirst, glassLast] = glassSpan(board, false, pressX);
  const target = script.end === "max" ? glassFirst : glassLast;
  if (Math.abs(target - pressY) < millimetresToPixels(4, board.dpi)) return "no room on the glass for a stroke";
  const press = [Math.round(pressX), Math.round(pressY)];
  const stroke = [press, ...between(press, [pressX, target], script.speed === "fast" ? FAST_MOVES : SLOW_MOVES).map(([x, y]) => [Math.round(x), Math.round(y)])];
  if (script.offTrack) {
    const aside = millimetresToPixels(5, board.dpi), leave = [pressX + aside, pressX - aside].map((x) => [Math.round(x), Math.round(target)]).find((spot) => glassHas(board, spot));
    if (leave) stroke.push(leave);
  }
  return stroke;
}

/* A knob's script: strokes from where the control is after each, until they cover its travel and a quarter; a reason
 * string when they cannot. A turned part may carry its own grip, so each stroke looks for it again. */
function runKnob(session, board, control, part, script) {
  const reports = [];
  script.strokes = [];
  for (let covered = 0; covered < part.travel * 1.25;) {
    const now = placed(session.tree(true), board).get(control.id);
    const stroke = typeof now === "object" ? knobStroke(now, board, script) : `moved out of reach: ${now}`;
    if (typeof stroke === "string") return stroke;
    if (script.strokes.push(stroke) > 12) return "its travel takes more than 12 strokes of the glass";
    reports.push(...(runScript(session, script, [stroke], now.clip) ?? []));
    covered += Math.max(...stroke.map(([, y]) => Math.abs(y - stroke[0][1])));
  }
  return reports;
}

/* An angle part's or an arc's stroke turning toward `end`, on its ring or `outside` it: from just inside the other
 * end round past this one into the gap (absolute), or by the travel and a fifth from its grip (relative). Degrees, 0
 * at three o'clock, clockwise; a point off the glass comes in along its radius, so it keeps its angle. */
function rotaryStrokes(part, box, board, end, speed, outside) {
  const centreX = box.x + box.w / 2, centreY = box.y + box.h / 2, outer = Math.min(box.w, box.h) / 2;
  const inner = part.axis === "arc" ? outer * 0.75 : part.innerPixels ?? (part.innerUnits !== null && part.innerUnits !== undefined
    ? part.innerUnits * outer / 50 : Math.max(millimetresToPixels(3, board.dpi), outer / 4));
  let radius = part.axis === "arc" ? outer * 0.85 : inner + (outer - inner) * 0.6;
  const clockwise = (end === "max") !== part.reverse;
  const ring = (angle, distance) => [centreX + distance * Math.cos(angle * Math.PI / 180), centreY + distance * Math.sin(angle * Math.PI / 180)];
  const inward = (angle, from = radius, least = inner * 1.1) => {
    for (let distance = from; distance > least; distance *= 0.97) if (glassHas(board, ring(angle, distance))) return ring(angle, distance);
    return null;
  };
  const gap = 360 - part.sweep, step = speed === "fast" ? 60 : 10;
  let from, turn;
  if (part.relative) {
    const grip = box.grips?.[0];   // a hit-shaped drag takes its press through a child that rides the part
    if (grip) {
      radius = Math.hypot(grip[0] - centreX, grip[1] - centreY);
      if (radius < millimetresToPixels(5, board.dpi)) return "its grip sits too close to its pivot for a finger to circle";
      from = Math.atan2(grip[1] - centreY, grip[0] - centreX) * 180 / Math.PI;
    } else from = part.minAngle + part.sweep / 2;
    turn = part.sweep * 1.2;
  } else {
    if (!inward(clockwise ? part.minAngle + part.sweep : part.minAngle)) return OFF_GLASS;
    from = clockwise ? part.minAngle + 2 : part.minAngle + part.sweep - 2;
    turn = part.sweep - 4 + Math.min(gap / 2, 30);
  }
  const angles = [from];
  for (let done = step; done < turn; done += step) angles.push(from + (clockwise ? done : -done));
  angles.push(from + (clockwise ? turn : -turn));
  if (!outside) {
    const points = angles.map((angle) => inward(angle));
    if (points.some((spot) => !spot)) return RING_OFF_GLASS;
    return [points.map(([x, y]) => [Math.round(x), Math.round(y)])];
  }
  // A finger lands on the ring where it can and slides out; it cannot land outside it.
  const rim = Math.max(radius, outer);
  const beyond = angles.map((angle) => inward(angle, rim * 1.12, rim * 1.05));   // 1.05-1.2 radii: turn and rise blend (UI-68)
  if (beyond.some((spot) => !spot)) return "no room on the glass outside its ring";
  const landing = angles.findIndex((angle) => {
    const spot = inward(angle);
    return spot && spot[0] >= box.clip.x1 && spot[0] <= box.clip.x2 && spot[1] >= box.clip.y1 && spot[1] <= box.clip.y2;
  });
  if (landing < 0) return "no point of its ring a finger can land on";
  const points = [inward(angles[landing]), ...beyond.slice(landing)];
  return [points.map(([x, y]) => [Math.round(x), Math.round(y)])];
}

/* The scripts one part gets on one board, each with the invariant its end is judged under: each direction slow and
 * fast (D1, R1, A1, A6), off the track (D3, R2: a linear finger leaving it sideways at the end; A2: a rotary one
 * circling just outside its ring) and, on an absolute linear part, a stop and a tap on the last pixel (D2). A script
 * with no room is left out and counted; an end off the glass is the part's D7 finding. */
function scriptsFor(part, box, board) {
  const rotary = part.axis === "angle" || part.axis === "arc";
  const absoluteLinear = !rotary && !part.relative;
  const reach = rotary ? (part.relative ? "A6" : "A1") : part.relative ? "R1" : "D1";
  const scripts = [];
  for (const end of ["max", "min"]) {
    const way = rotary ? ((end === "max") !== part.reverse ? "clockwise" : "counter-clockwise") : `toward ${end}`;
    for (const speed of ["slow", "fast"]) scripts.push({ name: `${speed} ${way}`, end, speed, hold: speed === "slow", invariant: reach });
    scripts.push({ name: rotary ? `${way} just outside the ring` : `off the track ${way}`, end, speed: "slow", hold: true, offTrack: true,
      invariant: rotary ? "A2" : part.relative ? "R2" : "D3" });
    if (absoluteLinear) {
      scripts.push({ name: `${way}, stopping on the last pixel`, end, speed: "slow", hold: true, stop: "pixel", invariant: "D2", optional: true });
      scripts.push({ name: `a tap on the ${end} end's last pixel`, end, speed: "slow", hold: true, stop: "tap", invariant: "D2", optional: true });
    }
  }
  const left = [];
  for (const script of scripts) {
    const strokes = strokesFor(part, box, board, script);
    if (typeof strokes !== "string") continue;
    if (!script.offTrack && !script.optional) return strokes;
    left.push(`${script.offTrack ? "off-the-track" : "last-pixel"} sweeps left out: ${strokes}`);
    script.left = true;
  }
  const kept = scripts.filter((script) => !script.left);
  kept.left = left;
  return kept;
}

/* A script's strokes on the control where it is now: a drag moves grips, and a value may move the layout. */
function strokesFor(part, box, board, script) {
  if (part.knob) {
    const stroke = knobStroke(box, board, script);
    return typeof stroke === "string" ? stroke : [stroke];
  }
  const rotary = part.axis === "angle" || part.axis === "arc";
  return rotary ? rotaryStrokes(part, box, board, script.end, script.speed, script.offTrack) : linearStrokes(part, box, board, script);
}

/* ------------------------------------------------------- driving a board --- */

async function boardSession(module, resident, docText, stateText, board) {
  const encoder = new TextEncoder();
  const instance = await resident(module, { env: ["LUMILANG_THEME_DISPLAY=colour"], files: new Map() });
  instance.files.set("doc.lumi.json", encoder.encode(docText));
  let frames = 0;
  const call = (extra) => {
    frames++;
    const argv = ["--size", board.size, "--dpi", String(board.dpi), "--shape", board.shape, "--nav", "gesture", "--scale", "1",
      "--seed", "1", "--doc", "/doc.lumi.json", "--state", stateText, ...extra];
    instance.files.set("cmd", encoder.encode(argv.join("\0")));
    return String(instance.call().stdout ?? "");
  };
  const tagged = (out, tag) => out.split("\n").filter((line) => line.startsWith(`${tag} `)).map((line) => JSON.parse(line.slice(tag.length + 1)));
  const tree = (resume) => tagged(call(["--tick", resume ? String(FRAME_MS) : "1000", ...(resume ? ["--resume"] : [])]), "@@W");
  const touch = (point, down, tick = FRAME_MS) => tagged(call(["--tick", String(tick), "--resume", "--no-tree", "--touch", `${point[0]},${point[1]},${down ? 1 : 0}`]), "@@FEV");
  return { tree, touch, frames: () => frames };
}

/* Where each named widget is, the part of it its ancestors leave visible (LVGL hits nothing outside a parent) and
 * the centres of its clickable descendants; a skip reason for one that cannot be pressed in this state. */
function placed(rows, board) {
  const where = new Map(), stack = [], pressed = [];
  for (const row of rows) {
    stack.length = row.depth;
    const parent = stack.at(-1);
    const box = { x1: row.x, y1: row.y, x2: row.x + row.w - 1, y2: row.y + row.h - 1 };
    const clip = parent && row.depth > 1 ? { x1: Math.max(box.x1, parent.clip.x1), y1: Math.max(box.y1, parent.clip.y1),
      x2: Math.min(box.x2, parent.clip.x2), y2: Math.min(box.y2, parent.clip.y2) } : box;
    const hidden = row.hidden || Boolean(parent?.hidden), disabled = row.enabled === false || Boolean(parent?.disabled);
    const scrolls = Boolean(row.scroll) || Boolean(parent?.scrolls);
    const owners = parent ? [...parent.owners] : [];
    stack[row.depth] = { clip, hidden, disabled, scrolls, owners };
    const inClip = row.cx >= clip.x1 && row.cx <= clip.x2 && row.cy >= clip.y1 && row.cy <= clip.y2;
    if ((row.clickable || row.drag) && !hidden) pressed.push({ order: rows.indexOf(row), clip, owners });
    if (row.clickable && inClip && glassHas(board, [row.cx, row.cy])) for (const owner of owners) owner.grips.push([row.cx, row.cy]);
    if (!row.name) continue;
    const offGlass = row.x < 0 || row.y < 0 || row.x + row.w > board.w || row.y + row.h > board.h;
    const reason = hidden ? "hidden in the first state" : disabled ? "disabled in the first state"
      : !(row.w > 0 && row.h > 0) ? "laid out empty on this board"
      : !glassHas(board, [row.cx, row.cy]) ? (scrolls ? "scrolled out of view in the first state" : CENTRE_OFF_GLASS)
      : offGlass && scrolls ? "partly scrolled out in the first state" : null;
    const entry = reason ?? { order: rows.indexOf(row), above: pressed, x: row.x, y: row.y, w: row.w, h: row.h, clip, grips: [] };
    if (!reason) stack[row.depth].owners.push(entry);
    where.set(row.name, entry);
  }
  return where;
}

/* A script's reports; each stroke presses at its first point a finger can land on (inside what the ancestors leave
 * visible) and follows it from there. Null when no stroke has such a point. */
function runScript(session, script, strokes, clip) {
  const reports = [];
  let landed = false;
  for (const full of strokes) {
    const first = full.findIndex(([x, y]) => x >= clip.x1 && x <= clip.x2 && y >= clip.y1 && y <= clip.y2);
    if (first < 0) continue;
    landed = true;
    const stroke = full.slice(first);
    stroke.forEach((point, index) => reports.push(...session.touch(point, true, index ? FRAME_MS : 1)));
    if (script.hold) for (let frame = 0; frame < HOLD_FRAMES; frame++) reports.push(...session.touch(stroke.at(-1), true, 100));
    reports.push(...session.touch(stroke.at(-1), false));
  }
  return landed ? reports : null;
}

const near = (first, second, span) => Math.abs(first - second) <= Math.max(1e-9, Math.abs(span) * 1e-6);
const exactly = (reported, wanted) => reported === Number(wanted.toPrecision(6));   // @@FEV prints %.6g

/* One part's verdicts on one board from its scripts' reports: failing invariants with the detail that shows it. */
function judge(part, outcomes) {
  const failures = [];
  const span = part.max - part.min;
  const rotary = part.axis === "angle" || part.axis === "arc";
  const ends = { max: [], min: [] };
  let responded = false;
  if (!outcomes.length) return [];
  if (outcomes.every(({ reports }) => reports === null)) return [["D7", "no point of any stroke lands on the visible part of the control"]];
  for (const { script, reports } of outcomes) {
    if (reports === null) {
      failures.push(["D7", `${script.name}: no point of it lands on the visible control`]);
      continue;
    }
    const mine = reports.filter((report) => report.from === part.key && typeof report.value === "number");
    const committed = mine.filter((report) => report.verb === part.verbEnd);
    const live = part.verbLive === part.verbEnd ? [] : mine.filter((report) => report.verb === part.verbLive);
    responded ||= mine.length > 0;
    for (const report of mine) {
      if (report.value < part.min || report.value > part.max)
        failures.push([rotary ? "A3" : "D3", `${script.name}: reported ${report.value} outside ${part.min}..${part.max}`]);
    }
    const last = committed.at(-1)?.value, wanted = part[script.end];
    const others = [...new Set(reports.map((report) => report.from).filter((from) => from !== part.key))];
    const why = others.length ? `; the press also reached ${others.join(", ")}` : "";
    if (!script.stop) ends[script.end].push(last);
    if (last === undefined || !exactly(last, wanted)) {
      const residue = last !== undefined && Math.abs(last - wanted) <= Math.abs(span) * 1e-4;
      failures.push([residue ? "A4" : script.invariant, `${script.name}: reached ${last ?? "nothing"}, want ${wanted}${why}`]);
    }
    if (script.hold && live.length && last !== undefined && live.at(-1).value !== last)
      failures.push(["D6", `${script.name}: showed ${live.at(-1).value}, released ${last}`]);
  }
  if (!responded) {
    const others = [...new Set(outcomes.flatMap(({ reports }) => (reports ?? []).map((report) => report.from)))];
    return [["D7", `no report from ${part.key} in ${outcomes.length} scripts${others.length ? `; the press went to ${others.join(", ")}` : ""}`]];
  }
  const shortBy = (end) => Math.max(...ends[end].map((last) => (last === undefined ? Infinity : Math.abs(last - part[end]))));
  const said = (end) => (shortBy(end) === Infinity ? "never committed" : `missed by ${shortBy(end)}`);
  const missedBoth = ends.max.length && ends.min.length && !near(shortBy("max"), 0, span) && !near(shortBy("min"), 0, span);   // one end missed is a reach finding
  if (missedBoth && !near(shortBy("max"), shortBy("min"), span)) failures.push(["D5", `max ${said("max")}, min ${said("min")}`]);
  if (part.step > 0 && !near(Math.round(span / part.step) * part.step, span, span))
    failures.push(["D4", `${part.min}..${part.max} is not a whole number of steps of ${part.step}`]);
  return failures;
}

/* One part's scripts, each placed where the control is now; the outcomes and what was left out. */
function runPart(session, board, control, part, scripts, skip) {
  const outcomes = [];
  for (const script of scripts) {
    if (part.knob) {
      const reports = runKnob(session, board, control, part, script);
      if (typeof reports === "string") skip(`a knob's sweep left out: ${reports}`);
      else outcomes.push({ script, reports });
      continue;
    }
    const now = placed(session.tree(true), board).get(control.id);
    script.strokes = typeof now === "object" ? strokesFor(part, now, board, script) : `moved out of reach: ${now}`;
    if (typeof script.strokes === "string") skip(`a sweep left out after the one before it moved the control: ${script.strokes}`);
    else outcomes.push({ script, reports: runScript(session, script, script.strokes, now.clip) });
  }
  return outcomes;
}

/* One document on every board: its findings, coverage and skip reasons. */
async function sweepDocument(job, module, tools) {
  const { controls, doc } = controlsOf(job.path, tools);
  const result = { doc: job.name, boards: job.boards, controls: controls.length, parts: 0, scripts: 0, frames: 0, failures: [], skipped: {}, list: [] };
  const skip = (reason) => { result.skipped[reason] = (result.skipped[reason] ?? 0) + 1; };
  const byKey = new Map();
  const fail = (named, boardName, invariant, detail) => {
    const key = `${job.name}#${named}@${boardName}:${invariant}`;
    if (!byKey.has(key)) result.failures.push(byKey.set(key, { key, details: [], rerun: `--examples ${job.example} --only '^${job.name}\\.' --boards ${boardName} --verbose` }).get(key));
    byKey.get(key).details.push(detail);
  };
  const unswept = (named, boardName, reason) => (FINDINGS.has(reason) ? fail(named, boardName, "D7", reason) : skip(reason));
  if (!controls.length) return result;
  const docText = JSON.stringify(doc);
  for (const boardName of job.boards) {
    const board = boardName === "docs" ? job.docsBoard : BOARDS[boardName];
    const session = await boardSession(module, tools.resident, docText, job.state, board);
    session.tree(false);
    for (const control of controls) {
      const { parts = [], skipped = [] } = partsFor(control, board.dpi);
      skipped.forEach(skip);
      if (!parts.length) continue;
      const box = placed(session.tree(true), board).get(control.id) ?? "not built in the first state";
      for (const part of parts) {
        const named = parts.length > 1 ? `${control.label}:${part.axis}` : control.label;
        const scripts = typeof box === "string" ? box : scriptsFor(part, box, board);
        if (typeof scripts === "string") {
          unswept(named, boardName, scripts);
          if (job.verbose) result.list.push(`${named} ${boardName} not swept: ${scripts}`);
          continue;
        }
        result.parts++;
        scripts.left.forEach(skip);
        if (job.list) {
          result.list.push(`${named} ${boardName} ${part.axis} ${part.min}..${part.max}: ${scripts.map((script) => script.name).join(", ")}`);
          continue;
        }
        const outcomes = runPart(session, board, control, part, scripts, skip);
        result.scripts += outcomes.length;
        if (job.verbose) for (const { script, reports } of outcomes)
          result.list.push(`${named} ${boardName} box ${JSON.stringify([box.x, box.y, box.w, box.h])} ${script.name} ${JSON.stringify(script.strokes)}: ${JSON.stringify((reports ?? []).map((r) => [r.verb, r.from, r.value]))}`);
        for (const [invariant, detail] of judge(part, outcomes)) fail(named, boardName, invariant, detail);
      }
    }
    result.frames += session.frames();
  }
  return result;
}

async function workerTools() {
  const { resident } = await import(pathToFileURL(join(ROOT, "tools", "websim", "wasi.js")));
  const { expand } = await import(pathToFileURL(join(LUMILANGCHECK, "lumilangexpand.js")));
  const { NODE_TYPES } = await import(pathToFileURL(join(LUMILANGCHECK, "lumilangcheck.js")));
  const { resolve: resolveUse } = await import(pathToFileURL(join(LUMILANGCHECK, "lumilanglib.js")));
  const { loadLibs } = await import(pathToFileURL(join(LUMILANGCHECK, "libload.js")));   // namecheck: ok libload.js exports loadLibs
  const libraries = loadLibs([join(ROOT, "lumilang", "lib")]);
  const resolveDoc = (doc) => {
    const resolved = resolveUse(doc, libraries);
    if (resolved.problems.some((problem) => problem.severity === "error")) throw new Error(`use does not resolve: ${resolved.problems.map((p) => p.message).join("; ")}`);
    return resolved.doc;
  };
  return { resident, expand, nodeTypes: NODE_TYPES, resolve: resolveDoc };
}

/* ------------------------------------------------------------ the ratchet --- */

/* interaction-known.json: `document#control@board:invariant` -> { issue, detail }. */
const readKnown = () => (existsSync(KNOWN) ? JSON.parse(readFileSync(KNOWN, "utf8")) : {});
const writeKnown = (known) => writeFileSync(KNOWN, `${JSON.stringify(Object.fromEntries(Object.entries(known).sort(([first], [second]) => first.localeCompare(second))), null, 1)}\n`);
const docOf = (key) => key.slice(0, key.indexOf("#"));
const boardOf = (key) => key.slice(key.lastIndexOf("@") + 1, key.lastIndexOf(":"));

/* Held entries whose issue GitHub reports closed: a closed issue's failures must be gone or re-filed. */
async function closedIssues(known) {
  const repository = process.env.GITHUB_REPOSITORY, token = process.env.GH_TOKEN;
  if (!repository || !token) throw new Error("--issues needs GITHUB_REPOSITORY and GH_TOKEN");
  const closed = new Set();
  for (const issue of new Set(Object.values(known).map((entry) => entry.issue).filter(Number.isInteger))) {
    const response = await fetch(`https://api.github.com/repos/${repository}/issues/${issue}`, { headers: { authorization: `Bearer ${token}`, accept: "application/vnd.github+json" } });
    if (!response.ok) throw new Error(`issue #${issue}: HTTP ${response.status}`);
    if ((await response.json()).state === "closed") closed.add(issue);
  }
  return closed;
}

function flagValue(args, flag) {
  const at = args.indexOf(flag);
  return at >= 0 ? args[at + 1] : undefined;
}

async function main() {
  const args = process.argv.slice(2);
  if (args.includes("--help") || args.includes("-h")) {
    console.log(USAGE.replace("BOARD_NAMES", Object.keys(BOARDS).join(",")));
    return;
  }
  const valued = new Set(["--examples", "--only", "--boards", "--jobs"]);
  const positional = args.filter((argument, index) => !argument.startsWith("--") && !valued.has(args[index - 1]));
  const wasm = resolve(positional[0] ?? join(ROOT, "tools", "wasmsim", "build", "render.wasm"));
  if (!existsSync(wasm)) {
    console.error(`test_interaction: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
    process.exit(2);
  }
  const only = flagValue(args, "--only") ? new RegExp(flagValue(args, "--only")) : null;
  const wanted = flagValue(args, "--examples")?.split(/[\s,]+/).filter(Boolean);
  const boards = flagValue(args, "--boards")?.split(",") ?? Object.keys(BOARDS);
  const unknownBoards = boards.filter((name) => !(name in BOARDS));
  if (unknownBoards.length) { console.error(`test_interaction: no board ${unknownBoards.join(", ")}`); process.exit(2); }
  const documentsOf = (example) => readdirSync(join(EXAMPLES, example)).filter((name) => name.endsWith(".lumi.json") && !name.startsWith("_")).sort();
  const examples = readdirSync(EXAMPLES, { withFileTypes: true }).filter((entry) => entry.isDirectory() && documentsOf(entry.name).length).map((entry) => entry.name);
  const missing = (wanted ?? []).filter((name) => !examples.includes(name));
  if (missing.length) { console.error(`test_interaction: no example ${missing.join(", ")}`); process.exit(2); }
  const jobs = [];
  for (const example of (wanted ?? examples).sort()) {
    for (const file of documentsOf(example)) {
      if (only && !only.test(file)) continue;
      const path = join(EXAMPLES, example, file);
      const statePath = path.replace(/\.lumi\.json$/, ".state.json");
      let state = existsSync(statePath) ? JSON.parse(readFileSync(statePath, "utf8")) : {};
      if (Array.isArray(state)) state = state[0] ?? {};
      const name = file.slice(0, -".lumi.json".length);
      jobs.push({ name, example, path, state: JSON.stringify(state), boards, docsBoard: docsBoard(example, name),
        list: args.includes("--list"), verbose: args.includes("--verbose") });
    }
  }
  if (!jobs.length) { console.error("test_interaction: no document to sweep"); process.exit(2); }

  const started = performance.now();
  const module = await WebAssembly.compile(readFileSync(wasm));
  const workerCount = Math.max(1, Math.min(Number(flagValue(args, "--jobs") ?? availableParallelism()), jobs.length));
  const results = [];
  const workers = Array.from({ length: workerCount }, () => new Worker(fileURLToPath(import.meta.url), { workerData: { module } }));
  await new Promise((done, fail) => {
    let next = 0;
    const feed = (worker) => { if (next < jobs.length) worker.postMessage(jobs[next++]); };
    for (const worker of workers) {
      worker.on("message", (result) => {
        results.push(result);
        if (results.length === jobs.length) done();
        else feed(worker);
      });
      worker.on("error", fail);
      feed(worker);
    }
  });
  await Promise.all(workers.map((worker) => worker.terminate()));
  results.sort((first, second) => first.doc.localeCompare(second.doc));

  const errors = results.filter((result) => result.error);
  for (const result of errors) console.log(`ERROR ${result.doc}: ${result.error}`);
  if (args.includes("--list") || args.includes("--verbose")) {
    for (const result of results) for (const line of result.list ?? []) console.log(`${result.doc} ${line}`);
  }
  const found = new Map(results.flatMap((result) => result.failures ?? []).map((failure) => [failure.key, failure]));
  const ran = new Set(results.flatMap((result) => (result.boards ?? []).map((board) => `${result.doc} ${board}`)));
  const coveredBy = (key) => ran.has(`${docOf(key)} ${boardOf(key)}`);
  const known = readKnown();
  const knownHere = Object.keys(known).filter(coveredBy);
  const fresh = [...found.keys()].filter((key) => !(key in known)).sort();
  const fixed = knownHere.filter((key) => !found.has(key)).sort();
  const unfiled = knownHere.filter((key) => found.has(key) && !Number.isInteger(known[key].issue)).sort();

  const total = (field) => results.reduce((sum, result) => sum + (result[field] ?? 0), 0);
  const skipped = {};
  for (const result of results) for (const [reason, count] of Object.entries(result.skipped ?? {})) skipped[reason] = (skipped[reason] ?? 0) + count;
  const seconds = ((performance.now() - started) / 1000).toFixed(1);
  console.log(`interaction: ${jobs.length} documents, ${total("controls")} controls, ${total("parts")} part sweeps on ${boards.length} boards, `
    + `${total("scripts")} scripts, ${total("frames")} frames, ${seconds} s on ${workerCount} workers`);
  for (const [reason, count] of Object.entries(skipped).sort()) console.log(`  not swept: ${count} x ${reason}`);
  if (args.includes("--list")) process.exit(errors.length ? 1 : 0);
  if (!total("scripts")) { console.log("FAIL no stroke ran: nothing was judged (CI-14)"); process.exit(1); }

  if (args.includes("--record")) {
    const kept = Object.fromEntries(Object.entries(known).filter(([key]) => !coveredBy(key)));
    for (const [key, failure] of found) kept[key] = { issue: known[key]?.issue ?? null, detail: failure.details[0] };
    writeKnown(kept);
    console.log(`recorded ${found.size} failure(s) into ${KNOWN}; give each new one its issue`);
    process.exit(errors.length ? 1 : 0);
  }
  const closed = args.includes("--issues") ? await closedIssues(Object.fromEntries(knownHere.map((key) => [key, known[key]]))) : new Set();
  const reopened = knownHere.filter((key) => found.has(key) && closed.has(known[key].issue)).sort();
  for (const key of fresh) {
    console.log(`FAIL ${key}`);
    for (const detail of found.get(key).details) console.log(`       ${detail}`);
    console.log(`       rerun: node panel/test/test_interaction.mjs ${found.get(key).rerun}`);
  }
  for (const key of fixed) console.log(`FIXED ${key} - passes now: drop it from interaction-known.json (or --record)`);
  for (const key of unfiled) console.log(`UNFILED ${key} - held with no issue: give it one`);
  for (const key of reopened) console.log(`CLOSED ${key} - issue #${known[key].issue} is closed but this still fails`);
  console.log(`${found.size} failing, ${found.size - fresh.length} of them known; ${fresh.length} new, ${fixed.length} known that now pass, `
    + `${unfiled.length} without an issue, ${reopened.length} under a closed issue`);
  for (const [name, text] of Object.entries(INVARIANTS)) if (fresh.some((key) => key.endsWith(`:${name}`))) console.log(`  ${name}: ${text}`);
  process.exit(errors.length || fresh.length || fixed.length || unfiled.length || reopened.length ? 1 : 0);
}

if (!isMainThread) {
  const tools = await workerTools();
  parentPort.on("message", async (job) => {
    try {
      parentPort.postMessage(await sweepDocument(job, workerData.module, tools));
    } catch (error) {
      parentPort.postMessage({ doc: job.name, error: String(error?.stack ?? error) });
    }
  });
} else {
  await main();
}
