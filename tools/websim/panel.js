/* render.wasm as a panel: topics and payloads are mqtt_link.c's and lumilang_remote.c's. @req WEB-17
 * transport: connect({id, will, onConnect(), onMessage(dn/ leaf, text)}), publish(up/ leaf, text, {qos, retain}), close() */
import { resident, iconsOf, timeGlobals } from "./wasi.js";

const LUMILANG_CAPS = ["drag","drag_zones","fill_pattern","fill_ramp","image","inline_values","mdi","python","scene3d","setup_bsense","setup_chg","setup_colink","setup_light","setup_out","setup_part","setup_wake","shadow","swipe_set","text_input","theme","tint_state","while"];  // tools/lumilangcaps.py write

/* mqtt_link.c's MQTT_LINK_WILL, registered the way a board registers it. @req DEV-18 */
export const WILL = { leaf: "status", payload: "offline", qos: 1, retain: true };
const RETAINED = { qos: 1, retain: true };
const REPORT = { qos: 0, retain: true };
const LIVE = { qos: 0, retain: false };
const enc = new TextEncoder();
/* lumilang_remote.c's SOURCE_LEAF, SOURCES_MAX, SOURCE_BYTES_MAX and source_name_ok(). @req PLG-151 */
const SOURCE_LEAF = "lumilang/state/", SOURCES_MAX = 8, SOURCE_BYTES_MAX = 2048, SOURCE_NAME = /^(?!g$)[a-z][a-z0-9_]{0,15}$/;

/* A panel the size of the window, in CSS pixels, which are 96 to the inch. */
export function viewport(win = globalThis) {
    return { w: Math.floor(win.innerWidth), h: Math.floor(win.innerHeight), dpi: 96, shape: "rect" };
}

/* The renderer's --color for a board's `display.color` (DEV-18's announce, lumilang-ha's board table):
 * RGB565 unless it names an e-paper class; mono and bwr are the e-paper board's own frame (UI-96, UI-97). @req WEB-17 */
export function colourFormat(color) {
    return { mono: "epd", bwr: "epd", i1: "i1", grey: "l8", l8: "l8" }[color] ?? "rgb565";
}
/* ctrl_channel.c's color_name(): what a board drawing that format announces. */
const COLOR_NAME = { rgb565: "rgb565", epd: "mono", i1: "mono", l8: "other" };

function tagged(stdout, tag) {
    const out = [];
    for (const line of String(stdout).split("\n")) {
        if (!line.startsWith(`@@${tag} `)) continue;
        try { out.push(JSON.parse(line.slice(tag.length + 3))); } catch { /* a verb the renderer did not escape */ }
    }
    return out;
}

/* `onOutput(stdout)`: each renderer call's console text, for an embedder. @req WEB-22
 * `fetcher`: asked for the icons a document's `icons.provider` serves (wasi.js); the page's fetch when left out.
 * `clock`: the time g.time.* is fed from, the browser's own when left out. */
export async function startPanel({ module, transport, id, fw = "", display = viewport(), env = [], onOutput = null, fetcher,
    clock = () => new Date() }) {
    const { w, h, dpi, shape } = display;
    const format = colourFormat(display.color);
    const announce = JSON.stringify({ v: 1, id, account: id, model: "wasm32", fw, lumilang: 1, remote: true,
        brightness: false, display: { w, h, dpi, shape, touch: true, color: COLOR_NAME[format] },
        caps: LUMILANG_CAPS, virtual: true });
    const touches = [];
    let held = false;
    let inst = null, doc = null, shown = null, docId = "", state = null, cold = true;
    /* dn/lumilang/theme's text: the one the renderer took, and one it has not seen yet ("null" clears). @req UI-61 */
    let theme = null, nextTheme = null;
    /* panel_globals.c's g.time.*, in dn/config/time's zone: what the instance holds, sent only when it moves. @req UI-89 */
    let zone = "", timeSent = "";
    /* Each document's provider's icon store, and whether an icon arrived after the tree on the glass was built. @req UI-85 */
    const iconsFor = new WeakMap();
    let stale = false;
    const sources = new Map();   // name -> its values as state keys, `<name>.<key>`. @req PLG-151
    const say = (leaf, body, how = LIVE) => transport.publish(leaf, JSON.stringify(body), how);

    /* JSON that `ok` accepts, or undefined after the refusal glass reports. */
    function parsed(what, text, ok = () => true) {
        let v;
        try { v = text ? JSON.parse(text) : null; } catch { v = undefined; }
        if (v === null || (v !== undefined && ok(v))) return v;
        say("lumilang/report", { t: "refused", what, why: "parse", bytes: enc.encode(text).length }, REPORT);
        return undefined;
    }

    /* lumilang_remote.c: a top-level merge whose null removes. */
    function patchState(text) {
        const v = parsed("patch", text, (x) => typeof x === "object" && !Array.isArray(x));
        if (!v) return;
        state = { ...state };
        for (const [k, x] of Object.entries(v)) {
            if (x === null) delete state[k];
            else state[k] = x;
        }
    }

    /* on_source(): a sender's values replace its own and nobody else's; "" removes them. */
    function sourceState(name, text) {
        const what = `state/${name}`, bytes = enc.encode(text).length;
        const why = !SOURCE_NAME.test(name) ? "name" : bytes > SOURCE_BYTES_MAX ? "too_large"
            : text && !sources.has(name) && sources.size === SOURCES_MAX ? "too_many" : "";
        if (why) return say("lumilang/report", { t: "refused", what, why, bytes }, REPORT);
        const values = parsed(what, text, (x) => typeof x === "object" && !Array.isArray(x));
        if (values) sources.set(name, Object.fromEntries(Object.entries(values).map(([key, value]) => [`${name}.${key}`, value])));
        else if (values === null) sources.delete(name);
    }

    /* lumilang_remote.c: doc and state replace, and "" is a cleared retain. */
    function onMessage(leaf, text) {
        if (leaf === "lumilang/patch") return patchState(text);
        if (leaf.startsWith(SOURCE_LEAF)) return sourceState(leaf.slice(SOURCE_LEAF.length), text);
        if (leaf === "lumilang/doc") {
            doc = text ? enc.encode(text) : null;   // into the live tree, as a board takes it: scroll survives (HA-2)
            const icons = text && iconsOf(text, fetcher);
            if (icons) iconsFor.set(doc, icons);
        } else if (leaf === "lumilang/state") {
            const v = parsed("state", text);
            if (v === undefined) return;
            state = v;
            if (v === null) cold = true;
        } else if (leaf === "lumilang/theme") {
            const v = parsed("theme", text);
            if (v === undefined) return;
            nextTheme = v === null ? "null" : text;
        } else if (leaf === "config/time") {
            setZone(text);
        }
    }

    /* panel_time.c's dn/config/time: its `tz`, an IANA name; one that does not parse leaves the zone as it was. */
    function setZone(text) {
        let tz = "";
        try { tz = JSON.parse(text)?.tz; } catch { return; }
        zone = typeof tz === "string" ? tz : "";
    }

    /* lumilang_remote.c's apply_theme(): what the renderer did goes up retained; one it exits on is refused, not kept for the next boot. */
    function themed(out) {
        const th = tagged(out.stdout, "THEME")[0];
        if (th) {
            theme = nextTheme === "null" ? null : nextTheme;
            say("lumilang/theme", th.report, REPORT);
        } else {
            say("lumilang/report", { t: "refused", what: "theme", why: "render", bytes: enc.encode(nextTheme).length }, REPORT);
        }
        nextTheme = null;
    }

    function report(out) {
        const f = tagged(out.stdout, "LUMILANG")[0];
        if (out.code === 0 && f?.ok) {
            shown = doc;
            docId = f.id ?? "";
            say("lumilang/report", { t: "built", id: docId, nodes: f.nodes, unknown_types: f.unknown_types,
                ignored_props: f.ignored_props, truncated: f.truncated, layers: f.layers }, REPORT);
            return;
        }
        say("lumilang/report", { t: "refused", what: "doc", why: "render", bytes: doc.length }, REPORT);
        doc = shown;   // glass keeps the last document; an instance that exited draws it again cold
        if (out.code === 0) inst.files.set("doc.lumi.json", doc);
        else cold = true;
    }

    /* main.c's on_emit and on_emit_value: a plugin sees no `sys.` verb, and one report is one emit (PLG-92). */
    function emits(stdout) {
        for (const e of tagged(stdout, "FEV")) {
            if (!e.verb || e.verb.startsWith("sys.")) continue;
            const valued = "value" in e ? { from: e.from, value: e.value } : {};
            say("lumilang/emit", { doc: docId, v: e.verb, ...valued });
        }
    }

    function command(ms, fresh, isNew, icons) {
        const args = ["--size", `${w}x${h}`, "--dpi", String(dpi), "--shape", shape, "--nav", "gesture",
            "--scale", "1", "--partial", "--seed", "1", "--no-tree", "--fb", "--color", format, "--tick", String(Math.round(ms)),
            "--doc", "/doc.lumi.json", ...(icons?.args ?? [])];
        if (state || sources.size) args.push("--state", JSON.stringify(Object.assign({}, state, ...sources.values())));
        const sent = nextTheme ?? (fresh && theme);   // a new instance boots on the env theme
        if (sent) args.push("--theme-msg", sent);
        const time = JSON.stringify(timeGlobals(clock(), zone));
        if (fresh || time !== timeSent) args.push("--globals", time);   // the instance keeps the last it was given
        timeSent = time;
        if (!fresh) {
            args.push("--resume", ...(isNew ? [] : ["--same-doc"]));
            const t = touches.shift();
            if (t) args.push("--touch", `${Math.round(t.x)},${Math.round(t.y)},${t.down ? 1 : 0}`);
        }
        return args;
    }

    /* `ms`: the tick of a cold frame, else the time since the last one (host_render.c's --resume).
     * Null when nothing changed; else the panel as RGBA in the module's memory, valid until the next
     * call, and the area drawn since the last frame: `ctx.putImageData(f.image, 0, 0, ...f.dirty)`. @req HA-1 */
    async function frame(ms) {
        if (!doc) return null;
        if (!inst || inst.dead) {
            inst = await resident(module, { env });
            cold = true;
        }
        cold ||= stale;   // lumilang_load() keeps the tree of an unchanged document: an icon that arrived draws cold
        const fresh = cold, isNew = doc !== shown, icons = iconsFor.get(doc);
        if (fresh || isNew) inst.files.set("doc.lumi.json", doc);
        icons?.lend(inst.files);
        inst.files.set("cmd", enc.encode(command(ms, fresh, isNew, icons).join("\0")));
        stale = false;
        let out;
        try {
            out = inst.call();
        } catch (e) {
            inst = null;   // a trap leaves the instance's memory mid-frame
            throw e;
        }
        cold = false;
        icons?.want(out.stdout)?.then((any) => { stale ||= any; });
        onOutput?.(out.stdout);
        if (nextTheme) themed(out);
        if (isNew) report(out);   // a put-back document leaves the refusal standing
        emits(out.stdout);
        return out.code === 0 ? drawn() : null;
    }

    function drawn() {
        const { memory, lumilang_fb, lumilang_fb_dirty } = inst.exports;
        const [x, y, dw, dh] = new Int32Array(memory.buffer, lumilang_fb_dirty(), 4);
        if (!dw) return null;
        const rgba = new Uint8ClampedArray(memory.buffer, lumilang_fb(), w * h * 4);
        // The board packs its L8 frame at epd_frame.h's EPD_FRAME_MID, 128: a grey the document drew is ink or paper there too.
        if (format === "epd") for (let i = 0; i < rgba.length; i += 4) rgba[i] = rgba[i + 1] = rgba[i + 2] = rgba[i] >= 128 ? 255 : 0;
        const image = typeof ImageData === "function" ? new ImageData(rgba, w, h) : null;
        return { w, h, rgba, image, dirty: [x, y, dw, dh],
            /* Where there is no ImageData (node), and for an embedder that wants RGB: a per-pixel copy. */
            get rgb() { return Uint8Array.from({ length: w * h * 3 }, (_, i) => rgba[i + (i / 3 | 0)]); } };
    }

    await transport.connect({ id, will: WILL, onMessage, onConnect() {
        transport.publish("announce", announce, RETAINED);
        transport.publish(WILL.leaf, "online", RETAINED);
    } });

    return {
        frame,
        /* A dn/ message handed over directly, as the transport's onMessage: an editor with no broker. */
        receive: onMessage,
        /* The laid-out nodes of the frame just drawn, lumilang/TREEDUMP.md's @@W records. @req HA-1 */
        tree: () => (inst && !inst.dead && shown ? tagged(inst.call("lumilang_tree").stdout, "W") : []),
        /* One sample a frame; a move replaces a queued move, never a press or release, as panel_display.c reads the latest point. @req WEB-17 */
        touch(x, y, down) {
            const move = down && held;
            held = down;
            if (move && touches.at(-1)?.move) touches.pop();
            touches.push({ x, y, down, move });
        },
        /* A clean close cancels the will, so a deliberate stop says it itself (DEV-18). */
        close() {
            transport.publish(WILL.leaf, WILL.payload, RETAINED);
            transport.close();
        },
    };
}
