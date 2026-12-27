/* Drive bench/index.html in headless Chrome, one fresh browser per (arch, n), and print one JSON line each.
 *   node tools/websim/bench/run.mjs [--arch A,B,C] [--n 0,1,10,50,100,200,500] [--cpu 6] [--js-heap-mb 256]
 *                                   [--no-trap-handler] [--viewport 1280x900] [--q "&only=button"] [--page surfaces.html]
 * Process memory is read from /proc for every Chrome process under the browser (renderer, GPU, utility). */
import { createServer } from "node:http";
import { readFileSync, readdirSync, existsSync, statSync } from "node:fs";
import { join, resolve, dirname, extname } from "node:path";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..");                     // tools/websim: wasi.js, lumilang-widget.js
const puppeteer = createRequire(join(process.env.NODE_PATH || "", "x"))("puppeteer-core");
const opt = (k, d) => { const i = process.argv.indexOf(`--${k}`); return i >= 0 ? process.argv[i + 1] : d; };
const flag = (k) => process.argv.includes(`--${k}`);
const ARCHS = opt("arch", "A,B,C").split(","), NS = opt("n", "0,1,10,50,100,200,500").split(",").map(Number);
const CPU = Number(opt("cpu", 1)), HEAP = opt("js-heap-mb", null), [VW, VH] = opt("viewport", "1280x900").split("x").map(Number);
const SIM = resolve(opt("sim", join(ROOT, "build", "sim")));   // mkwebsim's output: render.wasm
if (!existsSync(join(SIM, "render.wasm"))) {
    console.error(`bench: no ${SIM}/render.wasm\n  python3 tools/websim/mkwebsim.py --no-build tools/websim/build/sim`);
    process.exit(2);
}
// &noctx draws through the same module with its section lumilang.contexts under another name, so contexts.js finds none
const NOCTX = "/render-noctx.wasm", unnamed = (module) => { module.write("-", module.lastIndexOf("lumilang.contexts")); return module; };
const LR = resolve(ROOT, "..", "..", "lumilang", "examples", "living_room");
const ALIAS = { "/render.wasm": join(SIM, "render.wasm"), [NOCTX]: join(SIM, "render.wasm"),
    "/bench/docs/living_room.lumi.json": join(LR, "living_room.lumi.json"),
    "/bench/docs/living_room.state.json": join(LR, "living_room.state.json") };

const TYPES = { ".js": "text/javascript", ".mjs": "text/javascript", ".html": "text/html", ".json": "application/json", ".wasm": "application/wasm" };
const server = createServer((req, res) => {
    const path = decodeURIComponent(new URL(req.url, "http://x").pathname);
    const p = ALIAS[path] ?? join(ROOT, path);
    if (!(ALIAS[path] || p.startsWith(ROOT)) || !existsSync(p) || !statSync(p).isFile()) { res.writeHead(404).end(); return; }
    // cross-origin isolated, so measureUserAgentSpecificMemory() answers
    res.writeHead(200, { "content-type": TYPES[extname(p)] || "application/octet-stream",
        "cross-origin-opener-policy": "same-origin", "cross-origin-embedder-policy": "require-corp" });
    res.end(path === NOCTX ? unnamed(readFileSync(p)) : readFileSync(p));
});
await new Promise((r) => server.listen(0, "127.0.0.1", r));
const base = `http://127.0.0.1:${server.address().port}/bench/${opt("page", "index.html")}`;

function procTree(root) {
    const kids = new Map();
    for (const d of readdirSync("/proc").filter((x) => /^\d+$/.test(x))) {
        try {
            const ppid = Number(readFileSync(`/proc/${d}/stat`, "utf8").split(") ")[1].split(" ")[1]);
            (kids.get(ppid) ?? kids.set(ppid, []).get(ppid)).push(Number(d));
        } catch { /* gone */ }
    }
    const out = [], todo = [root];
    while (todo.length) { const p = todo.pop(); out.push(p); todo.push(...(kids.get(p) || [])); }
    return out;
}

function memOf(pid) {
    try {
        const kb = (txt, k) => Number((txt.match(new RegExp(`^${k}:\\s+(\\d+)`, "m")) || [0, 0])[1]);
        const st = readFileSync(`/proc/${pid}/status`, "utf8"), sm = readFileSync(`/proc/${pid}/smaps_rollup`, "utf8");
        const type = (readFileSync(`/proc/${pid}/cmdline`, "utf8").match(/--type=([\w-]+)/) || [0, "browser"])[1];
        return { type, rss: kb(st, "VmRSS"), vsz: kb(st, "VmSize"), priv: kb(sm, "Private_Clean") + kb(sm, "Private_Dirty") };
    } catch { return null; }
}

for (const arch of ARCHS) for (const n of NS) {
    const args = ["--no-sandbox", "--enable-precise-memory-info"];
    const js = [];
    if (HEAP) js.push(`--max-old-space-size=${HEAP}`);
    if (flag("no-trap-handler")) args.push("--disable-features=WebAssemblyTrapHandler");   // bounds checks, no guard regions
    if (js.length) args.push(`--js-flags=${js.join(" ")}`);
    const browser = await puppeteer.launch({ executablePath: process.env.CHROME, args, defaultViewport: { width: VW, height: VH }, protocolTimeout: 900000 });
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", (e) => errors.push(e.message));
    page.on("console", (m) => m.type() === "error" && errors.push(m.text()));
    const cdp = await page.createCDPSession();
    await cdp.send("Performance.enable");
    if (CPU > 1) await cdp.send("Emulation.setCPUThrottlingRate", { rate: CPU });
    const t0 = Date.now();
    let R;
    try {
        await page.goto(`${base}?arch=${arch}&mode=${arch}&n=${n}${opt('q', '')}`, { timeout: 300000 });
        await page.waitForFunction(() => window.RESULT, { timeout: Number(opt("timeout-s", 300)) * 1000, polling: 200 });
        R = await page.evaluate(() => window.RESULT);
    } catch (e) {
        R = { arch, n, error: `driver: ${e.message.split("\n")[0]}` };
    }
    R.wall_ms = Date.now() - t0;
    try {
        await cdp.send("HeapProfiler.collectGarbage");
        const m = Object.fromEntries((await cdp.send("Performance.getMetrics")).metrics.map((x) => [x.name, x.value]));
        R.js_heap_used = m.JSHeapUsedSize;
        R.js_heap_total = m.JSHeapTotalSize;
        R.dom = await cdp.send("Memory.getDOMCounters");
    } catch (e) { R.cdp_error = e.message; }
    const procs = procTree(browser.process().pid).map(memOf).filter(Boolean);
    const sum = (f, k) => procs.filter(f).reduce((a, p) => a + p[k], 0);
    const isR = (p) => p.type === "renderer";
    R.renderer_rss_kb = sum(isR, "rss");
    R.renderer_priv_kb = sum(isR, "priv");
    R.renderer_vsz_gb = +(sum(isR, "vsz") / 1048576).toFixed(1);
    R.all_rss_kb = sum(() => true, "rss");
    R.all_priv_kb = sum(() => true, "priv");
    if (errors.length) R.page_errors = errors.slice(0, 3);
    console.log(JSON.stringify({ cpu: CPU, ...R }));
    await browser.close();
}
server.close();
