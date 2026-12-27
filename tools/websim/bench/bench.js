/* N LumiLang widgets on one page, three ways (WEB-23):
 *   A  one resident render.wasm instance per widget (the HA card's and the docs pool's pattern)
 *   B  one instance for the page, every widget drawn by it in turn (lumilang-widget.js)
 *   C  a pool of K workers, one instance each, drawing into OffscreenCanvas
 * ?arch=A|B|C&n=100&k=4&anim=10[&only=button][&noctx][&nopaint]; results land in window.RESULT for run.mjs. */
import { resident } from "../wasi.js";
import "../lumilang-widget.js";

const q = new URLSearchParams(location.search);
const ARCH = q.get("arch") || "B", N = Number(q.get("n") || 10), K = Number(q.get("k") || 4);
const ANIM = Number(q.get("anim") || 10), FRAMES = 60;
const WASM = new URL("../render.wasm", import.meta.url).href;
const ENV = ["LUMILANG_THEME=hearth-dark"];
const enc = new TextEncoder();
const R = { arch: ARCH, n: N, ok: 0, failed: 0, error: null };
window.RESULT = null;

const KINDS = { button: [120, 48], tile: [160, 96], gauge: [120, 120], living_room: [480, 320] };
const SRC = {};
for (const k of Object.keys(KINDS)) SRC[k] = await (await fetch(`docs/${k}.lumi.json`)).text();
const LR_STATE = await (await fetch("docs/living_room.state.json")).text();

/* Widget i: one living_room, then buttons, tiles and gauges in turn, each its own document (its own label). */
function spec(i) {
    const kind = q.get("only") || (i === 0 ? "living_room" : ["button", "tile", "gauge"][i % 3]);
    const doc = kind === "living_room" ? SRC[kind] : SRC[kind].replace(/"id": "w_(\w+)"/, `"id": "w_$1_${i}"`)
        .replace("Kitchen", `Room ${i}`);
    const state = kind === "living_room" ? LR_STATE : kind === "button" ? `{"on":${i % 2}}`
        : kind === "tile" ? `{"t":${(18 + i % 7).toFixed(1)}}` : `{"v":${(i * 7) % 100}}`;
    const [w, h] = KINDS[kind];
    return { i, kind, doc, state, w, h };
}

function args(s, extra = []) {
    return ["--size", `${s.w}x${s.h}`, "--dpi", "96", "--shape", "rect", "--nav", "gesture", "--scale", "1",
        "--partial", "--seed", "1", "--no-tree", "--fb", "--doc", "/doc.lumi.json", "--tick", "1000",
        "--state", s.state, ...extra];
}

function canvasFor(s) {
    const c = document.createElement("canvas");
    c.width = s.w; c.height = s.h;
    c.style.cssText = `width:${s.w}px;height:${s.h}px;margin:2px`;
    document.getElementById("grid").append(c);
    return c;
}

function blit(inst, s, ctx) {
    const { memory, lumilang_fb } = inst.exports;
    ctx.putImageData(new ImageData(new Uint8ClampedArray(memory.buffer, lumilang_fb(), s.w * s.h * 4), s.w, s.h), 0, 0);
}

const specs = Array.from({ length: N }, (_, i) => spec(i));
const firstPaint = [];
const t0 = performance.now();
const module_ = await WebAssembly.compileStreaming(fetch(WASM));
R.compile_ms = performance.now() - t0;
let animate;

try {
    if (ARCH === "A") {
        const insts = [];
        let inst_ms = 0;
        for (const s of specs) {
            const ctx = canvasFor(s).getContext("2d");
            let inst;
            try {
                const ti = performance.now();
                inst = await resident(module_, { env: ENV });
                inst_ms += performance.now() - ti;
            } catch (e) { R.failed++; R.error ??= `widget ${s.i}: ${e.message}`; continue; }
            inst.files.set("doc.lumi.json", enc.encode(s.doc));
            inst.files.set("cmd", enc.encode(args(s).join("\0")));
            const out = inst.call();
            if (out.code) { R.failed++; R.error ??= out.stderr.slice(-200); continue; }
            blit(inst, s, ctx);
            insts.push([inst, s, ctx]);
            firstPaint.push(performance.now() - t0);
            R.ok++;
        }
        R.instantiate_ms = inst_ms;
        R.wasm_bytes = insts.reduce((n, [i]) => n + i.exports.memory.buffer.byteLength, 0);
        window.KEEP = insts;
        animate = (f) => {
            for (const [inst, s, ctx] of insts.filter(([, s]) => s.kind === "gauge").slice(0, ANIM)) {
                // --tick under --resume is the time since the last call
                const a = args({ ...s, state: `{"v":${(f * 3) % 100}}` }, ["--resume", "--same-doc"]);
                a[a.indexOf("--tick") + 1] = "33";
                inst.files.set("cmd", enc.encode(a.join("\0")));
                inst.call();
                blit(inst, s, ctx);
            }
        };
    } else if (ARCH === "B") {
        // B: one instance, a context per widget (B1 with &noctx: a module without contexts, so shared in turn, cold)
        const url = q.has("noctx") ? new URL("../render-noctx.wasm", import.meta.url).href : WASM;
        const painted = new Set();
        let lastFrame = performance.now();
        const els = specs.map((s) => {
            const el = document.createElement("lumilang-widget");
            el.setAttribute("width", s.w); el.setAttribute("height", s.h);
            el.setAttribute("wasm", url);
            el.style.cssText = `width:${s.w}px;height:${s.h}px;margin:2px`;
            if (q.has("nopaint")) el.paint = function () { this.dispatchEvent(new Event("lumilang-frame")); };
            el.addEventListener("lumilang-frame", () => {
                lastFrame = performance.now();
                if (!painted.has(s.i)) { painted.add(s.i); firstPaint[s.i] = performance.now() - t0; R.ok++; }
            });
            el.addEventListener("lumilang-error", (e) => { R.failed++; R.error ??= `widget ${s.i}: ${e.detail}`; }, { once: true });
            el.document = s.doc;
            el.state = s.state;
            document.getElementById("grid").append(el);
            return el;
        });
        const idle = () => new Promise((res) => { const p = () => (performance.now() - lastFrame > 300 ? res() : setTimeout(p, 50)); setTimeout(p, 100); });
        await idle();
        // every widget comes into view once: the page is scrolled to the bottom, a viewport at a time
        for (let y = innerHeight; y < document.body.scrollHeight; y += innerHeight) { scrollTo(0, y); await idle(); }
        R.visible_paint_ms = firstPaint.filter((x) => x != null).sort((a, b) => a - b)[0];
        scrollTo(0, 0);
        await idle();
        const { LumiLangRuntime } = await import("../lumilang-widget.js");
        const rt = LumiLangRuntime.get(url, ENV);
        R.wasm_bytes = rt.inst?.exports.memory.buffer.byteLength ?? 0;
        R.contexts = rt.contexts ? rt.contexts.next - 1 : 0;
        const gauges = els.filter((_, i) => specs[i].kind === "gauge").slice(0, ANIM);
        // one resumed frame per gauge, as A draws them: the runtime's own queue is not timed here
        animate = (f) => { for (const g of gauges) { g.state = `{"v":${(f * 3) % 100}}`; rt.queue.delete(g); rt.draw(g); } };
        window.RT_FRAMES = () => rt.frames;
    } else if (ARCH === "C") {
        const workers = Array.from({ length: K }, () => new Worker(new URL("worker.js", import.meta.url), { type: "module" }));
        const pending = new Map();
        let seq = 0;
        const ask = (w, msg, transfer = []) => new Promise((res) => { const id = ++seq; pending.set(id, res); w.postMessage({ ...msg, id }, transfer); });
        for (const w of workers) w.onmessage = (e) => { pending.get(e.data.id)(e.data); pending.delete(e.data.id); };
        await Promise.all(workers.map((w) => ask(w, { op: "init", module: module_, env: ENV })));
        await Promise.all(specs.map((s) => {
            const off = canvasFor(s).transferControlToOffscreen();
            return ask(workers[s.i % K], { op: "add", s, args: args(s), canvas: off }, [off]).then((r) => {
                if (r.ok) { R.ok++; firstPaint[s.i] = performance.now() - t0; } else { R.failed++; R.error ??= r.error; }
            });
        }));
        const mems = await Promise.all(workers.map((w) => ask(w, { op: "mem" })));
        R.wasm_bytes = mems.reduce((n, m) => n + m.bytes, 0);
        const gauges = specs.filter((s) => s.kind === "gauge").slice(0, ANIM);
        animate = (f) => Promise.all(gauges.map((s) => ask(workers[s.i % K],
            { op: "draw", i: s.i, args: args({ ...s, state: `{"v":${(f * 3) % 100}}` }) })));
    }
} catch (e) {
    R.error ??= String(e.stack || e);
}

R.all_painted_ms = performance.now() - t0;
const fp = firstPaint.filter((x) => x != null).sort((a, b) => a - b);
R.first_paint_avg_ms = fp.length ? (fp[fp.length - 1] - fp[0]) / Math.max(1, fp.length - 1) : null;
R.first_paint_last_ms = fp.length ? Math.max(...fp) : null;
if (animate && R.ok) {
    const times = [], f0 = window.RT_FRAMES?.();
    for (let f = 0; f < FRAMES; f++) {
        const ta = performance.now();
        await animate(f);
        times.push(performance.now() - ta);
        await new Promise((r) => requestAnimationFrame(r));
    }
    times.sort((a, b) => a - b);
    if (f0 != null) R.anim_draws_per_frame = (window.RT_FRAMES() - f0) / FRAMES;
    R.anim_frame_ms_p50 = times[FRAMES >> 1];
    R.anim_frame_ms_p95 = times[Math.floor(FRAMES * 0.95)];
}
if (performance.measureUserAgentSpecificMemory) {
    try { R.uasm = (await performance.measureUserAgentSpecificMemory()).bytes; } catch (e) { R.uasm_error = e.message; }
}
window.RESULT = R;
