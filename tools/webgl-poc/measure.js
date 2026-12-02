/* Drives page.js in headless Chrome ($CHROME, puppeteer-core): node measure.js SITE OUT. run.py calls it. */
const fs = require("fs"), http = require("http"), path = require("path"), os = require("os");
const puppeteer = require("puppeteer-core");

const [site, out] = process.argv.slice(2);
const TYPES = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm", ".json": "application/json" };
const server = http.createServer((request, response) => {
    const file = path.join(site, path.normalize(decodeURIComponent(new URL(request.url, "http://x").pathname)));
    fs.readFile(file.endsWith(path.sep) ? file + "index.html" : file, (failed, bytes) => {
        if (failed) { response.writeHead(404); return response.end(); }
        /* cross-origin isolation, for a 5 us performance.now() */
        response.writeHead(200, { "content-type": TYPES[path.extname(file)] || "text/html",
            "cross-origin-opener-policy": "same-origin", "cross-origin-embedder-policy": "require-corp" });
        response.end(bytes);
    });
});

const FRAMES = 200, WARMUP = 20, ROUNDS = 3, METERED_FRAMES = 60;
const SHOT_FRAMES = process.env.SHOT_FRAMES ? process.env.SHOT_FRAMES.split(",").map(Number) : [1, 15, 30, 45, 60, 75, 89];   /* a 4 degree step: 90 frames are one turn */
const PATHS = ["cpu-partial", "cpu-full", "webgl"];
/* a document's own paths and metered frames (documents.json), else the polygon proof of concept's */
const pathsOf = (info) => info.paths || PATHS;
const middle = (values) => [...values].sort((first, second) => first - second)[values.length >> 1];

/* Both paths' pictures and their difference; the CPU's picture does not depend on the antialiasing. */
async function pictures(page, name) {
    const compared = {};
    for (const antialias of [true, false])
        for (const frame of SHOT_FRAMES) {
            const { images, ...rest } = await page.evaluate((...values) => window.poc.compare(...values), name, frame, antialias);
            const tag = `${antialias ? "msaa" : "aliased"}-frame${frame}`;
            compared[tag] = rest;
            const files = { [`${name}-${tag}-webgl.png`]: images.webgl, [`${name}-${tag}-difference.png`]: images.difference };
            if (antialias) files[`${name}-frame${frame}-cpu.png`] = images.cpu;
            if (process.env.UNDERLAY) files[`${name}-${tag}-underlay.png`] = images.underlay;
            for (const [file, data] of Object.entries(files)) fs.writeFileSync(path.join(out, file), Buffer.from(data, "base64"));
        }
    return compared;
}

/* Interleaved rounds, so a busy minute on a shared node falls on every arm. */
async function timings(page, documents, report, per) {
    const runs = {};
    const arms = documents.flatMap((name) => pathsOf(per[name] || {}).flatMap((which) => [false, true].map((sync) => ({ name, which, sync }))));
    for (let round = 0; round < ROUNDS; round++)
        for (const { name, which, sync } of arms) {
            const timed = await page.evaluate((...values) => window.poc.time(...values), name, which, { frames: FRAMES, warmup: WARMUP, sync });
            (runs[`${name} ${which} ${sync}`] ||= []).push(timed);
        }
    for (const [key, timed] of Object.entries(runs)) {
        const [name, which, sync] = key.split(" ");
        const part = (field) => ({ median: middle(timed.map((one) => one[field].median)), p90: middle(timed.map((one) => one[field].p90)),
            rounds: timed.map((one) => one[field].median) });
        report.documents[name][sync === "true" ? "synced" : "time"][which] = { wasm: part("wasm"), present: part("present"), total: part("total"),
            parts: Object.fromEntries(Object.keys(timed[0].parts).map((step) => [step, middle(timed.map((one) => one.parts[step]))])),
            lastFrame: timed[0].lastFrame };
    }
}

(async () => {
    await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
    const browser = await puppeteer.launch({ executablePath: process.env.CHROME, protocolTimeout: 600000,
        args: ["--no-sandbox", "--use-angle=swiftshader", "--enable-unsafe-swiftshader", "--ignore-gpu-blocklist"] });
    const page = await browser.newPage();
    page.on("pageerror", (error) => { console.error("page:", error.message); process.exitCode = 1; });
    await page.goto(`http://127.0.0.1:${server.address().port}/`);
    await page.waitForFunction("window.poc", { timeout: 60000 });
    const documents = await page.evaluate("window.poc.documents");
    const per = await page.evaluate("window.poc.per");
    const report = { browser: await browser.version(), isolated: await page.evaluate("window.poc.isolated"),
        cpus: os.cpus().length, loadBefore: os.loadavg()[0], frames: FRAMES, rounds: ROUNDS, documents: {} };
    for (const name of documents) {
        const result = report.documents[name] = { compare: process.env.NO_COMPARE ? {} : await pictures(page, name), time: {}, synced: {}, instructions: {} };
        const press = (per[name] || {}).taps;
        if (press) result.taps = await page.evaluate((...values) => window.poc.taps(...values), name, press.frame, press.spacing, press.path);
        if (process.env.NO_INSTRUCTIONS) continue;
        for (const which of pathsOf(per[name] || {}))
            result.instructions[which] = await page.evaluate((...values) => window.poc.instructions(...values), name, which, (per[name] || {}).meteredFrames || METERED_FRAMES);
    }
    if (process.env.WALL_TIME) await timings(page, documents, report, per);   /* software GL: no figure of a GPU's speed */
    report.loadAfter = os.loadavg()[0];
    fs.writeFileSync(path.join(out, "report.json"), JSON.stringify(report, null, 1) + "\n");
    await browser.close();
    server.close();
})().catch((error) => { console.error(error); process.exit(1); });
