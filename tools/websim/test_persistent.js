/* Every example, run for real simulated minutes on the persistent-session
 * path LumiLangScreen.jsx now uses by default (@req WEB-10), not just the
 * single before/after resume test_resident.js already holds.
 *
 * Two things only a sustained run can catch, and this is what asks them:
 *
 * - a trap or a hang somewhere past frame one - the resident instance never
 *   restarts on this path the way it used to every single call, so a leak
 *   or a stale pointer that a fresh cold boot would have hidden gets many
 *   hundred calls to surface in;
 * - a document swapped out from under a live session, resident's own
 *   version of `lumilang_load()` replacing the active screen it read about
 *   in the "OS tier found on its first day" (plugin/host/README.md) - a
 *   real class of bug, on a path this page had never exercised for any
 *   sustained period before this requirement.
 *
 *   node tools/websim/test_persistent.js [render.wasm]
 *
 * @req WEB-10
 */
import { readFileSync, existsSync, readdirSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { resident } from "./wasi.js";
import { hasAmbientMotion } from "./ambient.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const wasm = resolve(process.argv[2]
    || (existsSync(join(HERE, "build", "sim", "render.wasm"))
        ? join(HERE, "build", "sim", "render.wasm")
        : join(ROOT, "tools", "wasmsim", "build", "render.wasm")));

function refuse(what, how) {
    console.error(`test_persistent: ${what}\n  ${how}`);
    process.exit(2);
}
if (!existsSync(wasm))
    refuse(`no renderer at ${wasm}`, "build one: python3 tools/wasmsim/wasmsim.py build");

const module_ = await WebAssembly.compile(readFileSync(wasm));
const enc = new TextEncoder();
const env = ["LUMILANG_THEME=hearth-dark"];
const SIZE = "320x240";
const EXAMPLES = join(ROOT, "lumilang", "examples");

const docs = readdirSync(EXAMPLES, { withFileTypes: true })
    .filter((d) => d.isDirectory() && existsSync(join(EXAMPLES, d.name, `${d.name}.lumi.json`)))
    .map((d) => ({
        name: d.name,
        doc: readFileSync(join(EXAMPLES, d.name, `${d.name}.lumi.json`)),
        state: existsSync(join(EXAMPLES, d.name, `${d.name}.state.json`))
            ? readFileSync(join(EXAMPLES, d.name, `${d.name}.state.json`), "utf8").trim() : null,
    }));

const fail = [];
const check = (ok, msg) => { if (!ok) fail.push(msg); console.log(`${ok ? "ok  " : "FAIL"} ${msg}`); };

function argv(tickMs, resume, docPath = "/doc.lumi.json", state = null, same = resume) {
    const a = ["--size", SIZE, "--dpi", "150", "--shape", "rect", "--nav", "gesture",
        "--scale", "1", "--tick", String(tickMs), "--seed", "1",
        "--doc", docPath, "--raw", "/f", "--no-tree"];
    if (resume) a.push("--resume");
    if (same) a.push("--same-doc");
    if (state) a.push("--state", state);
    return a;
}
function call(inst, doc, tickMs, resume, state, same = resume) {
    inst.files.set("doc.lumi.json", doc);
    inst.files.set("cmd", enc.encode(argv(tickMs, resume, "/doc.lumi.json", state, same).join("\0")));
    return inst.call();
}

/* -------------------------------------- N minutes, one instance, no crash */

const FRAMES = 300, STEP_MS = 33;  // ~10s of simulated time per example
/* Ambient motion the opening screen does not show - a page unbuilt or off screen, a zone the example does not open in (parking_*), or a machine at rest (lever_espresso): it must not repaint. */
const STILL_AT_OPEN = new Set(["pages", "pages_carousel", "pages_scroll", "pages_snap", "pages_overview", "pages_drill", "pages_sonos", "torture_home", "torture_home_full",
    "parking_apron", "parking_chart", "parking_diorama", "parking_gauge", "parking_hud", "parking_tennis", "lever_espresso"]);
for (const ex of docs) {
    const inst = await resident(module_, { env, files: new Map() });
    let ok = true, err = "";
    const rgbAt = new Map();
    let first = null, moved = false;  // any frame differing from the first: a blink or a flick holds one step in many
    let boot = call(inst, ex.doc, 1000, false, ex.state);
    if (boot.code !== 0) { ok = false; err = `boot exit ${boot.code}: ${boot.stderr.slice(0, 200)}`; }
    for (let i = 0; ok && i < FRAMES; i++) {
        const out = call(inst, ex.doc, STEP_MS, true, ex.state);
        if (out.code !== 0) { ok = false; err = `frame ${i} exit ${out.code}: ${out.stderr.slice(0, 200)}`; break; }
        const rgb = out.files.get(`f-${SIZE}.rgb`);
        if (i === 0 || i === FRAMES / 2 || i === FRAMES - 1) rgbAt.set(i, rgb);
        if (i > 0 && rgb && first && Buffer.compare(rgb, first) !== 0) moved = true;
        if (i === 0) first = rgb ? Buffer.from(rgb) : null;
    }
    check(ok, `${ex.name}: ${FRAMES} resumed frames at ${STEP_MS}ms with no trap`
        + `${ok ? "" : ` - ${err}`}`);
    if (!ok) continue;

    /* Ambient docs (hasAmbientMotion, ambient.js - `flow`'s lv_anim_t via
     * apply_motion(), or a tick-referencing points expr ticked straight off
     * lv_tick_get(), UI-43) keep moving independently of lumilang_load()
     * being called again - so frame 0 and frame 299 should now actually
     * differ, which they never could on the old cold-boot-every-frame model
     * (docs/README.md's own claim, and the reason for this requirement). A
     * document with nothing declared moving should stay exactly as still as
     * it always has - the same literal-vs-motion split IDLE_MS's own
     * comment in LumiLangScreen.jsx uses. */
    const a = rgbAt.get(0), b = rgbAt.get(FRAMES - 1);
    const same = a && b && a.length === b.length && a.every((v, i) => v === b[i]);
    if (hasAmbientMotion(ex.doc) && !STILL_AT_OPEN.has(ex.name)) {
        check(!same || moved, `${ex.name}: declares ambient motion and a frame differs `
            + `from frame 0 (real, continuing lv_anim_t)`);
    } else {
        check(same && !moved, `${ex.name}: ${STILL_AT_OPEN.has(ex.name) ? "its motion is off the opening screen" : "no declared motion"}, all ${FRAMES} frames are equal`);
    }
}

/* --------------------------------- a document swapped under a live session */

/* The screen-replacement lifecycle plugin/host/README.md's own "OS tier
 * found on its first day" section names (a deleted screen's timer still
 * firing) is exactly what lumilang_load() exercises when a resumed call's
 * document differs from the one its active screen was built from - this
 * page's editor does that on every keystroke once WEB-10 is default. Two
 * examples' worth of frames each, back and forth, is not exhaustive; it is
 * the one sequence a page never drove before this requirement. */
{
    const [A, B] = docs;
    const inst = await resident(module_, { env, files: new Map() });
    let ok = true, err = "";
    const seq = [A, B, A, B, A];
    for (let i = 0; ok && i < seq.length; i++) {
        for (let f = 0; ok && f < 20; f++) {
            const out = call(inst, seq[i].doc, 33, i > 0 || f > 0, seq[i].state, f > 0);
            if (out.code !== 0) { ok = false; err = `${seq[i].name} frame ${f}: exit ${out.code} - ${out.stderr.slice(0, 200)}`; }
        }
    }
    check(ok, `switching documents on one resumed instance (${A.name} <-> ${B.name}, `
        + `${seq.length * 20} frames) with no trap${ok ? "" : ` - ${err}`}`);
}

/* ---------------------------- a resumed frame patches, re-reading nothing */

/* The page's espresso with its shot moving, patched (--same-doc) against
 * re-read: a patch peaks at its state's parse, never the document's too. */
{
    const ex = docs.find((d) => d.name === "espresso");
    const states = [ex.state, JSON.stringify({ ...JSON.parse(ex.state), shot_ml: 40, shot_txt: "40 ml" })];
    const heap = (out) => JSON.parse((/^@@LUMILANG (.*)$/m.exec(out.stdout) || [0, "{}"])[1]);
    const run = async (same) => {
        const inst = await resident(module_, { env, files: new Map() });
        const seen = [heap(call(inst, ex.doc, 1000, false, states[0]))];
        for (let f = 0; f < 40; f++) seen.push(heap(call(inst, ex.doc, STEP_MS, true, states[Math.floor(f / 10) % 2], same)));
        return { peak: seen[seen.length - 1].heap_peak, live: Math.min(...seen.map((h) => h.heap_live)) };
    };
    const [patched, reread] = [await run(true), await run(false)];
    check(patched.peak < reread.peak && patched.live > 0,
        `${ex.name}: 40 resumed frames with a changing state peak at ${patched.peak} B patched, `
        + `${reread.peak} B re-reading the document, the live heap above zero (${patched.live} B)`);
}

console.log(fail.length ? `\n${fail.length} FAILED:\n  ${fail.join("\n  ")}`
    : `\nall checks passed (${docs.length} examples, ${FRAMES} frames each, plus the doc-switch run)`);
process.exitCode = fail.length ? 1 : 0;
