/* The metered renderer: the plain renderer's pixels, the same counts on
 * every run, widget draws that add up to the scope they sit in, and a count
 * per second that does not depend on how often the page draws.
 *
 *   node tools/websim/test_meter.js [--json] [render.meter.wasm]
 *
 * --json prints each calibration scenario's counts instead of checking;
 * tools/wasmsim/metercal.py reads it.
 *
 * @req MEA-3
 */
import { readFileSync, existsSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { run, resident } from "./wasi.js";
import { createMeter } from "./meter.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const args = process.argv.slice(2);
const JSON_OUT = args.includes("--json");
const found = [join(HERE, "build", "sim"), join(ROOT, "tools", "wasmsim", "build")]
    .map((d) => join(d, "render.meter.wasm")).find(existsSync);
const metered = resolve(args.find((a) => !a.startsWith("--")) || found || "render.meter.wasm");
const plain = join(dirname(metered), "render.wasm");
for (const p of [metered, plain]) {
    if (!existsSync(p)) {
        console.error(`test_meter: no module at ${p}\n  python3 tools/websim/mkwebsim.py --no-ref32`);
        process.exit(2);
    }
}

const CAL = JSON.parse(readFileSync(join(ROOT, "tools", "wasmsim", "meter-calibration.json"), "utf8"));
const modM = await WebAssembly.compile(readFileSync(metered));
const modP = await WebAssembly.compile(readFileSync(plain));
const env = ["LUMILANG_THEME=hearth-dark"];
const enc = new TextEncoder();

const fail = [];
const check = (ok, msg) => {
    if (!ok) fail.push(msg);
    console.log(`${ok ? "ok  " : "FAIL"} ${msg}`);
};

/* A document with its `use` inlined as the product sends it (lumilang/libdoc.py), which a records-only module needs. */
function resolved(path) {
    const code = "import sys; sys.path.insert(0, sys.argv[1]); import libdoc; sys.stdout.write(libdoc.resolved_text(sys.argv[2]))";
    const done = spawnSync("python3", ["-c", code, join(ROOT, "lumilang"), path], { encoding: "utf8", maxBuffer: 64 * 1024 * 1024 });
    if (done.status !== 0) throw new Error(`libdoc could not resolve ${path}: ${done.stderr}`);
    return done.stdout;
}

/* A scenario's document, its state and the retarget, from its example. */
function scenario(s) {
    const dir = join(ROOT, "lumilang", "examples", s.example);
    const read = (f) => readFileSync(join(dir, f), "utf8");
    const state = JSON.parse(read(`${s.example}.state.json`));
    let patch = typeof s.again === "string" ? JSON.parse(read(s.again)) : s.again;
    if (Array.isArray(patch)) patch = patch[0];
    return { doc: resolved(join(dir, `${s.example}.lumi.json`)), state: JSON.stringify(state),
             again: JSON.stringify({ ...state, ...patch }) };
}

const geometry = ["--size", CAL.size, "--dpi", "150", "--shape", "rect", "--partial"];

/* The callgrind bracket, cold: one retarget plus `bracket_ms` of frames. */
async function bracket(s) {
    const sc = scenario(s);
    const meter = createMeter(modM);
    const argv = ["render", ...geometry, "--no-tree", "--doc", "/doc.lumi.json",
                  "--state", sc.state, "--again-state", sc.again,
                  "--bracket-ms", String(CAL.bracket_ms)];
    const out = await run(modM, {
        args: argv, env, files: new Map([["doc.lumi.json", enc.encode(sc.doc)]]), meter });
    return { code: out.code, argv, doc: sc.doc, ...meter.read() };
}

/* `n` resumed frames of `dt` ms on one instance, as the docs page draws. */
async function frames(mod, s, n, dt, tree) {
    const sc = scenario(s);
    const meter = createMeter(mod);
    const inst = await resident(mod, { env, meter });
    inst.files.set("doc.lumi.json", enc.encode(sc.doc));
    const seq = [];
    for (let i = 0; i < n; i++) {
        const a = [...geometry, "--tick", String(dt), "--doc", "/doc.lumi.json",
                   "--raw", "/f", "--state", i < n / 2 ? sc.state : sc.again];
        if (!tree) a.push("--no-tree");
        if (i) a.push("--resume", "--same-doc");
        inst.files.set("cmd", enc.encode(a.join("\0")));
        const call = () => inst.call();
        const { result, meter: m } = meter ? meter.measure(call) : { result: call(), meter: null };
        seq.push({ code: result.code, stdout: result.stdout, rgb: result.files.get(`f-${CAL.size}.rgb`), m });
    }
    return seq;
}

/* A frame's work as the docs page counts it: the timers and LumiLang's frame, less the flush, which on a board is DMA. */
const frameWork = (sc) => sc.lv_timer_handler + sc.lumilang_refresh_now - sc.flush_cb;

/* The docs page's count per second (LumiLangScreen.jsx) over `ms` of resumed
 * frames `dt` apart, sunburst fed a new `levels` every 240 ms as its page is. */
async function perSecond(dt, ms = 3000) {
    const dir = join(ROOT, "lumilang", "examples", "sunburst");
    const levels = JSON.parse(readFileSync(join(dir, "sunburst.sequence.json"), "utf8"));
    const meter = createMeter(modM);
    const inst = await resident(modM, { env, meter });
    inst.files.set("doc.lumi.json", enc.encode(resolved(join(dir, "sunburst.lumi.json"))));
    let work = 0, prev = null;
    for (let t = 0; t < ms; t += dt) {
        const state = JSON.stringify(levels[Math.floor(t / 240) % levels.length]);
        const a = [...geometry, "--board-loop", "--tick", String(t ? dt : 1), "--doc", "/doc.lumi.json",
                   "--raw", "/f", "--no-tree", "--state", state];
        if (t) a.push("--resume", "--same-doc");
        inst.files.set("cmd", enc.encode(a.join("\0")));
        const sc = meter.measure(() => inst.call()).meter.scopes;
        if (t) work += frameWork(sc) + (state !== prev ? sc.lumilang_patch : 0);
        prev = state;
    }
    return work * 1000 / (ms - dt);
}

async function checks() {
    for (const s of CAL.scenarios) {
        const [a, b] = [await bracket(s), await bracket(s)];
        check(a.code === 0 && a.scopes.tick_bracket > 0,
              `${s.name}: bracket ran, ${a.scopes.tick_bracket.toLocaleString()} instructions`);
        check(JSON.stringify(a) === JSON.stringify(b), `${s.name}: two cold runs count identically`);
    }

    const s0 = CAL.scenarios.find((s) => s.name === "espresso");
    const [m1, m2, p] = [await frames(modM, s0, 20, 33, true), await frames(modM, s0, 20, 33, true),
                         await frames(modP, s0, 20, 33, true)];
    check(m1.every((f, i) => f.code === 0 && p[i].code === 0 && Buffer.compare(f.rgb, p[i].rgb) === 0),
          "20 resumed frames: metered and plain modules draw identical pixels");
    check(JSON.stringify(m1.map((f) => f.m)) === JSON.stringify(m2.map((f) => f.m)),
          "20 resumed frames: per-frame, per-scope and per-widget counts identical across instances");
    const [first, last] = [m1[0], m1[m1.length - 1]];
    const nodes = (first.stdout.match(/^@@W /gm) || []).length;
    const drawn = last.m.widgets.reduce((n, w) => n + w.draw, 0);
    // The first frame draws every widget; a resumed one only what it repaints. LVGL's bottom and sys layers are drawn but never dumped.
    const unmapped = first.m.widgets.filter((w) => !(w.node >= 0 && w.node < nodes));
    check(first.m.widgets.length > nodes / 2 && unmapped.length <= 2,
          `the first frame's ${first.m.widgets.length} drawn widgets map to its ${nodes} @@W lines (${unmapped.length} unmapped: LVGL's own layers)`);
    // A records-only module (tree_draw) draws its records outside lv_obj_redraw too, where it owns the refresh.
    const records = createMeter(modM).names.includes("tree_draw");
    check(drawn === last.m.drawn && (records || drawn === last.m.scopes.lv_obj_redraw),
          `widget draws sum to the ${records ? "outermost lv_obj_redraw and tree_draw scopes" : "lv_obj_redraw scope"} (${drawn.toLocaleString()})`);
    check(first.m.drawn > 0 && frameWork(first.m.scopes) >= first.m.drawn,
          `the first frame's work holds its draws (${frameWork(first.m.scopes).toLocaleString()} >= ${first.m.drawn.toLocaleString()})`);

    // Each divides the 240 ms feed, so every frame rate sees the same readings at the same moments.
    const rates = [await perSecond(16), await perSecond(48), await perSecond(120)];
    check(Math.max(...rates) / Math.min(...rates) < 1.1,
          `sunburst at the board's cadence whatever the frame rate: ${rates.map((r) => (r / 1e6).toFixed(0)).join(" / ")} M/s at 16 / 48 / 120 ms frames`);

    console.log(fail.length ? `\n${fail.length} failed` : "\nall passed");
}

if (JSON_OUT) {
    const out = {};
    for (const s of CAL.scenarios) out[s.name] = await bracket(s);
    console.log(JSON.stringify(out));
} else {
    await checks();
    process.exitCode = fail.length ? 1 : 0;
}
