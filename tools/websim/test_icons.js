/* A document's provider icons in a browser host: wasi.js's icon store over a fake fetch, through render.wasm.
 * An icon the build lacks is named, fetched once as `<provider><name>.a8` and then drawn as the same bytes
 * inline draw; two providers' icons of one name stay apart in one instance; what is no icon (not served,
 * too large, not A8, the network down) draws the placeholder and is not asked for again; a compiled icon
 * and a name outside the schema's are never asked for; panel.js draws the icon on a later frame.
 *
 *   node tools/websim/test_icons.js [render.wasm]
 *
 * @req UI-85
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { run, resident, iconsOf } from "./wasi.js";
import { startPanel } from "./panel.js";

const HERE = dirname(fileURLToPath(import.meta.url));
if (process.argv.includes("--help") || process.argv.includes("-h")) {
    console.log("usage: node tools/websim/test_icons.js [render.wasm]\n"
        + "Renders documents naming an `icons.provider` through wasi.js's icon store and a fake fetch:\n"
        + "placeholder first, the provider's icon once fetched, refusals, and the same through panel.js.");
    process.exit(0);
}
const wasm = resolve(process.argv[2]
    || (existsSync(join(HERE, "build", "sim", "render.wasm"))
        ? join(HERE, "build", "sim", "render.wasm")
        : join(HERE, "..", "wasmsim", "build", "render.wasm")));
if (!existsSync(wasm)) {
    console.error(`test_icons: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
    process.exit(2);
}

const fail = [];
function check(ok, what) {
    console.log(`${ok ? "ok  " : "FAIL"} ${what}`);
    if (!ok) fail.push(what);
}

const module_ = await WebAssembly.compile(readFileSync(wasm));
const enc = new TextEncoder();
const env = ["LUMILANG_THEME=hearth-dark"];
const GEO = { w: 320, h: 240, dpi: 150, shape: "rect" };
const FRAME = `f-${GEO.w}x${GEO.h}.rgb`;
const ARGS = ["--size", `${GEO.w}x${GEO.h}`, "--dpi", String(GEO.dpi), "--shape", GEO.shape, "--nav", "gesture",
    "--scale", "1", "--tick", "1000", "--seed", "1", "--no-tree", "--doc", "/doc.lumi.json", "--raw", "/f"];

/* An LVGL binary image: the 12-byte header, then pixels that differ with `salt`. */
const A8 = 0x0e, RGB565 = 0x12;
function lvimg(cf, w, h, salt = 0) {
    const stride = w * (cf === RGB565 ? 2 : 1);
    const b = new Uint8Array(12 + stride * h);
    b.set([0x19, cf, 0, 0, w & 255, w >> 8, h & 255, h >> 8, stride & 255, stride >> 8, 0, 0]);
    for (let i = 12; i < b.length; i++) b[i] = (i * 7 + salt) & 255;
    return b;
}
const doc = (src, icons) => JSON.stringify({ lumilang: 1, id: "icons", ...(icons ? { icons } : {}),
    root: { type: "col", width: "fill", height: "fill", children: [{ type: "image", id: "pic", src, alt: "Lamp" }] } });
const inline = (bytes) => doc({ data: Buffer.from(bytes).toString("base64") });

/* The provider: a URL's bytes, "down" for a network that fails, anything else a 404. */
const served = new Map(), asked = [];
async function fetcher(url, init) {
    asked.push({ url, init });
    const v = served.get(url);
    if (v === "down") throw new TypeError("fetch failed");
    return v ? new Response(v) : new Response(null, { status: 404 });
}

async function draw(text) {
    const icons = iconsOf(text, fetcher);
    const files = new Map([["doc.lumi.json", enc.encode(text)]]);
    icons?.lend(files);
    const out = await run(module_, { args: ["render", ...ARGS, ...(icons?.args ?? [])], env, files });
    return { out, icons, rgb: Buffer.from(out.files.get(FRAME) ?? []), wants: out.stdout.includes("@@ICON ") };
}

const P = "https://icons.test/a/", Q = "https://icons.test/b/";
const lampA = lvimg(A8, 24, 24), lampB = lvimg(A8, 24, 24, 90);
served.set(`${P}lab:lamp.a8`, lampA);
served.set(`${Q}lab:lamp.a8`, lampB);
const placeholder = await draw(doc("lab:lamp"));
const inA = await draw(inline(lampA)), inB = await draw(inline(lampB));
check(placeholder.rgb.length === GEO.w * GEO.h * 3 && !placeholder.rgb.equals(inA.rgb) && !inA.rgb.equals(inB.rgb),
    "control: the placeholder and the two icons are three pictures");
check(placeholder.icons === null && !placeholder.wants, "a document naming no provider has no store and is asked for nothing");

const first = await draw(doc("lab:lamp", { provider: P }));
check(first.rgb.equals(placeholder.rgb) && first.out.stdout.includes('@@ICON {"want":"lab:lamp"}'),
    "an icon not fetched yet draws the placeholder and is named");
check(await first.icons.want(first.out.stdout) === true && asked.length === 1 && asked[0].url === `${P}lab:lamp.a8`
    && asked[0].init.redirect === "error" && asked[0].init.credentials === "omit",
    `it is fetched as <provider><name>.a8, redirects refused (${JSON.stringify(asked)})`);
const second = await draw(doc("lab:lamp", { provider: P }));
check(second.rgb.equals(inA.rgb) && !second.wants, "and then draws what the same bytes inline draw");
check(first.icons.want(first.out.stdout) === null && asked.length === 1, "an icon held is not fetched again");

/* One instance, two providers serving one name: each document draws its own. */
const other = await draw(doc("lab:lamp", { provider: Q }));
await other.icons.want(other.out.stdout);
const inst = await resident(module_, { env });
function frame(text, ...more) {
    const icons = iconsOf(text, fetcher);
    inst.files.set("doc.lumi.json", enc.encode(text));
    icons.lend(inst.files);
    inst.files.set("cmd", enc.encode([...ARGS, ...icons.args, ...more].join("\0")));
    return Buffer.from(inst.call().files.get(FRAME) ?? []);
}
const a1 = frame(doc("lab:lamp", { provider: P }));
const b1 = frame(doc("lab:lamp", { provider: Q }), "--resume");
const a2 = frame(doc("lab:lamp", { provider: P }), "--resume");
check(a1.equals(inA.rgb) && b1.equals(inB.rgb) && a2.equals(inA.rgb), "two providers' icons of one name stay apart in one instance");

/* What is no icon: never drawn, and only the network's failure is ever asked for again (not at once). */
served.set(`${P}lab:big.a8`, lvimg(A8, 49, 49));
served.set(`${P}lab:colour.a8`, lvimg(RGB565, 24, 24));
served.set(`${P}lab:down.a8`, "down");
for (const [name, arrives, why] of [["lab:gone", false, "a 404"], ["lab:big", false, "a 49 x 49 image"],
    ["lab:colour", true, "an RGB565 image"], ["lab:down", false, "a network error"]]) {
    const text = doc(name, { provider: P });
    const was = await draw(text), n = asked.length;
    const arrived = await was.icons.want(was.out.stdout);
    const now = await draw(text);
    const again = now.wants ? now.icons.want(now.out.stdout) : null;
    check(arrived === arrives && now.rgb.equals(placeholder.rgb) && again === null && asked.length === n + 1,
        `${why} draws the placeholder and is asked for once (${asked.length - n})`);
    if (name === "lab:colour") check(/not an A8/.test(now.out.stderr), `and the renderer says why (${now.out.stderr.trim()})`);
}

/* Names the provider is never asked for: one the build carries, one outside lumilang.schema.json's icon_name. */
const n0 = asked.length;
const built = await draw(doc("mdi:lightbulb", { provider: P })), odd = await draw(doc("Lamp Icon", { provider: P }));
check(!built.wants && !built.rgb.equals(placeholder.rgb) && built.rgb.equals((await draw(doc("mdi:lightbulb"))).rgb),
    "a compiled icon is drawn from the build, provider or not");
check(!odd.wants && odd.rgb.equals(placeholder.rgb) && asked.length === n0, "a name outside the schema's is not asked for");
check(iconsOf(doc("x", { provider: "https://icons.test/a" }), fetcher) === null
    && iconsOf(doc("x", { provider: "ftp://icons.test/a/" }), fetcher) === null
    && iconsOf('{"provider"', fetcher) === null, "a provider that is no http(s) prefix ending in / is no provider");

/* panel.js: the placeholder, then the icon on a later frame, built once as far as the server is told. */
const R = "https://icons.test/c/";
served.set(`${R}lab:lamp.a8`, lampA);
const sent = [];
const transport = { connect: async (o) => { transport.on = o; o.onConnect(); }, close() {},
    publish: (leaf, text) => { sent.push({ leaf, text }); return true; } };
const panel = await startPanel({ module: module_, transport, id: "12345678", display: GEO, env, fetcher });
transport.on.onMessage("lumilang/doc", doc("lab:lamp", { provider: R }));
const p1 = Buffer.from((await panel.frame(1000))?.rgb ?? []);   // copied: a frame's pixels live until the next call
let p2 = null;
for (let i = 0; i < 200 && !p2; i++) {
    await new Promise((r) => setTimeout(r, 5));
    p2 = await panel.frame(33);
}
check(p1.equals(placeholder.rgb) && !!p2 && Buffer.from(p2.rgb).equals(inA.rgb),
    "panel.js draws the placeholder, then the icon once it is fetched");
check(await panel.frame(33) === null && sent.filter((m) => m.leaf === "lumilang/report").length === 1,
    "and reports one build, then idles");
panel.close();

console.log(fail.length ? `\n${fail.length} FAILED` : "\na provider's icons are drawn, and nothing else is");
process.exitCode = fail.length ? 1 : 0;
