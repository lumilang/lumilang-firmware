/* The metered renderer: the plain renderer's pixels, the same counts on
 * every run, and widget draws that add up to the scope they sit in.
 *
 *   node tools/websim/test_meter.js [--json] [render.meter.wasm]
 *
 * --json prints each calibration scenario's counts instead of checking;
 * tools/wasmsim/metercal.py reads it.
 *
 * @req MEA-3
 */
import { readFileSync, existsSync } from "node:fs";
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

/* A scenario's document, its state and the retarget, from its example. */
function scenario(s) {
    const dir = join(ROOT, "lumilang", "examples", s.example);
    const read = (f) => readFileSync(join(dir, f), "utf8");
    const state = JSON.parse(read(`${s.example}.state.json`));
    let patch = typeof s.again === "string" ? JSON.parse(read(s.again)) : s.again;
    if (Array.isArray(patch)) patch = patch[0];
    return { doc: read(`${s.example}.lumi.json`), state: JSON.stringify(state),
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
        if (i) a.push("--resume");
        inst.files.set("cmd", enc.encode(a.join("\0")));
        const call = () => inst.call();
        const { result, meter: m } = meter ? meter.measure(call) : { result: call(), meter: null };
        seq.push({ code: result.code, stdout: result.stdout, rgb: result.files.get(`f-${CAL.size}.rgb`), m });
    }
    return seq;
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
    const last = m1[m1.length - 1];
    const nodes = (last.stdout.match(/^@@W /gm) || []).length;
    const drawn = last.m.widgets.reduce((n, w) => n + w.draw, 0);
    const unmapped = last.m.widgets.filter((w) => !(w.node >= 0 && w.node < nodes));
    // LVGL's bottom and sys layers are drawn but never dumped.
    check(last.m.widgets.length > nodes / 2 && unmapped.length <= 2,
          `drawn widgets map to the ${nodes} @@W lines (${unmapped.length} unmapped: LVGL's own layers)`);
    check(drawn === last.m.scopes.lv_obj_redraw,
          `widget draws sum to the lv_obj_redraw scope (${drawn.toLocaleString()})`);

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
