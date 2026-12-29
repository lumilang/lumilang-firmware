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
const RETRY_MS = 500, RETRY_MAX_MS = 60000;      // lumilang_remote.c's CAMERA_RETRY_MS, and the most a failure waits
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
    const host = u.hostname.replace(/^\[|\]$/g, "").toLowerCase();
    const v4 = host.match(/^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/);
    if (v4) return barredV4([+v4[1], +v4[2]]) ? "address" : "";
    if (host.includes(":")) return barredV6(host) ? "address" : "";
    return host === "localhost" || host.endsWith(".localhost") ? "address" : "";
}

/** `src` asked at the box `w`x`h` in raw: each side 1..SIDE_MAX and at most AREA_MAX pixels, halved once as the panel does. */
export function urlFor(src, w, h) {
    let [x, y] = [Math.min(w, SIDE_MAX), Math.min(h, SIDE_MAX)];
    if (x * y > AREA_MAX) { x = Math.floor(x / 2); y = Math.floor(y / 2); }
    const box = x > 0 && y > 0 ? `w=${x}&h=${y}&` : "";
    return `${src}${src.includes("?") ? "&" : "?"}${box}fmt=raw`;
}

const stores = new Map(), PAGE = Symbol("the page's fetch");

/** The store panels share for `fetcher`: asked for the link and its init, and the page's own to reach an address
 * it chooses. The page's fetch, when left out, is not given a link to this machine or the metadata address (a
 * fetcher is its page's own judge of what it reaches). */
export function picturesOf(fetcher, { clock = () => Date.now(), visible = () => !globalThis.document?.hidden } = {}) {
    const key = fetcher ?? PAGE;
    if (!stores.has(key)) stores.set(key, pictureStore(fetcher ?? ((...a) => fetch(...a)), clock, visible, !fetcher));
    return stores.get(key);
}

function pictureStore(fetcher, clock, visible, guarded) {
    const views = new Map();   // url -> {url, family, etag, bytes, version, error, due, wait, inflight, seen}
    const families = new Map();   // the url without its token and query, at the box -> the newest view of it
    const watchers = new Set();

    const familyOf = (url) => { try { const u = new URL(url); return `${u.origin}${u.pathname.replace(/\/[^/]*$/, "")}${u.search}`; } catch { return url; } };
    const failed = (view, code, text, wait) => {
        view.error = { code, text };
        view.wait = Math.min(Math.max(wait ?? 0, view.wait * 2, RETRY_MS * 4), RETRY_MAX_MS);
        view.due = clock() + view.wait;
        tell();
    };
    const tell = () => { for (const does of watchers) does(); };

    /* A 200: the next frame, asked for at once - the server holds it, or says when. */
    async function accepted(view, r, after) {
        if (Number(r.headers?.get("content-length")) > FRAME_MAX) return failed(view, "format", "the link did not serve a picture", null);
        const body = new Uint8Array(await r.arrayBuffer());
        if (body.length <= 12 || body.length > FRAME_MAX || body[0] !== HEADER_MAGIC) return failed(view, "format", "the link did not serve a picture", null);
        Object.assign(view, { bytes: body, etag: r.headers?.get("etag") ?? "", error: null, wait: RETRY_MS, due: clock() + (after ?? 0), version: view.version + 1 });
    }

    /* Anything else: a reason, in the server's words where it gave some. */
    async function refused(view, r, after) {
        const text = (await r.text().catch(() => "")).slice(0, 80).trim();
        const gone = r.status === 404 || r.status === 410;
        failed(view, gone ? "ended" : r.status >= 500 ? "source" : "refused",
            gone ? "the picture's link has ended" : text || `the server answered ${r.status}`, after);
    }

    /* What the server answered: a 304 is the frame held. */
    async function took(view, r) {
        const header = r.headers?.get("retry-after"), retry = header == null || header === "" ? NaN : Number(header);
        const after = Number.isFinite(retry) ? Math.min(retry * 1000, RETRY_MAX_MS) : null;
        if (r.status === 304) Object.assign(view, { error: null, wait: RETRY_MS, due: clock() + (after ?? RETRY_MS) });
        else if (r.ok) await accepted(view, r, after);
        else await refused(view, r, after);
    }

    async function load(view) {
        view.inflight = true;
        const was = view.error;
        try {
            const headers = view.etag ? { "If-None-Match": view.etag } : {};
            await took(view, await fetcher(view.url, { redirect: "error", credentials: "omit", cache: "no-store", referrerPolicy: "no-referrer", headers }));
        } catch {
            const insecure = globalThis.location?.protocol === "https:" && view.url.startsWith("http:");
            failed(view, insecure ? "insecure" : "unreachable",
                insecure ? "the browser blocks a picture from a plain http link on a secure page" : "the picture could not be reached", null);
        } finally {
            view.inflight = false;
        }
        if (!!was !== !!view.error) tell();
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
            if (families.get(old.family) === old) families.delete(old.family);
        }
        const family = familyOf(url), before = families.get(family);
        view = { url, family, etag: before?.etag ?? "", bytes: before?.bytes ?? null, version: before?.version ?? 0, error: null,
            due: now, wait: RETRY_MS, inflight: false, seen: now, barred: reason };
        if (reason) view.error = { code: "address", text: "the picture's link is not one to fetch" };
        views.set(url, view);
        families.set(family, view);
        return view;
    }

    const inflight = () => [...views.values()].filter((v) => v.inflight).length;

    /* Frees what no frame has named for FREE_MS. */
    function sweep() {
        const now = clock();
        for (const view of [...views.values()]) if (now - view.seen > FREE_MS && !view.inflight) {
            views.delete(view.url);
            if (families.get(view.family) === view) families.delete(view.family);
        }
    }

    return {
        /** Called with no argument when a picture arrived, failed or ended: an embedder may draw sooner. */
        watch(does) { watchers.add(does); return () => watchers.delete(does); },
        /** The slots a frame named, for the panel `owner`: starts what is due and frees what nobody names. */
        seen(owner, wants) {
            const now = clock();
            owner.views = new Map();
            for (const { slot, src, w, h } of wants) {
                const view = viewFor(src, w, h, now);
                if (!view) { owner.views.set(slot, { error: { code: "many", text: "too many pictures at once" } }); continue; }
                view.seen = now;
                owner.views.set(slot, view);
                if (visible() && !view.inflight && !view.barred && now >= view.due && inflight() < FETCHES_MAX) load(view);
            }
            for (const slot of [...(owner.given?.keys() ?? [])]) if (!owner.views.has(slot)) owner.given.delete(slot);   // a node that comes back is handed its frame again
            sweep();
        },
        /** `--picture` arguments and the files behind them for the frames the panel has not been handed. */
        deliver(owner) {
            const files = [], args = [];
            owner.given ??= new Map();
            for (const [slot, view] of owner.views ?? []) {
                if (!view.bytes || owner.given.get(slot) === view.bytes || args.length >= 2 * PUTS_MAX) continue;
                owner.given.set(slot, view.bytes);
                files.push([`pics/${slot}`, view.bytes]);
                args.push("--picture", `${slot}=/pics/${slot}`);
            }
            return { args, files };
        },
        /** The module refused a frame (no room, a header it would not take): the node keeps what it had. */
        refused(owner, slot) {
            const view = owner.views?.get(slot);
            if (view?.url) { view.error = { code: "panel", text: "the panel could not hold the picture" }; tell(); }
        },
        /** The slots of the last frame with their state: ok, waiting or failed, and the reason of one that failed. */
        status(owner) {
            return [...(owner.views ?? [])].map(([slot, view]) => ({ slot, state: view.error ? "failed" : view.bytes ? "ok" : "waiting",
                ...(view.error ? { code: view.error.code, reason: view.error.text } : {}) }));
        },
        /** A panel closed: its slots are no longer named, and the pictures nobody names are freed after FREE_MS. */
        leave(owner) {
            owner.views = new Map();
            owner.given = new Map();
            setTimeout(sweep, FREE_MS + 100)?.unref?.();   // nobody may call seen() again to free them
        },
        /** For a test: how many frames are held. */
        get size() { return views.size; },
    };
}
