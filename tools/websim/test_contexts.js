/* Many live documents in one instance, held frame by frame against one instance each.
 *
 * <lumilang-widget> and the website draw every document on a page through one render.wasm: each is a context
 * (contexts.js), so it keeps its own tree and clock between frames. Nothing else would notice a context leaking into
 * another - a static the table missed, a timer LVGL ran for the wrong display, an area nobody was told of - it draws a
 * plausible widget. So: K contexts of five documents boot, then animate interleaved with presses and drags. Every frame,
 * put together from the areas it handed over, and every event it reported is compared with the same calls made on an
 * instance of its own, which also bounds how many pixels it may hand over. Then contexts change size, are freed and
 * opened again, and lose their canvas. Then what an extra context costs, against what an instance costs.
 *
 *   node tools/websim/test_contexts.js [--contexts K] [render.wasm]
 *
 * @req WEB-23
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { Contexts } from "./contexts.js";
import { resident } from "./wasi.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const args = process.argv.slice(2);
const ki = args.indexOf("--contexts");
const K = ki >= 0 ? Number(args[ki + 1]) : 40;
const wasm = resolve(args.filter((a, i) => !a.startsWith("--") && (ki < 0 || i !== ki + 1))[0] || join(HERE, "build", "sim", "render.wasm"));
if (!existsSync(wasm)) {
    console.error(`test_contexts: no ${wasm}\n  python3 tools/websim/mkwebsim.py --no-build tools/websim/build/sim`);
    process.exit(2);
}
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
    ["stairs", join(DOCS, "stairs.lumi.json"), "160x96", (f) => `{"on":${f % 2}}`],   // changed areas that touch, but are neither equally wide nor one under the other
    ["living_room", join(LR, "living_room.lumi.json"), "480x320", (f) => JSON.stringify({ ...lrState, lamp1: f % 2, blind_w: (f * 9) % 100 })],
];
const widgets = Array.from({ length: K }, (_, i) => {
    const [kind, path, size, state] = KINDS[i % KINDS.length];
    const [w, h] = size.split("x").map(Number);
    return { kind, size, w, h, state, doc: enc.encode(readFileSync(path, "utf8").replace(/"id": "(\w+)"/, `"id": "$1_${i}"`)) };
});

function frame(inst, wd, f, touch, resume = f > 0) {
    const a = ["--size", wd.size, "--dpi", "96", "--shape", "rect", "--nav", "gesture", "--scale", "1", "--partial",
        "--seed", "1", "--no-tree", "--fb", "--doc", "/doc.lumi.json", "--tick", resume ? "33" : "1000", "--state", wd.state(f)];
    if (resume) a.push("--resume", "--same-doc");
    if (resume && touch) a.push("--touch", touch);
    if (!resume) inst.files.set("doc.lumi.json", wd.doc);
    inst.files.set("cmd", enc.encode(a.join("\0")));
    const out = inst.call();
    if (out.code) throw new Error(`${wd.kind} frame ${f}: ${out.stderr.trim().split("\n").pop()}`);
    const { memory, lumilang_fb, lumilang_fb_areas, lumilang_fb_area_count } = inst.exports, at = lumilang_fb_areas();
    return { fb: new Uint8Array(memory.buffer, lumilang_fb(), wd.w * wd.h * 4), areas: [...new Int32Array(memory.buffer, at, 4 * lumilang_fb_area_count())],
        events: out.stdout.split("\n").filter((line) => line.startsWith("@@FEV")).join("\n") };
}

/* What a canvas holds after this frame: each area it handed over laid over the last picture; and how many pixels that was. */
function paint(wd, { fb, areas }) {
    let pixels = 0;
    wd.pic ??= new Uint8Array(wd.w * wd.h * 4);
    for (let i = 0; i < areas.length; i += 4) {
        const [x, y, dw, dh] = areas.slice(i, i + 4);
        for (let r = y; r < y + dh; r++) wd.pic.set(fb.subarray((r * wd.w + x) * 4, (r * wd.w + x + dw) * 4), (r * wd.w + x) * 4);
        pixels += dw * dh;
    }
    return pixels;
}

const shared = await resident(mod, { env });
const contexts = Contexts.of(mod, shared);
if (!contexts) {
    console.error("test_contexts: this render.wasm has no contexts");
    process.exit(1);
}

const failures = [];
let compared = 0, handed = 0, events = 0, stairs = 0;
function check(i, f, { touch = null, resume = f > 0, what = "" } = {}) {
    const wd = widgets[i], name = `${wd.kind} #${i} ${wd.size} frame ${f}${what && ` ${what}`}${touch ? ` touch ${touch}` : ""}`;
    wd.id ??= contexts.open();
    contexts.select(wd.id);
    if (what === "redraw") { contexts.redraw(); wd.pic.fill(7); }
    const got = frame(shared, wd, f, touch, resume), pixels = paint(wd, got);
    const want = frame(wd.own, wd, f, touch, resume);
    compared++;
    handed += pixels;
    if (Buffer.compare(Buffer.from(wd.pic), Buffer.from(want.fb))) failures.push(name);
    if (got.events !== want.events) failures.push(`${name}: reports ${got.events || "nothing"}, alone ${want.events || "nothing"}`);
    events += want.events ? 1 : 0;
    const { areas } = want;
    for (let at = 4; at < areas.length; at += 4) if (areas[at + 1] === areas[at - 3] + areas[at - 1] && (areas[at] !== areas[at - 4] || areas[at + 2] !== areas[at - 2])) stairs++;
    const alone = want.areas.reduce((sum, _, at) => sum + (at % 4 ? 0 : want.areas[at + 2] * want.areas[at + 3]), 0);
    if (what !== "redraw" && pixels > alone) failures.push(`${name}: hands over ${pixels} pixels, alone ${alone}`);
}

for (const wd of widgets) {
    wd.own = await resident(mod, { env });
    wd.own.exports.lumilang_fb_areas();
}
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
        check(i, f, { touch });
    }
}

// Back in view after its canvas gave up its pixels: one frame draws it whole, and it goes on from where it was.
for (let i = 0; i < K; i++) check(i, FRAMES + 1, { what: "redraw" });
for (let i = 0; i < K; i++) check(i, FRAMES + 2);

// Sizes that change, larger and smaller than every one before, and contexts that are freed and opened again for another document.
const SIZES = ["480x480", "96x64", "320x240", "800x480", "160x96"];
for (let round = 0; round < SIZES.length; round++) {
    const changed = widgets.map((_, i) => i).filter((i) => i % SIZES.length === round);
    for (const i of changed) if (i % 2) { contexts.free(widgets[i].id); widgets[i].id = null; }
    for (const i of changed.reverse()) {
        const wd = widgets[i];
        [wd.size, wd.pic] = [SIZES[round], null];
        [wd.w, wd.h] = wd.size.split("x").map(Number);
        check(i, 0, { resume: false });
    }
    for (let f = 1; f <= 6; f++) for (let i = 0; i < K; i++) check(i, f, { touch: f < 3 ? `${widgets[i].w >> 1},${widgets[i].h >> 1},${f % 2}` : null });
}
if (contexts.next - 1 !== K) failures.push(`${contexts.next - 1} contexts for ${K} documents: a freed one was not opened again`);
if (!stairs) failures.push("no frame changed two areas that touch and differ in place or width: the stairs do not test how areas are joined");
if (!events) failures.push("no press was reported at all: the presses miss every control");

const ownBytes = widgets.reduce((n, wd) => n + wd.own.exports.memory.buffer.byteLength, 0) / K;
const perContext = (afterAll - afterOne) / (K - 1);
console.log(`test_contexts: ${K} contexts of ${KINDS.length} documents, ${compared} frames and ${events} reports, ${(handed / compared).toFixed(0)} pixels handed over a frame, ${failures.length} differ from an instance of their own`);
console.log(`  first context ${Math.round((afterOne - before) / 1024)} KB, each further one ${Math.round(perContext / 1024)} KB of wasm memory + ${contexts.bytes} B of statics; an instance of its own ${Math.round(ownBytes / 1024)} KB`);
for (const f of failures.slice(0, 10)) console.error(`  differs: ${f}`);
// The bound is the point of the exercise (WEB-23): a context is a fraction of an instance.
const BOUND = 64 * 1024;
if (perContext > BOUND) console.error(`  a context costs ${Math.round(perContext / 1024)} KB, over the ${BOUND / 1024} KB this holds it to`);
process.exit(failures.length || perContext > BOUND ? 1 : 0);
