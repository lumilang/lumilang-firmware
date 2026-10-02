/* Architecture C: one render.wasm instance per worker, drawing its share of the widgets into OffscreenCanvas. */
import { resident } from "../wasi.js";

const enc = new TextEncoder();
let inst;
const widgets = new Map();

function draw(w, args) {
    inst.files.set("doc.lumi.json", w.doc);
    inst.files.set("cmd", enc.encode(args.join("\0")));
    const out = inst.call();
    if (out.code) return out.stderr.slice(-200) || `exit ${out.code}`;
    const { memory, lumilang_fb } = inst.exports;
    w.ctx.putImageData(new ImageData(new Uint8ClampedArray(memory.buffer, lumilang_fb(), w.s.w * w.s.h * 4), w.s.w, w.s.h), 0, 0);
    return null;
}

onmessage = async ({ data: m }) => {
    let r = {};
    try {
        if (m.op === "init") inst = await resident(m.module, { env: m.env });
        else if (m.op === "add") {
            const w = { s: m.s, doc: enc.encode(m.s.doc), ctx: m.canvas.getContext("2d") };
            widgets.set(m.s.i, w);
            const err = draw(w, m.args);
            r = err ? { ok: false, error: err } : { ok: true };
        } else if (m.op === "draw") draw(widgets.get(m.i), m.args);
        else if (m.op === "mem") r = { bytes: inst.exports.memory.buffer.byteLength };
    } catch (e) { r = { ok: false, error: String(e.message || e) }; }
    postMessage({ ...r, id: m.id });
};
