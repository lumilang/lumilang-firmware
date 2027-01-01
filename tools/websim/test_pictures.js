/* The pictures of `image` links in a browser host: pictures.js's store and panel.js, through render.wasm and a fake
 * server. A link's frame is asked for at the box its node is drawn in, drawn on a later frame, kept while the link
 * rotates (a 304), kept young by "unchanged" answers (`age`), replaced when it changes, said to have failed with its
 * reason, never fetched while its node is not built or the page is hidden or its address is the host's own, fetched once
 * for two panels and freed once nobody names it.
 *
 *   node tools/websim/test_pictures.js [render.wasm]
 *
 * @req WEB-133
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { startPanel } from "./panel.js";
import { picturesOf, urlFor, wantsOf } from "./pictures.js";

const HERE = dirname(fileURLToPath(import.meta.url));
if (process.argv.includes("--help") || process.argv.includes("-h")) {
    console.log("usage: node tools/websim/test_pictures.js [render.wasm]\n"
        + "Draws documents with link images through panel.js and pictures.js against a fake server:\n"
        + "the frame at the node's box, rotation, change, failure, hidden layers and tabs, barred addresses, sharing, freeing.");
    process.exit(0);
}
const wasm = resolve(process.argv[2]
    || (existsSync(join(HERE, "build", "sim", "render.wasm"))
        ? join(HERE, "build", "sim", "render.wasm")
        : join(HERE, "..", "wasmsim", "build", "render.wasm")));
if (!existsSync(wasm)) {
    console.error(`test_pictures: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
    process.exit(2);
}
const fail = [];
function check(ok, what) {
    console.log(`${ok ? "ok  " : "FAIL"} ${what}`);
    if (!ok) fail.push(what);
}
const module_ = await WebAssembly.compile(readFileSync(wasm));
const env = ["LUMILANG_THEME=hearth-dark"];
const GEO = { w: 320, h: 240, dpi: 150, shape: "rect" };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

/* An LVGL RGB565 image of one colour, as the server's `fmt=raw` body: 12-byte header, then the pixels. */
function frameOf(w, h, rgb565) {
    const b = new Uint8Array(12 + w * h * 2), stride = w * 2;
    b.set([0x19, 0x12, 0, 0, w & 255, w >> 8, h & 255, h >> 8, stride & 255, stride >> 8, 0, 0]);
    for (let i = 12; i < b.length; i += 2) { b[i] = rgb565 & 255; b[i + 1] = rgb565 >> 8; }
    return b;
}
const RED = 0xf800, GREEN = 0x07e0;

/* The server: a link's path -> what it answers. `mode`: "frame" (200, or 304 when the ETag matches), "unavailable". */
const served = new Map(), asked = [];
function server() {
    return async function fetcher(url, init) {
        asked.push({ url, init });
        const u = new URL(url), s = served.get(u.pathname) ?? served.get(u.pathname.replace(/\/[^/]*$/, ""));
        if (!s) return new Response("no such link", { status: 404 });
        if (s.mode === "unavailable") return new Response(s.text, { status: 503, headers: { "Retry-After": "1" } });
        const w = +u.searchParams.get("w"), h = +u.searchParams.get("h");
        const etag = `"${s.colour}-${w}x${h}"`;
        if (init.headers?.["If-None-Match"] === etag) return new Response(null, { status: 304, headers: s.noRetry ? { ETag: etag } : { ETag: etag, "Retry-After": "1" } });
        if (s.mode === "chunked") return new Response(new ReadableStream({ start(c) { for (let i = 0; i < 40; i++) c.enqueue(new Uint8Array(65536).fill(0x19)); c.close(); } }));
        if (s.mode === "junk") return new Response(new Uint8Array(400).fill(7));
        const body = frameOf(w, h, s.colour);
        if (s.mode === "badheader") { body[4] = 0xff; body[5] = 0x7f; }   // a width the pixels cannot hold
        return new Response(body, { headers: s.pace ? { ETag: etag, "Retry-After": s.pace } : { ETag: etag } });
    };
}
const lumi = (children, layers) => JSON.stringify({ lumilang: 1, id: "pics", ...(layers ? { layers } : {}),
    root: { type: "col", width: "fill", height: "fill", children } });
const image = { type: "image", id: "cam", src: "{pic}", alt: "Door camera", fit: "fill", width: 160, height: 90 };

async function glass(fetcher, text, state, options = {}) {
    const sent = [], lists = [];
    const transport = { connect: async (o) => { transport.on = o; o.onConnect(); }, close() {},
        publish: (leaf, t) => { sent.push({ leaf, t }); return true; } };
    const panel = await startPanel({ module: module_, transport, id: "12345678", display: GEO, env, fetcher,
        onPictures: (list) => lists.push(list), ...options });
    transport.on.onMessage("lumilang/doc", text);
    if (state) transport.on.onMessage("lumilang/state", JSON.stringify(state));
    const centre = async (ms = 33) => {   // the pixels of the frame's colours; null when nothing was drawn
        const f = await panel.frame(ms);
        if (!f) return null;
        const c = [0, 0], rgb = f.rgb;   // a copy per read: held once
        for (let i = 0; i < rgb.length; i += 3) {
            if (rgb[i] > 200 && rgb[i + 1] < 60 && rgb[i + 2] < 60) c[0]++;
            else if (rgb[i + 1] > 200 && rgb[i] < 60 && rgb[i + 2] < 60) c[1]++;
        }
        return c;
    };
    return { panel, transport, sent, lists, centre };
}
/* Frames until the node's centre is `want` (or 3 s): the frame is asked for after one frame and drawn on a later one. */
async function until(g, want, ms = 3000) {
    const t0 = Date.now();
    let c = null;
    while (Date.now() - t0 < ms) {
        const got = await g.centre();
        if (got) c = got;
        if (c && want(c)) return c;
        await sleep(10);
    }
    return c;
}
const isRed = (c) => !!c && c[0] > 3000 && c[1] < 100, isGreen = (c) => !!c && c[1] > 3000 && c[0] < 100;

/* The module names the slot and its box, and one link is one fetch at that box. */
served.set("/api/cam", { colour: RED, mode: "frame" });
const f1 = server();
const door = lumi([{ type: "label", id: "t", text: "Door" }, image]);
const g1 = await glass(f1, door, { pic: "https://server.test/api/cam/tok1" });
const c0 = await g1.centre(1000);
const named = wantsOf("@@IMAGE {\"slot\":3,\"src\":\"https://x/a\",\"w\":160,\"h\":90,\"full\":false}\n");
check(named.length === 1 && named[0].slot === 3 && named[0].w === 160, "@@IMAGE lines name the slot, its link and the box");
const red = await until(g1, isRed);
check(c0 && !isRed(c0) && red && isRed(red), `the node draws its placeholder first, then the frame the link served (red pixels ${c0}, then ${red})`);
const url1 = asked[0]?.url ?? "";
const box = /[?&]w=(\d+)&h=(\d+)&fmt=raw$/.exec(url1);
check(asked.filter((a) => !a.init.headers["If-None-Match"]).length === 1 && url1.startsWith("https://server.test/api/cam/tok1?") && box && +box[1] > 100 && +box[2] > 50
    && asked[0].init.credentials === "omit" && asked[0].init.redirect === "error",
    `it was fetched once, at the node's box as raw, with no credentials and no redirect (${url1})`);
check(g1.lists.at(-1)?.[0]?.state === "ok" && g1.panel.pictures()[0]?.state === "ok", "onPictures and pictures() say it is ok");

/* A link that rotates keeps the frame: the same picture is revalidated by its ETag and answered 304. */
asked.length = 0;
g1.transport.on.onMessage("lumilang/patch", JSON.stringify({ pic: "https://server.test/api/cam/tok2" }));
await until(g1, () => false, 300);
const after = await g1.centre();
check(asked.some((a) => a.url.startsWith("https://server.test/api/cam/tok2?") && a.init.headers["If-None-Match"])
    && (!after || isRed(after)), `a rotated link asks with the last ETag and the frame stays (${asked.filter((a) => a.url.includes("tok2")).length} asked)`);

/* A new picture replaces it. */
served.get("/api/cam").colour = GREEN;
const green = await until(g1, isGreen, 3000);
check(green && isGreen(green), "a frame that changed is drawn");

/* A 304 with no Retry-After is not asked again on every frame: the panel's own wait (500 ms) holds. */
served.set("/api/quiet", { colour: RED, mode: "frame", noRetry: true });
const g8 = await glass(server(), door, { pic: "https://server.test/api/quiet/tok1" });
await until(g8, isRed);
const n8 = asked.length;
await until(g8, () => false, 1200);
check(asked.length - n8 <= 4, `a 304 with no Retry-After is revalidated at most every 500 ms (${asked.length - n8} asks in 1.2 s)`);
g8.panel.close();

/* A source that cannot make a picture says why, and the node keeps its placeholder. */
served.set("/api/off", { mode: "unavailable", text: "source timed out" });
const g2 = await glass(server(), door, { pic: "https://server.test/api/off/tok1" });
await until(g2, () => false, 400);
const st = g2.panel.pictures()[0];
check(st?.state === "failed" && /source timed out/.test(st.reason) && g2.lists.some((l) => l[0]?.state === "failed"),
    `a refused picture is failed with the server's reason (${JSON.stringify(st)})`);
served.get("/api/off").mode = "frame";
served.get("/api/off").colour = RED;

/* Addresses a panel would not fetch are not fetched by the page's own fetch either (an embedder's fetcher is its own judge). */
const n1 = asked.length, page = globalThis.fetch, byPage = [];
globalThis.fetch = async (url) => { byPage.push(url); return new Response("no", { status: 404 }); };
const g3 = await glass(undefined, door, { pic: "http://169.254.169.254/latest/tok" });
await until(g3, () => false, 200);
const g3b = await glass(undefined, door, { pic: "http://localhost:8123/api/cam/tok" });
await until(g3b, () => false, 200);
const g3c = await glass(undefined, door, { pic: "http://cam.test/api/cam/tok" });
await until(g3c, () => false, 200);
globalThis.fetch = page;
check(asked.length === n1 && byPage.length === 1 && byPage[0].startsWith("http://cam.test/")
    && g3.panel.pictures()[0]?.state === "failed" && g3b.panel.pictures()[0]?.state === "failed",
    `the page's fetch is asked for a named host but never for the metadata address or localhost (${byPage.length} asked)`);

/* A layer that is not up has no slot: its link is not fetched until it opens. */
served.set("/api/big", { colour: RED, mode: "frame" });
const sheet = lumi([{ type: "label", id: "t", text: "Door" }], [{ id: "s", anchor: "fill", hidden: "{open < 1}",
    root: { type: "col", width: "fill", height: "fill", children: [{ ...image, src: "{big}" }] } }]);
const f4 = server();
const n2 = asked.length;
const g4 = await glass(f4, sheet, { big: "https://server.test/api/big/tok1", open: 0 });
await until(g4, () => false, 300);
check(asked.length === n2 && g4.panel.pictures().length === 0, "a node in a layer that is not up is not fetched");
g4.transport.on.onMessage("lumilang/patch", JSON.stringify({ open: 1 }));
const opened = await until(g4, isRed);
check(asked.slice(n2).some((a) => a.url.startsWith("https://server.test/api/big/tok1?")) && isRed(opened), "and is fetched, and drawn, once the layer opens");

/* A hidden tab fetches nothing; two panels of one page share one fetch. */
let hidden = true;
const f5 = server();
picturesOf(f5, { visible: () => !hidden });
served.set("/api/two", { colour: RED, mode: "frame" });
const n3 = asked.length;
const g5 = await glass(f5, door, { pic: "https://server.test/api/two/tok1" });
await until(g5, () => false, 300);
check(asked.length === n3, "nothing is fetched while the page is hidden");
hidden = false;
const g6 = await glass(f5, door, { pic: "https://server.test/api/two/tok1" });
const red5 = await until(g5, isRed);
const red6 = await until(g6, isRed);
const gets = asked.slice(n3).filter((a) => a.url.startsWith("https://server.test/api/two/tok1") && !a.init.headers["If-None-Match"]);
check(gets.length === 1 && isRed(red5) && isRed(red6), `two panels with one link fetched the frame once (${gets.length}) and both drew it (${red6})`);

/* Freed once nobody names it: a clock the test moves. */
let now = 1000;
const f7 = server();
const store = picturesOf(f7, { clock: () => now });
served.set("/api/gone", { colour: RED, mode: "frame" });
const g7 = await glass(f7, door, { pic: "https://server.test/api/gone/tok1" });
await until(g7, isRed);
check(store.size === 1, "a frame is held while its node is on the glass");
now += 20000;
g7.transport.on.onMessage("lumilang/doc", lumi([{ type: "label", id: "t", text: "No picture" }]));
await g7.centre();
check(store.size === 0, "and freed once nothing names it any more");
check(urlFor("https://h/x", 3000, 2000) === "https://h/x?w=1024&h=1000&fmt=raw" && urlFor("https://h/x?a=1", 0, 0) === "https://h/x?a=1&fmt=raw",
    "the box is the panel's: halved once over a million pixels, left out when the node has none");

/* Two links in one directory are two pictures: each node draws its own, never the other's. */
served.set("/api/dir/a", { colour: RED, mode: "frame" });
served.set("/api/dir/b", { colour: GREEN, mode: "frame" });
const two = lumi([{ ...image, id: "c1", src: "{p1}" }, { ...image, id: "c2", src: "{p2}" }]);
const g9 = await glass(server(), two, { p1: "https://server.test/api/dir/a", p2: "https://server.test/api/dir/none" });
await until(g9, isRed);   // the first has its picture and its ETag; the second camera comes after it
g9.transport.on.onMessage("lumilang/state", JSON.stringify({ p1: "https://server.test/api/dir/a", p2: "https://server.test/api/dir/b" }));
const both = await until(g9, (c) => c[0] > 3000 && c[1] > 3000);
check(!!both && both[0] > 3000 && both[1] > 3000 && both[0] < 20000 && both[1] < 20000, `two cameras in one directory draw their own pictures (${both})`);
g9.transport.on.onMessage("lumilang/state", JSON.stringify({ p1: "https://server.test/api/dir/b", p2: "https://server.test/api/dir/a" }));
const swapped = await until(g9, (c) => c[0] > 3000 && c[1] > 3000);
check(!!swapped && swapped[0] > 3000 && swapped[1] > 3000, `and a node whose link changes to another picture draws that one (${swapped})`);

/* The same slot in another document is another node: it never shows the last document's picture. */
const g10 = await glass(server(), door, { pic: "https://server.test/api/dir/a" });
await until(g10, isRed);
g10.transport.on.onMessage("lumilang/doc", lumi([{ ...image, id: "other", src: "{pic}" }]));
g10.transport.on.onMessage("lumilang/state", JSON.stringify({ pic: "https://server.test/api/dir/b" }));
const other = await until(g10, isGreen);
check(isGreen(other), `a new document's node draws its own link's picture (${other})`);

/* A pace of 0 is not a licence to ask at frame rate; a frame the module refuses is not downloaded at frame rate. */
served.set("/api/zero", { colour: RED, mode: "frame", pace: "0" });
served.set("/api/bad2", { colour: RED, mode: "badheader" });
const f13 = server(), n13 = asked.length;
const g13 = await glass(f13, door, { pic: "https://server.test/api/zero/tok" });
await until(g13, () => false, 1500);
check(asked.slice(n13).length <= 8, `Retry-After 0 is asked at most four times a second (${asked.slice(n13).length} in 1.5 s)`);
const n14 = asked.length, g14 = await glass(server(), door, { pic: "https://server.test/api/bad2/tok" });
await until(g14, () => false, 2500);
check(asked.slice(n14).length <= 3, `a refused frame is asked for again with a growing wait (${asked.slice(n14).length} asks in 2.5 s)`);

/* A picture arriving tells the embedder, with no frame asked for. */
served.set("/api/tell", { colour: RED, mode: "frame" });
const f15 = server();
let told = 0;
picturesOf(f15).watch(() => { throw new Error("a watcher that fails"); });   // and one that fails does not stop the next
picturesOf(f15).watch(() => told++);
const g15 = await glass(f15, door, { pic: "https://server.test/api/tell/tok" });
await g15.panel.frame(33);
await sleep(400);   // no frame is asked for meanwhile
check(told > 0 && g15.panel.pictures()[0]?.state === "ok", `a picture that arrives tells the watcher (${told} times)`);

/* A server that names a pace is asked no sooner. */
served.set("/api/paced", { colour: RED, mode: "frame", pace: "1" });
const f11 = server(), n11 = asked.length;
const g11 = await glass(f11, door, { pic: "https://server.test/api/paced/tok" });
await until(g11, () => false, 1700);
const paced = asked.slice(n11).filter((a) => !a.init.headers["If-None-Match"] && a.url.includes("/api/paced"));
check(paced.length <= 2, `a 200 with Retry-After 1 is not asked again for a second (${paced.length} fetches in 1.7 s)`);

/* One without a pace is not asked at frame rate either. */
served.set("/api/fast", { colour: RED, mode: "frame" });
const f12 = server(), n12 = asked.length;
const g12 = await glass(f12, door, { pic: "https://server.test/api/fast/tok" });
await until(g12, () => false, 1500);
check(asked.slice(n12).filter((a) => a.url.includes("/api/fast")).length <= 8, `a link with no pace is asked at most four times a second (${asked.slice(n12).length} asks in 1.5 s)`);

/* An image that goes when its picture is older than 30 s: "unchanged" answers keep it, no answers take it away. The
 * test moves the store's clock with the panel's, a second a frame. */
served.set("/api/still", { colour: RED, mode: "frame" });
let second = 0, silent = false;
const f16 = server(), still = async (...a) => { if (silent) throw new Error("no answer"); return f16(...a); };
picturesOf(still, { clock: () => second * 1000 });
const g16 = await glass(still, lumi([{ ...image, age: "cam_age", hidden: "{cam_age > 30}" }]), { pic: "https://server.test/api/still/tok" });
const pass = async (seconds) => {   // the colours last drawn
    let last = null;
    for (const end = second + seconds; second < end;) { second++; last = await g16.centre(1000) ?? last; await sleep(5); }
    return last;
};
await pass(5);
const n16 = asked.length, kept = await pass(45), answers = asked.slice(n16);
check(isRed(kept) && answers.length > 20 && answers.every((a) => a.init.headers["If-None-Match"]),
    `45 s of "unchanged" answers keep a picture that goes after 30 s (red pixels ${kept}, ${answers.length} asks)`);
silent = true;
const early = await pass(20), late = await pass(20);
check(!(early && early[0] === 0) && late?.[0] === 0, `with no answers it goes after 30 s (red pixels ${early} after 20 s, ${late} after 40 s)`);
g16.panel.close();

/* What is not a picture, too long a body (chunked, no length), a frame the module refuses: each says so, and asks afresh. */
served.set("/api/chunked", { mode: "chunked" });
served.set("/api/junk", { mode: "junk" });
served.set("/api/bad", { colour: RED, mode: "badheader" });
for (const [name, code] of [["chunked", "format"], ["junk", "format"], ["bad", "panel"]]) {
    const g = await glass(server(), door, { pic: `https://server.test/api/${name}/tok` });
    await until(g, () => false, 1200);
    const st = g.panel.pictures()[0];
    check(st?.state === "failed" && st.code === code, `${name}: failed as ${code} (${JSON.stringify(st)})`);
    g.panel.close();
}

/* The page's own fetch is not asked for a link with credentials, to this machine (also with a dot), or the metadata address. */
const real = globalThis.fetch, seen = [];
globalThis.fetch = async (u) => (seen.push(u), new Response("no", { status: 404 }));
for (const bad of ["https://u:p@server.test/x/t", "http://localhost./a/b", "http://127.0.0.1/a", "http://169.254.169.254/latest"]) {
    const g = await glass(undefined, door, { pic: bad });
    await until(g, () => false, 300);
    check(g.panel.pictures()[0]?.code === "address", `${bad}: not fetched`);
    g.panel.close();
}
check(seen.length === 0, "the page's fetch was never called for them");
globalThis.fetch = real;

for (const g of [g1, g2, g3, g3b, g3c, g4, g5, g6, g7, g9, g10, g11, g12, g13, g14, g15]) g.panel.close();
console.log(fail.length ? `\n${fail.length} FAILED` : "\nlink images are fetched at their box, drawn, kept, freed, and say why when they fail");
process.exit(fail.length ? 1 : 0);
