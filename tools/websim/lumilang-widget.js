/* <lumilang-widget>: a LumiLang document as an element. Every widget on a page draws through ONE render.wasm instance.
 *
 *   <script type="module" src=".../lumilang-widget.js"></script>
 *   <lumilang-widget src="lamp.lumi.json" state='{"on":1}' style="width:120px;height:48px"></lumilang-widget>
 *   el.state = {on: 0};  el.hass = hass;   // entities='{"on":"light.kitchen"}' maps hass states into the state
 *   el.addEventListener("lumilang-action", (e) => e.detail.verb);
 *
 * Each widget is a context of that instance (host_render.c lumilang_ctx_select, render.ctx.json): its own live tree
 * and clock, so a state change eases and a press is a press. A module without render.ctx.json is shared in turn
 * instead, every frame a cold boot. A widget out of view keeps its context and gives up its pixels.
 * research/lumilang-widget-scale.md has the numbers. @req WEB-23
 */
import { resident, timeGlobals } from "./wasi.js";

const enc = new TextEncoder();
const BUDGET_MS = 12;      // frames drawn per animation frame; the rest wait for the next one
const MAX_STEP_MS = 1000;  // a widget's clock moves by at most this per frame, however long it sat still

function tagged(stdout, tag) {
    const out = [];
    for (const line of String(stdout).split("\n")) {
        if (!line.startsWith(`@@${tag} `)) continue;
        try { out.push(JSON.parse(line.slice(tag.length + 3))); } catch { /* a verb the renderer did not escape */ }
    }
    return out;
}

/** One per (module, theme) per page. */
export class LumiLangRuntime {
    static #all = new Map();

    static get(url, env) {
        const key = `${url}\n${env.join("\n")}`;
        if (!LumiLangRuntime.#all.has(key)) LumiLangRuntime.#all.set(key, new LumiLangRuntime(url, env, key));
        return LumiLangRuntime.#all.get(key);
    }

    constructor(url, env, key) {
        this.env = env;
        this.key = key;
        this.module = WebAssembly.compileStreaming(fetch(url))
            .catch(async () => WebAssembly.compile(await (await fetch(url)).arrayBuffer()));
        this.table = fetch(url.replace(/\.wasm$/, ".ctx.json")).then((r) => (r.ok ? r.json() : null)).catch(() => null);
        this.inst = null;
        this.queue = new Set();
        this.scheduled = false;
        this.frames = 0;
    }

    async start() {
        if (this.inst && !this.inst.dead) return;
        this.inst = await resident(await this.module, { env: this.env });
        const t = await this.table;
        this.blocks = t?.blocks?.length && this.inst.exports.lumilang_ctx_select ? t.blocks : null;
        this.size = this.blocks ? this.blocks.reduce((n, [, len]) => n + len, 0) : 0;
        this.pristine = this.blocks ? this.#statics(new Uint8Array(this.size), true) : null;
        this.cur = 0;
        this.saved = new Map();   // context -> its statics while another is current
        this.free = [];
        this.next = 1;            // context 0 is the instance's own, never a widget's
        this.live = null;         // without contexts: the widget whose tree the instance holds
        for (const w of LumiLangWidget.all) if (w.owner === this) w.ctx = null;
    }

    /* Copy the swapped statics out of (save) or into the module's memory. */
    #statics(buf, save) {
        const mem = new Uint8Array(this.inst.exports.memory.buffer);
        let o = 0;
        for (const [a, n] of this.blocks) {
            if (save) buf.set(mem.subarray(a, a + n), o); else mem.set(buf.subarray(o, o + n), a);
            o += n;
        }
        return buf;
    }

    #select(id) {
        if (id === this.cur) return;
        let held = this.saved.get(this.cur);
        if (!held) this.saved.set(this.cur, held = new Uint8Array(this.size));
        this.#statics(held, true);
        this.#statics(this.saved.get(id) ?? this.pristine, false);
        this.inst.exports.lumilang_ctx_select(id);
        this.cur = id;
    }

    attach(w) {
        if (!this.blocks || w.ctx != null) return;
        w.owner = this;
        w.ctx = this.free.pop() ?? this.next++;
        w.booted = false;
    }

    /** A widget gone: its context is the next new widget's, which boots its own document into it. */
    detach(w) {
        if (w.ctx == null || !this.inst) return;
        this.free.push(w.ctx);
        w.ctx = null;
    }

    request(w) {
        this.queue.add(w);
        if (this.scheduled) return;
        this.scheduled = true;
        requestAnimationFrame(() => this.flush());
    }

    async flush() {
        try {
            await this.start();
        } catch (e) {   // no module (network, an old browser): every waiting widget says why
            this.scheduled = false;
            for (const w of this.queue) w.fail(String(e.message || e));
            this.queue.clear();
            LumiLangRuntime.#all.delete(this.key);   // the next widget to ask fetches again
            return;
        }
        this.scheduled = false;
        const t0 = performance.now(), again = [];
        for (const w of this.queue) {
            if (performance.now() - t0 > BUDGET_MS) break;
            this.queue.delete(w);
            if (w.isConnected && w.shown && w.doc && this.draw(w)) again.push(w);
        }
        for (const w of again) this.queue.add(w);   // still moving: it draws again next frame
        if (this.queue.size) this.request(this.queue.values().next().value);
    }

    /** One frame of `w`; true when it drew something, so the next frame may too. */
    draw(w, touch = null) {
        const inst = this.inst;
        this.attach(w);
        if (this.blocks) this.#select(w.ctx);
        const now = performance.now(), size = `${w.pw}x${w.ph}`;
        const resume = (this.blocks ? w.booted : this.live === w) && w.drawnSize === size && w.drawnDoc === w.doc;
        const args = ["--size", size, "--dpi", String(w.dpi), "--shape", "rect", "--nav", "gesture",
            "--scale", "1", "--partial", "--seed", "1", "--no-tree", "--fb", "--doc", "/doc.lumi.json",
            "--tick", String(resume ? Math.min(MAX_STEP_MS, Math.max(1, Math.round(now - w.at))) : w.tick)];
        if (w.stateText) args.push("--state", w.stateText);
        if (resume) {
            args.push("--resume", "--same-doc");
            if (touch) args.push("--touch", `${Math.round(touch.x)},${Math.round(touch.y)},${touch.down ? 1 : 0}`);
        } else {
            inst.files.set("doc.lumi.json", w.doc);
            args.push("--globals", JSON.stringify(timeGlobals()));   // the page's clock at boot, as a panel's own (UI-89)
        }
        inst.files.set("cmd", enc.encode(args.join("\0")));
        let out;
        try {
            out = inst.call();
        } catch (e) {
            this.inst = null;   // a trap leaves the memory mid-frame: every widget boots again in a new one
            for (const o of LumiLangWidget.all) o.drawnSize = "";
            w.fail(String(e.message || e));
            return false;
        }
        this.frames++;
        w.at = now;
        w.booted = out.code === 0;
        w.drawnSize = size;
        w.drawnDoc = w.doc;
        this.live = inst.dead ? null : w;
        if (inst.dead) this.inst = null;
        for (const e of tagged(out.stdout, "FEV")) if (e.verb && !e.verb.startsWith("sys.")) w.emit(e);
        if (out.code !== 0) { w.fail(out.stderr.trim().split("\n").pop() || `exit ${out.code}`); return false; }
        const { memory, lumilang_fb, lumilang_fb_dirty } = inst.exports;
        const [x, y, dw, dh] = new Int32Array(memory.buffer, lumilang_fb_dirty(), 4);
        if (!dw) return false;
        w.paint(new ImageData(new Uint8ClampedArray(memory.buffer, lumilang_fb(), w.pw * w.ph * 4), w.pw, w.ph), x, y, dw, dh);
        return !!this.blocks;   // a context keeps its clock, so a frame that moved may move again
    }

    async touch(w, x, y, down) {
        await this.start();
        if (!(this.blocks ? w.booted : this.live === w)) this.draw(w);   // boot w, then press it
        this.draw(w, { x, y, down });
        this.request(w);
    }
}

const DEFAULT_WASM = new URL("render.wasm", import.meta.url).href;

/* A hass state as a number a document's `$`/expr reads: on/open/home/playing/unlocked are 1, a reading itself. */
function hassValue(s) {
    if (!s) return null;
    const n = Number(s.state);
    if (s.state !== "" && Number.isFinite(n)) return n;
    return ["on", "open", "home", "playing", "unlocked"].includes(s.state) ? 1 : 0;
}

export class LumiLangWidget extends HTMLElement {
    static observedAttributes = ["src", "state", "theme", "tick", "dpi", "width", "height"];
    static all = new Set();
    static #io = typeof IntersectionObserver === "function"
        ? new IntersectionObserver((es) => { for (const e of es) e.target.#view(e.isIntersecting); }, { rootMargin: "200px" })
        : null;

    constructor() {
        super();
        this.attachShadow({ mode: "open" }).innerHTML =
            "<style>:host{display:inline-block;position:relative;contain:strict;width:120px;height:48px}" +
            "canvas{width:100%;height:100%;display:block;touch-action:none}</style><canvas></canvas>";
        this.canvas = this.shadowRoot.querySelector("canvas");
        this.doc = null;
        this.stateText = null;
        this.shown = !LumiLangWidget.#io;
        this.ctx = null;
        this.at = 0;
        this.drawnSize = "";
        const touch = (down) => (e) => {
            if (e.type === "pointermove" && !e.buttons) return;
            if (e.type === "pointerdown") this.canvas.setPointerCapture(e.pointerId);
            const r = this.canvas.getBoundingClientRect();
            this.#rt().touch(this, (e.clientX - r.left) * this.pw / r.width, (e.clientY - r.top) * this.ph / r.height, down);
        };
        this.canvas.addEventListener("pointerdown", touch(true));
        this.canvas.addEventListener("pointermove", touch(true));
        this.canvas.addEventListener("pointerup", touch(false));
    }

    get tick() { return Number(this.getAttribute("tick") || 1000); }
    get dpi() { return Number(this.getAttribute("dpi") || 96); }

    #rt() {
        return LumiLangRuntime.get(this.getAttribute("wasm") || DEFAULT_WASM, [`LUMILANG_THEME=${this.getAttribute("theme") || "hearth-dark"}`]);
    }

    connectedCallback() {
        LumiLangWidget.all.add(this);
        LumiLangWidget.#io?.observe(this);
        this.#want();
    }

    disconnectedCallback() {
        LumiLangWidget.all.delete(this);
        LumiLangWidget.#io?.unobserve(this);
        this.owner?.detach(this);
        this.#view(false);
    }

    async attributeChangedCallback(name, old, value) {
        if (old === value) return;
        if (name === "src") {
            try {
                const r = await fetch(new URL(value, document.baseURI));
                if (!r.ok) throw new Error(`${value}: HTTP ${r.status}`);
                this.document = await r.text();
            } catch (e) { this.fail(String(e.message || e)); }
        } else if (name === "state") {
            this.state = value;
        } else if (name === "theme") {
            this.owner?.detach(this);   // another theme is another runtime
            this.drawnSize = "";
            this.#want();
        } else {
            this.#want();
        }
    }

    /** The document: text, bytes or an object. */
    set document(d) {
        this.doc = d instanceof Uint8Array ? d : enc.encode(typeof d === "string" ? d : JSON.stringify(d));
        this.#want();
    }

    set state(s) {
        const text = s == null ? null : typeof s === "string" ? s.trim() : JSON.stringify(s);
        if (text === this.stateText) return;
        this.stateText = text;
        this.#want();
    }

    get state() { return this.stateText ? JSON.parse(this.stateText) : null; }

    /** Home Assistant's hass object: the `entities` attribute maps state keys to entity ids. */
    set hass(hass) {
        let map;
        try { map = JSON.parse(this.getAttribute("entities") || "{}"); } catch { return; }
        const st = { ...(this.state || {}) };
        for (const [k, id] of Object.entries(map)) st[k] = hassValue(hass?.states?.[id]);
        this.state = st;
    }

    /* In view it has a canvas the size of its box; out of view the canvas holds no pixels. */
    #view(on) {
        this.shown = on;
        if (!on) {
            this.canvas.width = this.canvas.height = 0;
            this.drawnSize = "";   // back in view it boots again: the pixels went
            return;
        }
        this.#want();
    }

    #want() {
        if (!this.isConnected || !this.doc || !this.shown) return;
        const r = this.getBoundingClientRect();
        this.pw = Math.max(32, Math.round(Number(this.getAttribute("width")) || r.width || 120));
        this.ph = Math.max(32, Math.round(Number(this.getAttribute("height")) || r.height || 48));
        if (this.canvas.width !== this.pw || this.canvas.height !== this.ph) {
            this.canvas.width = this.pw;
            this.canvas.height = this.ph;
            this.drawnSize = "";
        }
        this.#rt().request(this);
    }

    /* Only the rectangle that changed, as an ImageData of its own: putImageData's dirty-rectangle form costs
     * the page more memory per canvas than a whole put (research/lumilang-widget-scale.md). */
    paint(image, x, y, w, h) {
        this.canvas.getContext("2d", { alpha: false }).putImageData(image, 0, 0, x, y, w, h);
        this.dispatchEvent(new Event("lumilang-frame"));
    }

    emit(e) {
        const detail = { verb: e.verb, ...("value" in e ? { from: e.from, value: e.value } : {}) };
        this.dispatchEvent(new CustomEvent("lumilang-action", { detail, bubbles: true, composed: true }));
    }

    fail(why) {
        this.dispatchEvent(new CustomEvent("lumilang-error", { detail: why, bubbles: true, composed: true }));
    }
}

if (typeof customElements !== "undefined" && !customElements.get("lumilang-widget"))
    customElements.define("lumilang-widget", LumiLangWidget);
