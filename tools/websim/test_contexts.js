/* Many live documents in one instance, held frame by frame against one instance each.
 *
 * lumilang-widget.js draws every widget on a page through one render.wasm: each widget is a context
 * (lumilang_ctx_select, plus the statics render.ctx.json names, swapped by the host), so it keeps its own tree
 * and clock between frames. Nothing else would notice a context leaking into another - a static the table
 * missed, a timer LVGL ran for the wrong display - it draws a plausible widget. So: K contexts of four
 * documents boot, then animate interleaved with presses and drags, and every frame is compared, as the
 * widget's canvas would hold it, with the same calls made on an instance of its own. Then what an extra
 * context costs, against what an instance costs.
 *
 *   node tools/websim/test_contexts.js [--contexts K] [render.wasm]   (render.ctx.json beside it)
 *
 * @req WEB-23
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { resident } from "./wasi.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const args = process.argv.slice(2);
const ki = args.indexOf("--contexts");
const K = ki >= 0 ? Number(args[ki + 1]) : 40;
const wasm = resolve(args.filter((a, i) => !a.startsWith("--") && (ki < 0 || i !== ki + 1))[0] || join(HERE, "build", "sim", "render.wasm"));
const table = wasm.replace(/\.wasm$/, ".ctx.json");
for (const f of [wasm, table]) {
    if (!existsSync(f)) {
        console.error(`test_contexts: no ${f}\n  python3 tools/websim/mkwebsim.py --no-build tools/websim/build/sim`);
        process.exit(2);
    }
}
const blocks = JSON.parse(readFileSync(table, "utf8")).blocks;
const STATIC_BYTES = blocks.reduce((n, [, len]) => n + len, 0);
const mod = await WebAssembly.compile(readFileSync(wasm));
const env = ["LUMILANG_THEME=hearth-dark"];
const enc = new TextEncoder();
const DOCS = join(HERE, "bench", "docs");
const LR = join(ROOT, "lumilang", "examples", "living_room");
const lrState = JSON.parse(readFileSync(join(LR, "living_room.state.json"), "utf8"));

const KINDS = [
    ["button", join(DOCS, "button.lumi.json"), "120x48", (f) => `{"on":${f % 2}}`],
    ["tile", join(DOCS, "tile.lumi.json"), "160x96", (f) => `{"t":${(20 + f / 10).toFixed(1)}}`],
    ["gauge", join(DOCS, "gauge.lumi.json"), "120x120", (f) => `{"v":${(f * 7) % 100}}`],
    ["living_room", join(LR, "living_room.lumi.json"), "480x320", (f) => JSON.stringify({ ...lrState, lamp1: f % 2, blind_w: (f * 9) % 100 })],
];
const widgets = Array.from({ length: K }, (_, i) => {
    const [kind, path, size, state] = KINDS[i % KINDS.length];
    const [w, h] = size.split("x").map(Number);
    return { kind, size, w, h, state, doc: enc.encode(readFileSync(path, "utf8").replace(/"id": "(\w+)"/, `"id": "$1_${i}"`)) };
});

function frame(inst, wd, f, touch) {
    const a = ["--size", wd.size, "--dpi", "96", "--shape", "rect", "--nav", "gesture", "--scale", "1", "--partial",
        "--seed", "1", "--no-tree", "--fb", "--doc", "/doc.lumi.json", "--tick", f ? "33" : "1000", "--state", wd.state(f)];
    if (f) a.push("--resume", "--same-doc");
    if (f && touch) a.push("--touch", touch);
    if (!f) inst.files.set("doc.lumi.json", wd.doc);
    inst.files.set("cmd", enc.encode(a.join("\0")));
    const out = inst.call();
    if (out.code) throw new Error(`${wd.kind} frame ${f}: ${out.stderr.trim().split("\n").pop()}`);
    const { memory, lumilang_fb, lumilang_fb_dirty } = inst.exports;
    return { fb: new Uint8Array(memory.buffer, lumilang_fb(), wd.w * wd.h * 4), dirty: new Int32Array(memory.buffer, lumilang_fb_dirty(), 4) };
}

/* What the widget's canvas holds after this frame: its dirty rectangle laid over the last picture. */
function paint(wd, { fb, dirty: [x, y, dw, dh] }) {
    wd.pic ??= new Uint8Array(wd.w * wd.h * 4);
    for (let r = y; r < y + dh; r++) wd.pic.set(fb.subarray((r * wd.w + x) * 4, (r * wd.w + x + dw) * 4), (r * wd.w + x) * 4);
    return wd.pic;
}

const shared = await resident(mod, { env });
if (typeof shared.exports.lumilang_ctx_select !== "function") {
    console.error("test_contexts: this render.wasm has no lumilang_ctx_select export");
    process.exit(1);
}
const mem = () => new Uint8Array(shared.exports.memory.buffer);
function statics(buf, save) {
    const m = mem();
    let o = 0;
    for (const [a, n] of blocks) {
        if (save) buf.set(m.subarray(a, a + n), o); else m.set(buf.subarray(o, o + n), a);
        o += n;
    }
    return buf;
}
const pristine = statics(new Uint8Array(STATIC_BYTES), true);
const saved = new Map();
let cur = 0;
function select(id) {
    if (id === cur) return;
    if (!saved.has(cur)) saved.set(cur, new Uint8Array(STATIC_BYTES));
    statics(saved.get(cur), true);
    statics(saved.get(id) ?? pristine, false);
    shared.exports.lumilang_ctx_select(id);
    cur = id;
}

const failures = [];
let compared = 0;
function check(i, f, touch) {
    const wd = widgets[i];
    select(i + 1);
    const got = paint(wd, frame(shared, wd, f, touch));
    const want = frame(wd.own, wd, f, touch).fb;
    compared++;
    if (Buffer.compare(Buffer.from(got), Buffer.from(want))) failures.push(`${wd.kind} #${i} frame ${f}${touch ? ` touch ${touch}` : ""}`);
}

for (const wd of widgets) wd.own = await resident(mod, { env });
const before = shared.exports.memory.buffer.byteLength;
check(0, 0);
const afterOne = shared.exports.memory.buffer.byteLength;
for (let i = 1; i < K; i++) check(i, 0);
const afterAll = shared.exports.memory.buffer.byteLength;
const FRAMES = 24;
for (let f = 1; f <= FRAMES; f++) {
    for (let i = 0; i < K; i++) {
        const wd = widgets[i];
        // press, drag a little, release - then three frames untouched - on every widget, interleaved
        const touch = f % 6 < 3 ? `${(wd.w >> 1) + f},${wd.h >> 1},${f % 6 < 2 ? 1 : 0}` : null;
        check(i, f, touch);
    }
}

const ownBytes = widgets.reduce((n, wd) => n + wd.own.exports.memory.buffer.byteLength, 0) / K;
const perContext = (afterAll - afterOne) / (K - 1);
console.log(`test_contexts: ${K} contexts of ${KINDS.length} documents, ${compared} frames, ${failures.length} differ from an instance of their own`);
console.log(`  first context ${Math.round((afterOne - before) / 1024)} KB, each further one ${Math.round(perContext / 1024)} KB of wasm memory + ${STATIC_BYTES} B of statics; an instance of its own ${Math.round(ownBytes / 1024)} KB`);
for (const f of failures.slice(0, 10)) console.error(`  differs: ${f}`);
// The bound is the point of the exercise (research/lumilang-widget-scale.md): a context is a fraction of an instance.
const BOUND = 64 * 1024;
if (perContext > BOUND) console.error(`  a context costs ${Math.round(perContext / 1024)} KB, over the ${BOUND / 1024} KB this holds it to`);
process.exit(failures.length || perContext > BOUND ? 1 : 0);
