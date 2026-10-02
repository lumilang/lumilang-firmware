/* render_ref32.wasm, the docs comparison's full-colour-depth twin, draws the 16-bit module's picture at more depth:
 * same documents, a band read at the 4 bytes a pixel LVGL drew it in (no trap, no garbage past the band).
 *
 *   node tools/websim/test_ref32.js [DIR holding render.wasm and render_ref32.wasm]
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { run } from "./wasi.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const dir = resolve(process.argv[2] || join(HERE, "build", "sim"));
for (const f of ["render.wasm", "render_ref32.wasm"]) {
    if (!existsSync(join(dir, f))) {
        console.error(`test_ref32: no ${f} in ${dir}\n  python3 tools/websim/mkwebsim.py tools/websim/build/sim`);
        process.exit(2);
    }
}
const mod16 = await WebAssembly.compile(readFileSync(join(dir, "render.wasm")));
const mod32 = await WebAssembly.compile(readFileSync(join(dir, "render_ref32.wasm")));
const fail = [];
const check = (ok, msg) => { if (!ok) fail.push(msg); console.log(`${ok ? "ok  " : "FAIL"} ${msg}`); };

async function frame(mod, doc, state, size) {
    const args = ["render", "--size", size, "--dpi", "150", "--shape", "rect", "--nav", "gesture", "--scale", "1",
        "--tick", "1000", "--seed", "1", "--doc", "/doc.lumi.json", "--raw", "/f", "--partial", "--no-tree", "--state", state];
    try {
        const r = await run(mod, { args, env: ["LUMILANG_THEME=hearth-dark"], files: new Map([["doc.lumi.json", doc]]) });
        return { code: r.code, why: r.stderr.trim().slice(0, 160), rgb: r.files.get(`f-${size}.rgb`) };
    } catch (e) {
        return { code: -1, why: String(e.message || e) };
    }
}

const ex = join(ROOT, "lumilang", "examples", "espresso");
const doc = readFileSync(join(ex, "espresso.lumi.json"));
const state = readFileSync(join(ex, "espresso.state.json"), "utf8").trim();
for (const size of ["400x400", "480x320", "320x240"]) {
    const [a, b] = [await frame(mod16, doc, state, size), await frame(mod32, doc, state, size)];
    check(a.code === 0 && b.code === 0 && a.rgb && b.rgb, `espresso ${size}: both modules draw (16: ${a.code} ${a.why || ""}, 32: ${b.code} ${b.why || ""})`);
    if (!a.rgb || !b.rgb) continue;
    let sum = 0;
    for (let i = 0; i < a.rgb.length; i++) sum += Math.abs(a.rgb[i] - b.rgb[i]);
    const mean = sum / a.rgb.length;
    // RGB565 rounds a channel by at most 4 levels; a band read at the wrong depth is another picture
    check(mean < 4, `espresso ${size}: mean channel difference 16 vs 32 bit ${mean.toFixed(2)} (< 4)`);
}
if (fail.length) { console.log(`\n${fail.length} failure(s)`); process.exit(1); }
console.log("\nall passed");
