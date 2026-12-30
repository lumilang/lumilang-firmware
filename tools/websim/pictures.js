/* A browser host's pictures (lumilang/SPEC.md section 5, `image` with a link; PLG-95): the frames the image nodes of the
 * glass want, fetched the way a panel fetches them (lumilang_remote.c) and lent to the module as the files behind
 * host_render.c's `--picture SLOT=FILE`. The module names the slots it has on @@IMAGE lines, one per link image node
 * that is built (a node in a layer that is not up has none, so nothing is fetched for it), and each is asked for at
 * the box it is drawn in, as raw LVGL RGB565 (`?w=&h=&fmt=raw`). One store serves every panel of a page that shares
 * a fetcher: the editor's glass and its measuring twin, Try it, the browser panel and a card ask once for a link.
 *
 *   - a frame is revalidated by its ETag; the next one is asked for once the last has arrived, and no sooner than the
 *     server's Retry-After (a 304 says when) - the server's pace, not a timer of ours;
 *   - a link that rotates (a new token for the same picture) keeps the last frame and its ETag while the new one loads;
 *   - nothing is fetched for a link no frame has named in the last STALE_MS (a glass that is not drawn, a hidden tab),
 *     and its frame is freed after FREE_MS;
 *   - a link that is not served says why (`reason`), and the node keeps its placeholder or its last frame;
 *   - the page's own fetch is never asked for a link to this machine or the cloud metadata address (lumilang_remote.c's
 *     v4_barred); a fetcher an embedder passes is its own judge.
 *
 * @req WEB-133 */
const LINK = /^https?:\/\/[^\s]+$/;
const SIDE_MAX = 2048, AREA_MAX = 1024 * 1024;   // lumilang_remote.c's CAMERA_SIDE_MAX and CAMERA_AREA_MAX
const FRAME_MAX = 12 + AREA_MAX * 2;             // the largest frame a box can bring: header and RGB565
const HEADER_MAGIC = 0x19;                       // an LVGL v9 image header's first byte
const STALE_MS = 2000, FREE_MS = 10000;
const FLOOR_MS = 250, FETCH_MS = 15000;                            // the least between two fetches of a link whose server names no pace
const RETRY_MS = 500, RETRY_MAX_MS = 60000;      // lumilang_remote.c's CAMERA_RETRY_MS, and the most a failure waits
const CHECK_SLOT = 0x80000000;   // and up: a link no node shows, listed for its age alone (PLG-95)
const ENTRIES_MAX = 16, FETCHES_MAX = 4, PUTS_MAX = 8;   // PUTS_MAX: host_render.c takes this many --picture a call
const IMAGE = /^@@IMAGE (\{.*\})$/gm, PICTURE = /^@@PICTURE (\{.*\})$/gm;

/** The slots the module named on `stdout`: [{slot, src, w, h}]. */
export function wantsOf(stdout) {
    const out = [];
    if (!stdout.includes("@@IMAGE ")) return out;
    for (const [, line] of stdout.matchAll(IMAGE)) {
        try {
            const v = JSON.parse(line);
            if (Number.isInteger(v.slot) && typeof v.src === "string") out.push({ slot: v.slot, src: v.src, w: v.w | 0, h: v.h | 0 });
        } catch { /* a line the module did not escape */ }
    }
    return out;
}

/** The slots the module took or refused on `stdout`: [{slot, ok}]. */
export function putsOf(stdout) {
    const out = [];
    if (!stdout.includes("@@PICTURE ")) return out;
    for (const [, line] of stdout.matchAll(PICTURE)) {
        try { const v = JSON.parse(line); out.push({ slot: v.slot, ok: v.ok === true }); } catch { /* as above */ }
    }
    return out;
}

/* An IPv4 address the link may not name: this network, loopback, link-local (the cloud metadata address), multicast and reserved. */
const barredV4 = ([a, b]) => a === 0 || a === 127 || (a === 169 && b === 254) || a >= 224;
const barredV6 = (host) => host === "::" || host === "::1" || /^fe[89ab]/.test(host) || host.startsWith("ff") || /^::ffff:/.test(host);

/* "address" when `url` names a host the page's fetch is not asked for. A private LAN address is allowed (a server's
 * links are on one); a name is the browser's to resolve. */
function barred(url) {
    let u;
    try { u = new URL(url); } catch { return "address"; }
    if (u.username || u.password) return "address";
    const host = u.hostname.replace(/^\[|\]$/g, "").replace(/\.$/, "").toLowerCase();
    const v4 = host.match(/^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/);
    if (v4) return barredV4([+v4[1], +v4[2]]) ? "address" : "";
    if (host.includes(":")) return barredV6(host) ? "address" : "";
    return host.replace(/\.$/, "") === "localhost" || host.endsWith(".localhost") ? "address" : "";
}

/** `src` asked at the box `w`x`h` in raw: each side 1..SIDE_MAX and at most AREA_MAX pixels, halved once as the panel does. */
export function urlFor(src, w, h) {
    let [x, y] = [Math.min(w, SIDE_MAX), Math.min(h, SIDE_MAX)];
    if (x * y > AREA_MAX) { x = Math.floor(x / 2); y = Math.floor(y / 2); }
    const box = x > 0 && y > 0 ? `w=${x}&h=${y}&` : "";
    return `${src}${src.includes("?") ? "&" : "?"}${box}fmt=raw`;
}

/* At most `max` bytes of an answer's body, or null when it is longer: a chunked or understated length is held too. */
async function bodyOf(r, max) {
    if (Number(r.headers?.get("content-length")) > max) return null;
    if (!r.body?.getReader) { const all = new Uint8Array(await r.arrayBuffer()); return all.length > max ? null : all; }
    const reader = r.body.getReader(), parts = [];
    let n = 0;
    for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        n += value.length;
        if (n > max) { reader.cancel().catch(() => {}); return null; }
        parts.push(value);
    }
    const all = new Uint8Array(n);
    let at = 0;
    for (const p of parts) { all.set(p, at); at += p.length; }
    return all;
}
/* The same node, its link rotated: its last picture stays until the new one comes. */
const carry = (owner, slot, view, was) => {
    if (view.bytes) owner.carry.delete(slot);
    else if (was && was !== view && (was.bytes || owner.carry.has(slot))) owner.carry.set(slot, was.bytes ?? owner.carry.get(slot));
};

/* A node that is no longer named is handed its frame again when it comes back. */
function forgetUnnamed(owner) {
    for (const slot of [...(owner.given?.keys() ?? [])]) if (!owner.views.has(slot)) owner.given.delete(slot);
}

const due = (view, now) => !view.inflight && !view.barred && now >= view.due;

/** `--picture` arguments and the files behind them for the frames the panel `owner` has not been handed; `SLOT=` with
 * no file for a link that answered with no frame the panel lacks, which the engine takes as "unchanged". */
function deliver(owner) {
    const files = [], args = [];
    owner.given ??= new Map();
    for (const [slot, view] of owner.views ?? []) {
        if (args.length >= 2 * PUTS_MAX) break;
        const bytes = slot < CHECK_SLOT ? view.bytes ?? owner.carry?.get(slot) : null;
        if (bytes && owner.given.get(slot) !== bytes) {
            if (view.error) continue;   // a kept frame of a failing link is no new arrival
            owner.given.set(slot, bytes);
            files.push([`pics/${slot}`, bytes]);
            args.push("--picture", `${slot}=/pics/${slot}`);
        } else if (view.answers !== owner.told.get(slot)) args.push("--picture", `${slot}=`);
        else continue;
        owner.told.set(slot, view.answers);
    }
    return { args, files };
}

/** The slots of the last frame with their state: ok, waiting or failed, and the reason of one that failed. */
function status(owner) {
    return [...(owner.views ?? [])].filter(([slot]) => slot < CHECK_SLOT).map(([slot, view]) => ({ slot, state: view.error ? "failed" : view.bytes ? "ok" : "waiting",
        ...(view.error ? { code: view.error.code, reason: view.error.text } : {}) }));
}

/* How long the server asks to wait (Retry-After, in ms), or null. */
function paceOf(r) {
    const header = r.headers?.get("retry-after"), retry = header == null || header === "" ? NaN : Number(header);
    return Number.isFinite(retry) ? Math.min(retry * 1000, RETRY_MAX_MS) : null;
}

/* [code, text] for an answer that is no picture. */
async function reasonOf(r) {
    const text = new TextDecoder().decode(await bodyOf(r, 200).catch(() => null) ?? new Uint8Array()).slice(0, 80).trim();
    if (r.status === 404 || r.status === 410) return ["ended", "the picture's link has ended"];
    return [r.status >= 500 ? "source" : "refused", text || `the server answered ${r.status}`];
}

/* [code, text] for a fetch that threw. */
const unreachable = (url) => globalThis.location?.protocol === "https:" && url.startsWith("http:")
    ? ["insecure", "the browser blocks a picture from a plain http link on a secure page"] : ["unreachable", "the picture could not be reached"];

const stores = new WeakMap(), PAGE_KEY = {};

/** The store panels share for `fetcher`: asked for the link and its init, and the page's own to reach an address
 * it chooses. The page's fetch, when left out, is not given a link to this machine or the metadata address (a
 * fetcher is its page's own judge of what it reaches). */
export function picturesOf(fetcher, { clock = () => Date.now(), visible = () => !globalThis.document?.hidden } = {}) {
    const key = fetcher ?? PAGE_KEY;   // a store goes when its fetcher does
    if (!stores.has(key)) stores.set(key, pictureStore(fetcher ?? ((...a) => fetch(...a)), clock, visible, !fetcher));
    return stores.get(key);
}

function pictureStore(fetcher, clock, visible, guarded) {
    const views = new Map();   // the whole address -> {url, etag, bytes, carry, version, error, due, wait, inflight, seen}
    const watchers = new Set();

    const failed = (view, code, text, wait) => {
        view.error = { code, text };
        view.wait = Math.min(Math.max(wait ?? 0, view.wait * 2, RETRY_MS * 4), RETRY_MAX_MS);
        view.due = clock() + view.wait;
    };
    const tell = () => { for (const does of watchers) { try { does(); } catch { /* one watcher's fault is not the others' */ } } };

    /* A 200: the next frame, asked for at once - the server holds it, or says when. */
    async function accepted(view, r, after) {
        const body = await bodyOf(r, FRAME_MAX);
        if (!body || body.length <= 12 || body[0] !== HEADER_MAGIC) return failed(view, "format", "the link did not serve a picture", null);
        Object.assign(view, { bytes: body, etag: r.headers?.get("etag") ?? "", error: null, wait: RETRY_MS, due: clock() + Math.max(after ?? 0, FLOOR_MS), version: view.version + 1, answers: view.answers + 1 });
    }

    /* Anything else: a reason, in the server's words where it gave some. */
    async function refused(view, r, after) {
        const [code, text] = await reasonOf(r);
        failed(view, code, text, after);
    }

    /* What the server answered: a 304 is the frame held. */
    async function took(view, r) {
        const after = paceOf(r);
        if (r.status === 304) Object.assign(view, { error: null, wait: RETRY_MS, answers: view.answers + 1, due: clock() + Math.max(after ?? RETRY_MS, FLOOR_MS) });
        else if (r.ok) await accepted(view, r, after);
        else await refused(view, r, after);
    }

    async function load(view) {
        view.inflight = true;
        const key = () => `${view.error?.code ?? ""}/${view.version}`, was = key();
        try {
            const headers = view.etag ? { "If-None-Match": view.etag } : {};
            const stop = new AbortController(), timer = setTimeout(() => stop.abort(), FETCH_MS);   // a server that never answers frees its place
            try {
                await took(view, await fetcher(view.url, { redirect: "error", credentials: "omit", cache: "no-store", referrerPolicy: "no-referrer", signal: stop.signal, headers }));
            } finally { clearTimeout(timer); }
        } catch {
            failed(view, ...unreachable(view.url), null);
        } finally {
            view.inflight = false;
        }
        if (key() !== was) tell();   // a picture came, or the reason changed
    }

    function viewFor(src, w, h, now) {
        const url = urlFor(src, w, h);
        let view = views.get(url);
        if (view) return view;
        const reason = !LINK.test(src) ? "address" : guarded ? barred(src) : "";
        if (views.size >= ENTRIES_MAX) {
            const old = [...views.values()].filter((v) => !v.inflight).sort((a, b) => a.seen - b.seen)[0];
            if (!old || now - old.seen < STALE_MS) return null;
            views.delete(old.url);
        }
        view = { url, etag: "", bytes: null, version: 0, answers: 0, error: null,
            due: now, wait: RETRY_MS, inflight: false, seen: now, barred: reason };
        if (reason) view.error = { code: "address", text: "the picture's link is not one to fetch" };
        views.set(url, view);
        return view;
    }

    const inflight = () => [...views.values()].filter((v) => v.inflight).length;

    /* Frees what no frame has named for FREE_MS. */
    function sweep() {
        const now = clock();
        for (const view of [...views.values()]) if (now - view.seen > FREE_MS && !view.inflight) views.delete(view.url);
    }

    return {
        /** Called with no argument when a picture arrived, failed or ended: an embedder may draw sooner. */
        watch(does) { watchers.add(does); return () => watchers.delete(does); },
        /** The slots a frame named, for the panel `owner`: starts what is due and frees what nobody names. */
        seen(owner, wants) {
            const now = clock();
            const before = owner.views ?? new Map();
            owner.views = new Map();
            owner.carry ??= new Map();
            owner.told ??= new Map();
            for (const { slot, src, w, h } of wants) {
                const view = viewFor(src, w, h, now) ?? { error: { code: "many", text: "too many pictures at once" } };
                view.seen = now;
                carry(owner, slot, view, before.get(slot));
                owner.views.set(slot, view);
                if (before.get(slot) !== view) owner.told.set(slot, view.answers);   // another link: only its own answers count
                if (visible() && inflight() < FETCHES_MAX && due(view, now)) load(view);
            }
            forgetUnnamed(owner);
            sweep();
        },
        deliver,
        status,
        /** The module refused a frame (no room, a header it would not take): the node keeps what it had. */
        refused(owner, slot) {
            const view = owner.views?.get(slot);
            if (!view?.url) return;
            // asked for afresh, in full: a 304 would say "held" of a frame the panel does not have
            Object.assign(view, { error: { code: "panel", text: "the panel could not hold the picture" }, bytes: null, etag: "" });
            view.due = clock() + (view.panelWait = Math.min((view.panelWait ?? 1000) * 2, RETRY_MAX_MS));   // not again at frame rate
            owner.carry?.delete(slot);
            owner.given?.delete(slot);
            tell();
        },
        /** A panel closed: its slots are no longer named, and the pictures nobody names are freed after FREE_MS. */
        leave(owner) {
            owner.views = new Map();
            owner.given = new Map();
            owner.carry = new Map();
            setTimeout(sweep, FREE_MS + 100)?.unref?.();   // nobody may call seen() again to free them
        },
        /** For a test: how many frames are held. */
        get size() { return views.size; },
    };
}
