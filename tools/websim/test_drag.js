/* Does a real drag through the persistent-session path settle on a card
 * boundary, the way carousel/NOTES.md's QEMU boot proved on hardware?
 *
 * That proof drove `panel/main/sim_control.c`'s `LUMILANG`/`drag` bench verbs
 * against a booted firmware. This is the same question asked of
 * render.wasm's own resident instance instead: a `--touch` sample per
 * resumed `lumilang_frame()` call is what docs/src/components/LumiLangScreen.jsx
 * now feeds it from a real pointer drag (@req WEB-10), so driving the same
 * sequence here - down, ten glide steps, up, settle - exercises the exact
 * LVGL scroll/snap mechanism (`LV_OBJ_FLAG_SCROLL_ONE` +
 * `lv_obj_set_scroll_snap_x`, `lumilang/engine/lumilang_layout.inc`'s
 * `apply_scroll()`) the browser now reaches, with no JS-side arithmetic
 * standing in for it: every pixel below comes from the renderer.
 *
 *   node tools/websim/test_drag.js [render.wasm]
 *
 * @req WEB-10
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
    console.error(`test_drag: ${what}\n  ${how}`);
    process.exit(2);
}
if (!existsSync(wasm))
    refuse(`no renderer at ${wasm}`, "build one: python3 tools/wasmsim/wasmsim.py build");

const module_ = await WebAssembly.compile(readFileSync(wasm));
const enc = new TextEncoder();
const env = ["LUMILANG_THEME=hearth-dark"];
const SIZE = "320x240";
const DOC = readFileSync(join(ROOT, "lumilang", "examples", "carousel", "carousel.lumi.json"));

const fail = [];
const check = (ok, msg) => { if (!ok) fail.push(msg); console.log(`${ok ? "ok  " : "FAIL"} ${msg}`); };

/* One `@@W` line per node - just the x's this needs, not the full tree
 * parseTree() in docs/src/lib/lumilang.js builds; this test wants a handful of
 * named nodes' positions, not their nesting. */
function xOf(stdout) {
    const pos = {};
    for (const line of String(stdout).split("\n")) {
        const m = line.match(/^@@W (.*)$/);
        if (!m) continue;
        let w;
        try { w = JSON.parse(m[1]); } catch { continue; }
        if (w.name) pos[w.name] = w.x;
    }
    return pos;
}

async function boot(inst) {
    // No "render" here: lumilang_frame() (host_render.c) synthesises argv[0]
    // itself and reads /cmd as everything after it - see its own comment.
    const argv = ["--size", SIZE, "--dpi", "150", "--shape", "rect",
        "--nav", "gesture", "--scale", "1", "--tick", "1000", "--seed", "1",
        "--doc", "/doc.lumi.json", "--raw", "/f"];
    inst.files.set("doc.lumi.json", DOC);
    inst.files.set("cmd", enc.encode(argv.join("\0")));
    const out = inst.call();
    return xOf(out.stdout ?? "");
}

/* One resumed frame: `tickMs` of internal clock advance, one `--touch`
 * sample for LVGL's indev to read while it runs - exactly what
 * LumiLangScreen.jsx's onPointerMove/onPointerUp feed through per real
 * animation frame. */
function step(inst, tickMs, x, y, down) {
    const argv = ["--size", SIZE, "--dpi", "150", "--shape", "rect",
        "--nav", "gesture", "--scale", "1", "--tick", String(tickMs), "--seed", "1",
        "--doc", "/doc.lumi.json", "--raw", "/f", "--resume",
        "--touch", `${Math.round(x)},${Math.round(y)},${down ? 1 : 0}`];
    inst.files.set("doc.lumi.json", DOC);
    inst.files.set("cmd", enc.encode(argv.join("\0")));
    return inst.call();
}

/* A drag from (x1,y) to (x2,y): ten glide samples at 16ms apiece (the same
 * "a finger is not a teleport" reasoning host_scenario.c's own
 * deliver_drag() gives), then one release-and-settle call with enough
 * clock to run LVGL's own snap-to-boundary animation to completion inside
 * ONE resumed call's internal pump (pump_clock_ms() steps in 16ms ticks
 * regardless of how large the requested advance is). */
async function drag(x1, y, x2, y2, stepMs = 66, settleMs = 800) {
    const inst = await resident(module_, { env, files: new Map() });
    const before = await boot(inst);
    // 66ms/step by default: host_scenario.c's deliver_drag() paces its ten samples at twice its 33ms tick.
    for (let sample = 1; sample <= 10; sample++) {
        const x = x1 + (x2 - x1) * sample / 10;
        step(inst, stepMs, x, y2, 1);
    }
    const out = step(inst, settleMs, x2, y2, 0);
    return { before, after: xOf(out.stdout ?? "") };
}

const bootInst = await resident(module_, { env, files: new Map() });
const before = await boot(bootInst);
console.log(`boot: living x=${before.living}  kitchen x=${before.kitchen}`
    + `  bedroom x=${before.bedroom}  pitch=${before.kitchen - before.living}`);
const START = before.living;
const PITCH = before.kitchen - before.living;

/* Past the ~12px/2mm scroll-vs-tap threshold and short of the pitch - the
 * same shape carousel/NOTES.md's `espsim drag 250 140 40 140` used, scaled
 * to this geometry's own pitch rather than that board's. */
const BIG = Math.round(PITCH * 0.7);
const big = await drag(200, 140, 200 - BIG, 140);
check(big.after.kitchen === START,
    `a ${BIG}px drag settles kitchen at the container start (x=${big.after.kitchen}, want ${START})`);
check(big.after.living === START - PITCH,
    `...and living one whole pitch back (x=${big.after.living}, want ${START - PITCH})`);

/* Past the threshold too, well under half the card width - carousel's own
 * card is the full content-box width, so half of it is well over PITCH/2. */
const SMALL = Math.round(PITCH * 0.2);
const small = await drag(200, 140, 200 - SMALL, 140);
check(small.after.living === START,
    `a ${SMALL}px drag settles back where it started (living x=${small.after.living}, want ${START})`);

/* #1460: LVGL's snap follows the release speed, so a flick once skipped cards. @req UI-5 */
const fast = await drag(200, 140, 200 - BIG, 140, 16);
check(fast.after.kitchen === START,
    `a ${BIG}px flick in 160ms settles kitchen at the container start (x=${fast.after.kitchen}, want ${START})`);

console.log(fail.length ? `\n${fail.length} FAILED:\n  ${fail.join("\n  ")}` : "\nall checks passed");
process.exitCode = fail.length ? 1 : 0;
