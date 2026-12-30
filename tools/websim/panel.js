/* render.wasm as a panel: topics and payloads are mqtt_link.c's and lumilang_remote.c's. @req WEB-17
 * transport: connect({id, will, onConnect(), onMessage(dn/ leaf, text)}), publish(up/ leaf, text, {qos, retain}), close() */
import { Contexts } from "./contexts.js";
import { resident, iconsOf, timeGlobals } from "./wasi.js";
import { picturesOf, wantsOf, putsOf } from "./pictures.js";

const LUMILANG_CAPS = ["drag","drag_zones","fill_pattern","fill_ramp","image","inline_values","mdi","python","scene3d","setup_bsense","setup_chg","setup_colink","setup_light","setup_out","setup_part","setup_tsck","setup_wake","shadow","swipe_set","text_input","theme","tint_state","while"];  // tools/lumilangcaps.py write

/* mqtt_link.c's MQTT_LINK_WILL, registered the way a board registers it. @req DEV-18 */
export const WILL = { leaf: "status", payload: "offline", qos: 1, retain: true };
const RETAINED = { qos: 1, retain: true };
const REPORT = { qos: 0, retain: true };
const LIVE = { qos: 0, retain: false };
const enc = new TextEncoder();
/* lumilang_remote.c's SOURCE_LEAF, SOURCES_MAX, SOURCE_BYTES_MAX and source_name_ok(). @req PLG-151 */
/* A live picture's age, lumilang_remote.c's `<key>.secondsSinceUpdate` (PLG-95). */
const SINCE_SUFFIX = ".secondsSinceUpdate", SINCE_NAMES = /[a-z0-9_./]+(?=\.secondsSinceUpdate(?![a-z0-9_]))/gi;
const SINCE_MAX = 8, SINCE_BOX = 16, LIVE_LINK = /[?&]stand=[1-9]/;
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

/* The instances that panels share, one per module and `like`, and the documents that ended one. @req WEB-23 */
const engines = new WeakMap(), faulty = new Set();

/* A panel's place in the shared instance: what resident() gives, drawing in a context of its own. Null: this module has none. */
async function placeIn(module, env, like) {
    if (!engines.has(module)) engines.set(module, new Map());
    const all = engines.get(module), key = [...like, ...env].join("\n");
    for (;;) {
        const coming = all.get(key) ?? resident(module, { env }).then((instance) => ({ instance, contexts: Contexts.of(module, instance) }));
        all.set(key, coming);
        const forget = () => { if (all.get(key) === coming) all.delete(key); };
        const { instance, contexts } = await coming.catch((error) => { forget(); throw error; });
        if (instance.dead) { forget(); continue; }
        if (!contexts) return null;
        const id = contexts.open();
        /* A trap leaves the memory in the middle of a frame: every panel in it starts again in another. */
        const here = (does) => {
            try {
                contexts.select(id);
                return does();
            } catch (error) {
                instance.dead = true;
                throw error;
            }
        };
        return {
            files: instance.files,
            exports: instance.exports,
            get dead() { return instance.dead; },
            call: (name) => here(() => instance.call(name)),
            redraw: () => here(() => contexts.redraw()),
            areas: () => contexts.areas(),
            leave() { contexts.free(id); },
            /* A panel's turn, from its call to the last use of its picture; what `after` is given waits for its end. */
            turn() {
                const within = instance.turn, waiting = instance.turn ??= [];
                return () => {
                    if (within) return;
                    instance.turn = null;
                    for (const does of waiting) does();
                };
            },
            after(does) { if (instance.turn) instance.turn.push(does); else does(); },
        };
    }
}

/* `onFrame(frame)`: each frame as it is drawn. The panels of a page that give it share one instance, so its picture is
 * only there until onFrame returns, and only in `frame.areas` (all of it where `frame.whole`). One whose document ends the
 * instance, or that a server themes, goes on in one of its own; the others start again from their newest document and
 * state. @req WEB-23
 * `onOutput(stdout)`: each renderer call's console text, for an embedder. @req WEB-22
 * `fetcher`: asked for the icons a document's `icons.provider` serves (wasi.js) and for the frames of its `image` links
 * (pictures.js); the page's fetch when left out. A fetcher passed is its page's own judge of what it reaches: the guard
 * against this machine and metadata addresses is the page's fetch's alone.
 * `onPictures(list)`: the state of the link images on the glass when it changes, [{slot, state: "ok"|"waiting"|"failed",
 * reason}], the reason of a failed one in words; `pictures()` is the same list now. @req WEB-133
 * `clock`: the time g.time.* is fed from, the browser's own when left out. */
export async function startPanel({ module, transport, id, fw = "", display = viewport(), env = [], onOutput = null, onFrame = null, fetcher,
    onPictures = null, clock = () => new Date() }) {
    const { w, h, dpi, shape } = display;
    const format = colourFormat(display.color);
    const announce = JSON.stringify({ v: 1, id, account: id, model: "wasm32", fw, lumilang: 1, remote: true,
        brightness: false, display: { w, h, dpi, shape, touch: true, color: COLOR_NAME[format] },
        caps: LUMILANG_CAPS, virtual: true });
    const touches = [];
    let held = false;
    let inst = null, drewIn = null, coming = null, doc = null, shown = null, docId = "", state = null, cold = true;
    const textOf = new WeakMap();   // a document's text by its bytes, what `faulty` knows it by
    let alone = !onFrame, whole = false, closed = false, pressed = false;
    /* dn/lumilang/theme's text: the one the renderer took, and one it has not seen yet ("null" clears). @req UI-61 */
    let theme = null, nextTheme = null;
    /* panel_globals.c's g.time.*, in dn/config/time's zone: what the instance holds, sent only when it moves. @req UI-89 */
    let zone = "", timeSent = "";
    /* Each document's provider's icon store, and whether an icon arrived after the tree on the glass was built. @req UI-85 */
    const iconsFor = new WeakMap();
    let stale = false;
    /* Each link image on the glass: the frames the shared store fetched, and which this panel's instance was handed. @req WEB-133 */
    const pics = picturesOf(fetcher), owner = {};
    let picturesSaid = "";
    const sayPictures = () => {
        const list = pics.status(owner), key = JSON.stringify(list);
        if (key === picturesSaid) return;
        picturesSaid = key;
        onPictures?.(list);
    };
    const unwatch = pics.watch(sayPictures);
    let since = [];   // the pictures whose age the document reads: {key, link, seen}

    /* The keys `text` reads the age of; one already followed keeps what it saw. */
    function sinceRead(text) {
        const found = text.includes(SINCE_SUFFIX) ? text.match(SINCE_NAMES) ?? [] : [];
        const keys = [...new Set(found.map((name) => name.replaceAll("/", "")).filter((name) => name && !name.startsWith(".")))];
        since = keys.slice(0, SINCE_MAX).map((key) => since.find((s) => s.key === key) ?? { key, link: "", seen: 0 });
    }

    /* The state with each age written over it, -1 before the first answer. */
    function withSince(values) {
        const now = pics.now();
        for (const s of since) {
            if (LIVE_LINK.test(values[s.key])) s.link = values[s.key];
            s.seen = Math.max(s.seen, pics.confirmed(s.link));
            values[s.key + SINCE_SUFFIX] = s.seen ? Math.max(0, Math.floor((now - s.seen) / 1000)) : -1;
        }
        return values;
    }

    /* What --state says, or "" when there is nothing to say. */
    const stateText = () => (state || sources.size || since.length ? JSON.stringify(withSince(Object.assign({}, state, ...sources.values()))) : "");

    /* A followed link that no node on the glass asks is asked small, so its age stays true. */
    const checks = (wants) => since.filter((s) => s.link && !wants.some((w) => w.src === s.link))
        .map((s, i) => ({ slot: -1 - i, src: s.link, w: SINCE_BOX, h: SINCE_BOX }));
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
            sinceRead(text);
            if (doc) textOf.set(doc, text);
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
    function themed(out, sent) {
        const th = tagged(out.stdout, "THEME")[0];
        if (th) {
            theme = sent === "null" ? null : sent;
            say("lumilang/theme", th.report, REPORT);
        } else {
            say("lumilang/report", { t: "refused", what: "theme", why: "render", bytes: enc.encode(sent).length }, REPORT);
        }
        if (nextTheme === sent) nextTheme = null;   // one that came by a callback during the call waits for the next frame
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
        if (out.code !== 0) cold = true;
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
        const values = stateText();
        if (values) args.push("--state", values);
        const sent = nextTheme ?? (fresh && theme);   // a new instance boots on the env theme
        if (sent) args.push("--theme-msg", sent);
        const time = JSON.stringify(timeGlobals(clock(), zone));
        if (fresh || time !== timeSent) args.push("--globals", time);   // the instance keeps the last it was given
        timeSent = time;
        if (!fresh) {
            args.push("--resume", ...(isNew ? [] : ["--same-doc"]));
            const t = touches.shift();
            if (t) args.push("--touch", `${Math.round(t.x)},${Math.round(t.y)},${t.down ? 1 : 0}`);
            if (t) pressed = t.down;
        }
        return args;
    }

    /* Whether there is something to draw and no live instance to draw it in. */
    function waits() {
        if (closed) leave();
        if (closed || !doc) return false;
        alone ||= !!nextTheme || faulty.has(textOf.get(doc));   // the instance has one theme
        if (alone && inst?.leave) leave();   // or enter() took this place before it was so
        return !inst || inst.dead;   // dead: another panel ended it
    }

    /* `ms`: the tick of a cold frame, else the time since the last one (host_render.c's --resume).
     * Null when nothing changed; else the panel as RGBA in the module's memory, valid until the next
     * call, and the area drawn since the last frame: `ctx.putImageData(f.image, 0, 0, ...f.dirty)`. @req HA-1 */
    async function frame(ms) {
        while (waits()) await (coming ??= enter().finally(() => { coming = null; }));   // a theme, a document or the end may come meanwhile
        if (closed || !doc) return null;
        const at = inst, over = at.turn?.();   // held here: a callback may close the panel
        try { return draw(at, ms); } finally { over?.(); }
    }

    function draw(at, ms) {
        cold ||= stale;   // lumilang_load() keeps the tree of an unchanged document: an icon that arrived draws cold
        const fresh = cold, isNew = doc !== shown, icons = iconsFor.get(doc);
        at.files.set("doc.lumi.json", doc);   // each time: another panel's may lie there
        icons?.lend(at.files);
        if (fresh || isNew) { owner.given = new Map(); owner.views = new Map(); owner.carry = new Map(); }   // another tree: its slots are other nodes
        const frames = pics.deliver(owner);
        for (const [name, bytes] of frames.files) at.files.set(name, bytes);
        at.files.set("cmd", enc.encode(command(ms, fresh, isNew, icons).concat(frames.args).join("\0")));
        stale = false;
        const sentTheme = nextTheme;
        let out;
        try {
            if (whole && !fresh) (at.redraw ?? at.exports.lumilang_ctx_redraw)?.();
            out = at.call();
        } catch (e) {
            inst = drewIn = null;   // a trap leaves the instance's memory mid-frame
            ended();
            throw e;
        }
        if (at.dead) ended();
        cold = false;
        drewIn = closed ? null : at;   // closed by a callback during the call: it holds no instance
        icons?.want(out.stdout)?.then((any) => { stale ||= any; });
        for (const [name] of frames.files) at.files.delete?.(name);   // held by the store, not by the instance
        if (!closed) {   // a closed panel names no picture
            for (const { slot, ok } of putsOf(out.stdout)) if (!ok) pics.refused(owner, slot);
            const wants = wantsOf(out.stdout);
            pics.seen(owner, wants.concat(checks(wants)));   // what the glass names now is fetched, what it no longer names is let go
            sayPictures();
        }
        onOutput?.(out.stdout);
        if (sentTheme) themed(out, sentTheme);
        if (isNew) report(out);   // a put-back document leaves the refusal standing
        emits(out.stdout);
        if (closed && at.leave) return null;   // by a callback just now: its picture is gone
        const f = out.code === 0 ? drawn(at, fresh || whole) : null;
        if (f) {
            whole = false;
            onFrame?.(f);
        }
        return f;
    }

    /* The document just drawn ended the instance it was in: it does not get to end another that is shared. */
    function ended(text = textOf.get(doc)) {
        if (!alone) faulty.add(text);
        alone = true;
    }

    async function enter() {
        inst = (alone ? null : await placeIn(module, env, [format, dpi])) ?? await resident(module, { env });
        cold = true;
    }

    function leave() {
        const at = inst, down = pressed && shown && !faulty.has(textOf.get(shown));   // a lift known to end an engine is not replayed in a shared one
        inst = null;
        drewIn = null;
        if (!at?.leave) return;
        pressed = false;
        at.after(() => {   // another panel's callback may have closed this one
            if (down && !at.dead) lift(at);
            at.leave();
        });
    }

    /* A finger still down goes up beside the glass, or the next panel to draw in this place starts with it. */
    function lift(at) {
        const queued = touches.splice(0), themeToCome = nextTheme;
        nextTheme = null;   // for the panel's own instance
        at.files.set("doc.lumi.json", shown);
        touches.push({ x: -1000, y: -1000, down: true }, { x: -1000, y: -1000, down: false });
        try {
            for (let i = 0; i < 3; i++) {
                at.files.set("cmd", enc.encode(command(40, false, false, iconsFor.get(shown)).join("\0")));
                at.call();
            }
        } catch { /* it is dead now, and the others start again */ }
        if (at.dead) faulty.add(textOf.get(shown));
        touches.splice(0, touches.length, ...queued);
        nextTheme = themeToCome;
        pressed = false;
    }

    function drawn(inst, all) {
        const { memory, lumilang_fb, lumilang_fb_dirty } = inst.exports;
        const [x, y, dw, dh] = new Int32Array(memory.buffer, lumilang_fb_dirty(), 4);
        if (!dw) return null;
        const areas = inst.areas?.() ?? [[x, y, dw, dh]];
        const rgba = new Uint8ClampedArray(memory.buffer, lumilang_fb(), w * h * 4);
        // The board packs its L8 frame at epd_frame.h's EPD_FRAME_MID, 128: a grey the document drew is ink or paper there too.
        if (format === "epd") for (let i = 0; i < rgba.length; i += 4) rgba[i] = rgba[i + 1] = rgba[i + 2] = rgba[i] >= 128 ? 255 : 0;
        const image = typeof ImageData === "function" ? new ImageData(rgba, w, h) : null;
        return { w, h, rgba, image, dirty: [x, y, dw, dh], areas, whole: all,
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
        tree() {
            const at = inst;
            if (!at || at !== drewIn || at.dead || !shown) return [];
            let out;
            try {
                out = at.call("lumilang_tree");
            } catch {
                inst = drewIn = null;   // as a trap in a frame: this document does not get to end a shared instance again
                ended(textOf.get(shown));
                return [];
            }
            if (at.dead) { ended(textOf.get(shown)); return []; }
            return tagged(out.stdout, "W");
        },
        /* The next frame draws the whole screen: the canvas does not hold the last picture. */
        redraw() { whole = true; },
        /* One sample a frame; a move replaces a queued move, never a press or release, as panel_display.c reads the latest point. @req WEB-17 */
        touch(x, y, down) {
            const move = down && held;
            held = down;
            if (move && touches.at(-1)?.move) touches.pop();
            touches.push({ x, y, down, move });
        },
        /* A clean close cancels the will, so a deliberate stop says it itself (DEV-18). */
        /* The link images on the glass now: [{slot, state, reason}]. */
        pictures() { return pics.status(owner); },
        close() {
            closed = true;
            unwatch();
            pics.leave(owner);
            leave();
            transport.publish(WILL.leaf, WILL.payload, RETAINED);
            transport.close();
        },
    };
}
