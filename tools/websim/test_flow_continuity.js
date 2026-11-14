/* A flow's phase after a retune is carried over as "the same fraction of
 * the new loop" (line_flow_run(), lumilang_style.inc). That rescale used to
 * floor() the result - a one-sided bias that only ever loses a fraction
 * of a millisecond, never gains one. Under the old cold-boot-per-frame
 * render model nothing survived one retune to accumulate that loss; a
 * resumed session (WEB-10) keeps the same line_draw_t alive across calls,
 * and a bound value that is genuinely live (a real sensor's jitter around
 * one stable reading, not a fixed committed state) retunes on nearly
 * every call, so the bias compounds - a few ms after a handful of
 * retunes, tens of ms after dozens, on and on for as long as the session
 * runs.
 *
 * This drives energy-flow's solar_link through 200 resumed frames with
 * two raw readings 10W apart (2400/2390 - the committed default plus one
 * ADC-jitter step, still `count: 3`/`motion: flow` bound to `solar_w`
 * exactly as WEB-8's docs card runs it), one retune on almost every call,
 * spanning more than one of solar_link's own ~3000ms loop periods at the
 * default reading. `--flow-state` reads line_flow_run()'s own
 * phase_ms/loop_ms (lumilang_line_debug_state(), @req UI-36) after each call
 * and this checks it against an independent reconstruction of where the
 * flow should be if no retune ever lost time - flooring drifts this past
 * 200ms before frame 200; a single-frame or single-retune check would not
 * have seen either version differ from the other at all.
 *
 *   node tools/websim/test_flow_continuity.js [render.wasm]
 *
 * @req UI-36
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { resident } from "./wasi.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const wasm = resolve(process.argv[2]
    || (existsSync(join(HERE, "build", "sim", "render.wasm"))
        ? join(HERE, "build", "sim", "render.wasm")
        : join(ROOT, "tools", "wasmsim", "build", "render.wasm")));

function refuse(what, how) {
    console.error(`test_flow_continuity: ${what}\n  ${how}`);
    process.exit(2);
}
if (!existsSync(wasm))
    refuse(`no renderer at ${wasm}`, "build one: python3 tools/wasmsim/wasmsim.py build");

const module_ = await WebAssembly.compile(readFileSync(wasm));
const enc = new TextEncoder();
const env = ["LUMILANG_THEME=hearth-dark"];
const doc = readFileSync(join(ROOT, "lumilang", "examples", "energy-flow", "energy-flow.lumi.json"));
const SIZE = "320x240";
const STEP_MS = 33;
const FRAMES = 200; // ~6.6s, > 2 loop periods of solar_link's ~3000ms

function stateAt(i) {
    const solar_w = (i % 2 === 0) ? 2400 : 2390;
    return JSON.stringify({ solar_w, mains_w: 900, batt_w: 0 });
}
function argv(tickMs, resume, state) {
    const a = ["--size", SIZE, "--dpi", "150", "--shape", "rect", "--nav", "gesture",
        "--scale", "1", "--tick", String(tickMs), "--seed", "1",
        "--doc", "/doc.lumi.json", "--no-tree", "--state", state,
        "--flow-state", "solar_link"];
    if (resume) a.push("--resume");
    return a;
}
function call(inst, tickMs, resume, state) {
    inst.files.set("doc.lumi.json", doc);
    inst.files.set("cmd", enc.encode(argv(tickMs, resume, state).join("\0")));
    return inst.call();
}
function parseFlow(stdout) {
    const m = stdout.match(/@@FLOW (\{.*\})/);
    return m ? JSON.parse(m[1]) : null;
}

const fail = [];
const check = (ok, msg) => { if (!ok) fail.push(msg); console.log(`${ok ? "ok  " : "FAIL"} ${msg}`); };

const inst = await resident(module_, { env, files: new Map() });
const boot = call(inst, 1000, false, stateAt(0));
if (boot.code !== 0) { console.error(`boot exit ${boot.code}: ${boot.stderr.slice(0, 300)}`); process.exit(1); }
const bootFlow = parseFlow(boot.stdout);
if (!bootFlow || !bootFlow.ok)
    refuse("solar_link has no active flow at boot",
        "energy-flow.lumi.json / its committed state.json may have changed");

// The independent reference: a fraction-of-loop that never floors, mod 1,
// advancing by the same real elapsed ms the render loop just advanced by,
// using whichever loop was active for that span. Double precision has
// far more headroom than this needs at these magnitudes and over these
// few hundred steps.
let idealFrac = bootFlow.phase_ms / bootFlow.loop_ms;
let prevLoop = bootFlow.loop_ms;
let maxDriftMs = 0;
let driftAt50 = null;
let ok = true, err = "";

for (let i = 0; i < FRAMES && ok; i++) {
    const out = call(inst, STEP_MS, true, stateAt(i + 1));
    if (out.code !== 0) { ok = false; err = `frame ${i} exit ${out.code}: ${out.stderr.slice(0, 300)}`; break; }
    const f = parseFlow(out.stdout);
    if (!f || !f.ok) continue; // an idle segment - nothing to check here

    idealFrac = (idealFrac + STEP_MS / prevLoop) % 1;
    const actualFrac = f.phase_ms / f.loop_ms;
    let driftMs = (actualFrac - idealFrac) * f.loop_ms;
    // fold a mod-1 wrap back into (-loop/2, loop/2] - a real wrap can put
    // the two sides of the boundary far apart in this metric without
    // either side being wrong.
    if (driftMs > f.loop_ms / 2) driftMs -= f.loop_ms;
    if (driftMs < -f.loop_ms / 2) driftMs += f.loop_ms;

    maxDriftMs = Math.max(maxDriftMs, Math.abs(driftMs));
    if (i === 49) driftAt50 = Math.abs(driftMs);
    prevLoop = f.loop_ms;
}

check(ok, `${FRAMES} resumed frames of a jittering bound value with no trap${ok ? "" : ` - ${err}`}`);
if (ok) {
    check(driftAt50 !== null && driftAt50 < 100,
        `drift stays under 100ms across the first 50 retunes `
        + `(measured: ${driftAt50 === null ? "n/a" : driftAt50.toFixed(2)}ms)`);
    check(maxDriftMs < 250,
        `drift stays under 250ms across all ${FRAMES} retunes / more than one loop period `
        + `(measured: ${maxDriftMs.toFixed(2)}ms) - a floor()'d rescale passes this point `
        + `before frame ${FRAMES}; only a multi-period sample sees it`);
}

console.log(fail.length ? `\n${fail.length} FAILED:\n  ${fail.join("\n  ")}`
    : "\nall checks passed (flow phase stays continuous across a jittering, resumed session)");
process.exitCode = fail.length ? 1 : 0;
