/* A --density 2 frame carries no figure that claims to be a panel's.
 *
 * At d=2 the frame is 4x the pixels and the faces 2x, so render-2x.wasm leaves
 * out the renderer's heap (`@@LUMILANG heap_*`), pool (`@@MEM`), expression compiles
 * (`@@EXPRS`, `@@EXPRREF`) and theme timing (`@@THEME host_us`) rather than print them
 * wrong; at d=1 it prints every one. It is also current: a g.uptime example turns at d=2. render.wasm and its metered twin (MEA-3)
 * are built without LUMILANG_DENSITY and refuse --density 2.
 *
 *   node tools/websim/test_density.js [render.meter.wasm]   (render.wasm, render-2x.wasm beside it)  @req WEB-20
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { run, resident } from "./wasi.js";
import { createMeter } from "./meter.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const args = process.argv.slice(2);
const found = [join(HERE, "build", "sim"), join(ROOT, "tools", "wasmsim", "build")]
    .map((d) => join(d, "render.meter.wasm")).find(existsSync);
const metered = resolve(args[0] || found || "render.meter.wasm");
const plain = join(dirname(metered), "render.wasm");
const twiceWasm = join(dirname(metered), "render-2x.wasm");
for (const p of [metered, plain, twiceWasm]) {
    if (!existsSync(p)) {
        console.error(`test_density: no ${p}\n  build: python3 tools/websim/mkwebsim.py`);
        process.exit(2);
    }
}
const one = await WebAssembly.compile(readFileSync(plain));
const mod = await WebAssembly.compile(readFileSync(twiceWasm));
const meterMod = await WebAssembly.compile(readFileSync(metered));

const ex = join(ROOT, "lumilang", "examples", "espresso");
const doc = readFileSync(join(ex, "espresso.lumi.json"));
const state = readFileSync(join(ex, "espresso.state.json"), "utf8");
const theme = JSON.stringify({ seed: "#03a9f4", mode: "dark" });
const argv = (d) => ["--size", "320x240", "--dpi", "167", ...(d === 2 ? ["--density", "2"] : []), "--no-tree",
    "--doc", "/doc.lumi.json", "--state", state, "--expr-ref", "x",
    "--theme-msg", theme, "--raw", "/f"];

const fail = [];
const check = (ok, msg) => { if (!ok) fail.push(msg); console.log(`${ok ? "ok  " : "FAIL"} ${msg}`); };

/* The figures, by tag and field: what d=1 must print and d=2 must not. */
function figures(stdout) {
    const seen = new Set();
    for (const line of stdout.split("\n")) {
        const m = line.match(/^@@(\w+) (.*)$/);
        if (!m) continue;
        if (["MEM", "EXPRS", "EXPRREF", "REDRAW"].includes(m[1])) seen.add(`@@${m[1]}`);
        for (const f of ["heap_peak", "heap_live", "host_us", "build_us"])
            if (m[2].includes(`"${f}"`)) seen.add(`@@${m[1]} ${f}`);
    }
    return seen;
}
const WANT = ["@@MEM", "@@EXPRS", "@@EXPRREF", "@@LUMILANG heap_peak", "@@LUMILANG heap_live", "@@THEME host_us"];

const files = () => new Map([["doc.lumi.json", doc]]);
for (const d of [1, 2]) {
    const out = await run(mod, { args: ["render", ...argv(d)], env: [], files: files() });
    check(out.code === 0 && out.files.get(d === 1 ? "f-320x240.rgb" : "f-640x480.rgb"), `d=${d} draws`);
    const seen = figures(out.stdout);
    if (d === 1) check(WANT.every((w) => seen.has(w)), `d=1 prints ${WANT.join(", ")} (missing: ${WANT.filter((w) => !seen.has(w)).join(", ") || "none"})`);
    else check(seen.size === 0, `d=2 prints none of them (found: ${[...seen].join(", ") || "none"})`);
}

/* render.wasm is built without LUMILANG_DENSITY: --density is not its flag. */
const refusal = await run(one, { args: ["render", ...argv(2)], env: [], files: files() });
check(refusal.code === 2 && !refusal.files.has("f-640x480.rgb"), `render.wasm refuses --density 2 (exit ${refusal.code})`);

/* The resident path, which the virtual panel and websim use. */
const inst = await resident(mod, { env: [], files: files() });
const enc = new TextEncoder();
for (const d of [2, 1]) {
    inst.files.set("cmd", enc.encode(argv(d).join("\0")));
    const seen = figures(inst.call().stdout);
    check(d === 1 ? WANT.every((w) => seen.has(w)) : seen.size === 0,
          `resident d=${d} after d=${3 - d}: ${d === 1 ? "all" : "none"} of the figures`);
}

/* MEA-3: the metered twin is built without LUMILANG_DENSITY, so it refuses a d=2 frame and still counts a d=1 one;
 * render-2x.wasm is unmetered (createMeter is null), so a page reads a panel's counts from the twin at d=1. */
const mrefusal = await run(meterMod, { args: ["render", ...argv(2)], env: [], files: files(), meter: createMeter(meterMod) });
check(mrefusal.code === 2 && !mrefusal.files.has("f-640x480.rgb"), `a metered cold d=2 frame is refused (exit ${mrefusal.code})`);
check(createMeter(mod) === null, "render-2x.wasm carries no meter, so nothing counts a d=2 frame as a panel's");
const meter = createMeter(meterMod);
const minst = await resident(meterMod, { env: [], files: files(), meter });
minst.files.set("cmd", enc.encode(argv(1).join("\0")));
const counted = meter.measure(() => minst.call()).meter.total;
check(counted > 0, `a metered d=1 frame still counts (${counted} wasm instructions)`);

/* The module is the published one, not a copy of the sources: render-2x.wasm is built once per runner and parked
 * between jobs (CI-12), so a stale one answers every check above exactly as a fresh one does. A document driven by
 * g.uptime must turn at d=2 as it does at d=1, and the 2x module must ignore no property the 1x module reads.
 * Both once failed: a 2x module predating g.uptime drew every tick alike and warned "'cache' on a shapes is not read". */
{
    const radar = join(ROOT, "lumilang", "examples", "instrument_radar");
    const rdoc = readFileSync(join(radar, "instrument_radar.lumi.json"));
    const rstate = readFileSync(join(radar, "instrument_radar.state.json"), "utf8");
    const cold = async (m, d, tick) => {
        const a = ["render", "--size", "320x240", "--dpi", "150", "--shape", "rect", "--nav", "gesture", "--scale", "1",
            ...(d === 2 ? ["--density", "2"] : []), "--tick", String(tick), "--seed", "1", "--no-tree",
            "--doc", "/doc.lumi.json", "--state", rstate, "--raw", "/f"];
        const o = await run(m, { args: a, env: ["LUMILANG_THEME=hearth-dark"], files: new Map([["doc.lumi.json", rdoc]]) });
        const line = o.stdout.split("\n").find((l) => l.startsWith("@@LUMILANG ") && l.includes("ignored_props"));
        const ignored = line ? JSON.stringify(JSON.parse(line.slice("@@LUMILANG ".length)).ignored_props ?? []) : "no report";
        return { frame: o.files.get(`f-${320 * d}x${240 * d}.rgb`), ignored };
    };
    const [a1, b1, a2, b2] = [await cold(one, 1, 1000), await cold(one, 1, 2000), await cold(mod, 2, 1000), await cold(mod, 2, 2000)];
    const moved = (x, y) => !!x.frame && !!y.frame && Buffer.compare(Buffer.from(x.frame), Buffer.from(y.frame)) !== 0;
    check(moved(a1, b1), "instrument_radar (g.uptime) turns between tick 1000 and 2000 at d=1");
    check(moved(a2, b2), "instrument_radar (g.uptime) turns between tick 1000 and 2000 at d=2: render-2x.wasm is current");
    check(a2.ignored === a1.ignored && a2.ignored !== "no report",
          `render-2x.wasm ignores what render.wasm ignores on instrument_radar (2x ${a2.ignored}, 1x ${a1.ignored})`);
}

process.exitCode = fail.length ? 1 : 0;
