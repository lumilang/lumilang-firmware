/* The standing instance, held against the cold boot it replaces.
 *
 * docs/ renders every frame through one instance of render.wasm
 * (`lumilang_frame`) instead of one process per frame (`_start`). The frame is
 * supposed to be the same frame: `lumilang_frame()` opens the display, sets the
 * clock back to zero and builds the tree exactly as a process does, so a
 * documentation page keeps showing what a device shows from cold.
 *
 * Nothing else would notice if it stopped being true. A renderer that drifts
 * after a few hundred frames - a timer holding an absolute timestamp, a hook
 * that went with a deleted display, a static that says it already ran - draws
 * a plausible screen, and only a comparison against the boot it claims to
 * reproduce catches it. So: every example, every frame, byte for byte.
 *
 *   node tools/websim/test_resident.js [--frames N] [--density 1|2] [--examples a,b | --all] [--bench] [render.wasm]
 *
 * Default: the examples in lumilang/examples/representative.json; CI names its own with --examples (CI-12).
 *
 * --density 2 checks the same at twice the pixels; --bench refuses it, a d=2
 * timing not being a panel's.
 *
 * @req WEB-7
 */
import { readFileSync, existsSync, readdirSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { run, resident } from "./wasi.js";
import { hasAmbientMotion, hasLoopingLook } from "./ambient.js";
import { assemble, resolve as resolveUse } from "../../lumilang-tools/packages/lumilangcheck/lumilanglib.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const args = process.argv.slice(2);
const fi = args.indexOf("--frames");
const FRAMES = fi >= 0 ? Number(args[fi + 1]) : 150;
const di = args.indexOf("--density");
const ei = args.indexOf("--examples");
const DENSITY = di >= 0 ? Number(args[di + 1]) : 1;
const MODULE = DENSITY === 2 ? "render-2x.wasm" : "render.wasm";   /* render.wasm refuses --density */
const wasm = resolve(args.filter((a, i) => !a.startsWith("--") && i !== fi + 1 && i !== di + 1 && i !== ei + 1)[0]
    || (existsSync(join(HERE, "build", "sim", MODULE))
        ? join(HERE, "build", "sim", MODULE)
        : join(ROOT, "tools", "wasmsim", "build", MODULE)));

function refuse(what, how) {
    console.error(`test_resident: ${what}\n  ${how}`);
    process.exit(2);
}

if (DENSITY !== 1 && DENSITY !== 2) refuse(`--density ${args[di + 1]}`, "1 or 2");
if (DENSITY !== 1 && args.includes("--bench"))
    refuse("--bench at --density 2", "a d=2 frame time is not a panel's; bench at d=1");

if (!existsSync(wasm))
    refuse(`no renderer at ${wasm}`,
           "build one: python3 tools/wasmsim/wasmsim.py build");

const module_ = await WebAssembly.compile(readFileSync(wasm));
const EXAMPLES = join(ROOT, "lumilang", "examples");
const env = ["LUMILANG_THEME=hearth-dark"];
const enc = new TextEncoder();

/* The page's own loop: 30fps, replayed through a 4-second boot sweep
 * (docs/src/components/LumiLangScreen.jsx). FRAMES of it is several cycles,
 * which is the point - a first frame that matches proves nothing about the
 * hundredth. */
const STEP_MS = 33, BOOT_MS = 4000;

const fail = [];
const check = (ok, msg) => {
    if (!ok) fail.push(msg);
    console.log(`${ok ? "ok  " : "FAIL"} ${msg}`);
};

function argvFor(doc, state, size, tick) {
    const a = ["--size", size, "--dpi", "150", "--shape", "rect",
        "--nav", "gesture", "--scale", "1", ...(DENSITY === 2 ? ["--density", "2"] : []), "--tick", String(tick),
        "--seed", "1", "--no-tree", "--partial",
        "--doc", "/doc.lumi.json", "--raw", "/f"];
    if (state) a.push("--state", state);
    return a;
}

const device = (size) => size.split("x").map((n) => Number(n) * DENSITY).join("x");
const frameOf = (files, size) => files.get(`f-${device(size)}.rgb`);

function differs(a, b) {
    if (!a || !b) return "no frame";
    if (a.length !== b.length) return `${a.length} bytes vs ${b.length}`;
    let n = 0, first = -1;
    for (let i = 0; i < a.length; i++) {
        if (a[i] === b[i]) continue;
        n++;
        if (first < 0) first = i;
    }
    return n ? `${n} bytes differ, first at pixel ${Math.floor(first / 3)}` : null;
}

/* A document with `use` is drawn as the panel receives it, inlined (docs/src/examples.js);
 * unresolved, the renderer draws one placeholder and compares nothing. @req WEB-10 */
const LIB = join(ROOT, "lumilang", "lib");
const readJson = (p) => JSON.parse(readFileSync(p, "utf8"));
const LIBS = readdirSync(LIB).filter((d) => existsSync(join(LIB, d, "library.json")))
    .map((d) => assemble(readJson(join(LIB, d, "library.json")), Object.fromEntries(
        readdirSync(join(LIB, d, "components"))
            .map((f) => [f.slice(0, -".json".length), readJson(join(LIB, d, "components", f))]))));

function inlined(name, path) {
    const doc = readJson(path);
    if (!("use" in doc)) return readFileSync(path);
    const r = resolveUse(doc, LIBS);
    if (r.problems.length)
        refuse(`${name}: its use does not resolve`, r.problems.map((f) => f.message).join("; "));
    return Buffer.from(JSON.stringify(r.doc));
}

const ONLY = args.includes("--all") ? null
    : new Set(ei >= 0 ? args[ei + 1].split(/\s+|,/).filter(Boolean) : readJson(join(EXAMPLES, "representative.json")).examples);
const docs = readdirSync(EXAMPLES)
    .filter((d) => !ONLY || ONLY.has(d))
    .filter((d) => existsSync(join(EXAMPLES, d, `${d}.lumi.json`)))
    .map((d) => ({
        name: d,
        doc: inlined(d, join(EXAMPLES, d, `${d}.lumi.json`)),
        state: existsSync(join(EXAMPLES, d, `${d}.state.json`))
            ? readFileSync(join(EXAMPLES, d, `${d}.state.json`), "utf8").trim() : null,
    }));
check(docs.length > 0, `${docs.length} examples to render`);

/* -------------------------------------------- a frame is the cold frame --- */

const SIZE = "320x240";
/* Frames the engine draws differently the second time (lumilang-engine#17), every one of the FRAMES. Held to the exact list:
 * another difference, or one that is gone, fails, and an entry goes with the fault. */
const KNOWN = DENSITY === 1 && FRAMES === 150 ? {
    aquarium: [
        "at tick 3762, 480 bytes differ, first at pixel 38512",
        "at tick 3795, 202 bytes differ, first at pixel 41772",
        "at tick 3828, 108 bytes differ, first at pixel 56170",
        "at tick 3861, 108 bytes differ, first at pixel 56170",
        "at tick 3894, 108 bytes differ, first at pixel 56170",
    ],
    camper_van: ["at tick 3234, 4 bytes differ, first at pixel 62698"],
} : {};
// A loop counts from when its look came on: the first call here, the boot there.
for (const ex of docs.filter((e) => !hasLoopingLook(e.doc))) {
    const inst = await resident(module_, { env, files: new Map() });
    const known = KNOWN[ex.name] ?? [];
    const found = [];
    for (let i = 0; i < FRAMES && (known.length || !found.length); i++) {
        const tick = (i * STEP_MS) % BOOT_MS;
        const argv = argvFor(ex.doc, ex.state, SIZE, tick);

        inst.files.set("doc.lumi.json", ex.doc);
        inst.files.set("cmd", enc.encode(argv.join("\0")));
        inst.files.delete(`f-${device(SIZE)}.rgb`);
        const warm = inst.call();

        const cold = await run(module_, { args: ["render", ...argv], env,
            files: new Map([["doc.lumi.json", ex.doc]]) });

        let bad = differs(frameOf(warm.files, SIZE), frameOf(cold.files, SIZE));
        if (!bad && warm.code !== cold.code) bad = `exit ${warm.code} vs ${cold.code}`;
        if (bad) found.push(`at tick ${tick}, ${bad}`);
    }
    const same = found.join("\n") === known.join("\n");
    check(same, `${ex.name}: ${FRAMES} resident frames are the cold frames`
        + (same ? (known.length ? ` but for the ${known.length} of lumilang-engine#17` : "")
            : known.length ? ` but for the ${known.length} of lumilang-engine#17 - found: ${found.join("; ") || "none, remove its KNOWN entry"}`
                : ` - ${found[0]}`));
}

/* ------------------------------------- and so is a second geometry's ---- */

/* One process, two displays: the same question one instance asks of two
 * frames, asked of the command line this page's renderer still is. The
 * router's hook is registered on the display and a second `--size` deletes
 * that display, which is how this check earned its place. */
const MULTI = ["320x240", "480x320"];

/* At d=2 a second display in one process still differs by a few pixels on an icon's
 * edge (open on #1189); no d=2 host draws two geometries in one process. */
if (DENSITY === 2) console.log("SKIP a second geometry in one process: open at --density 2 (#1189)");
for (const ex of DENSITY === 2 ? [] : docs) {
    const both = await run(module_, {
        args: ["render", ...argvFor(ex.doc, ex.state, MULTI.join(","), 1000)],
        env, files: new Map([["doc.lumi.json", ex.doc]]),
    });
    let bad = null;
    for (const size of MULTI) {
        const alone = await run(module_, {
            args: ["render", ...argvFor(ex.doc, ex.state, size, 1000)],
            env, files: new Map([["doc.lumi.json", ex.doc]]),
        });
        bad = bad || differs(frameOf(both.files, size), frameOf(alone.files, size));
    }
    check(!bad, `${ex.name}: ${MULTI.join(" then ")} in one process`
        + `${bad ? ` - ${bad}` : ""}`);
}

/* ------------------------------------------ and a resumed frame settles --- */

/* `--resume` is the other frame this module can draw: the tree stays up and
 * the clock goes on, so a `state` transition has a value to ease from. Where
 * it ends is the thing to hold it to - an eased value lands where a boot
 * would have put it. `hasAmbientMotion` (ambient.js) excludes documents
 * whose content never settles, so "after the transition" is not a moment
 * they have.
 *
 * The check that would notice if resuming silently stopped resuming - a
 * mode nothing asserts is a mode that has already drifted. */

for (const ex of docs.filter((e) => !hasAmbientMotion(e.doc))) {
    const inst = await resident(module_, { env, files: new Map() });
    const first = argvFor(ex.doc, ex.state, SIZE, 1000);
    inst.files.set("doc.lumi.json", ex.doc);
    inst.files.set("cmd", enc.encode(first.join("\0")));
    inst.call();

    /* The same state again, resumed, with a second of clock: whatever was
     * eased has arrived by then (the schema caps a transition at 1000 ms). */
    inst.files.set("cmd", enc.encode([...first, "--resume"].join("\0")));
    inst.files.delete(`f-${device(SIZE)}.rgb`);
    const resumed = inst.call();

    const cold = await run(module_, { args: ["render", ...first], env,
        files: new Map([["doc.lumi.json", ex.doc]]) });

    const bad = differs(frameOf(resumed.files, SIZE), frameOf(cold.files, SIZE));
    check(!bad, `${ex.name}: a resumed frame settles where a boot lands`
        + `${bad ? ` - ${bad}` : ""}`);
}

console.log(fail.length ? `\n${fail.length} FAILED:\n  ${fail.join("\n  ")}`
    : `\nall checks passed (${docs.length} examples, ${FRAMES} frames each)`);
process.exitCode = fail.length ? 1 : 0;

/* ------------------------------------------------------- what it saves --- */

/* Not a check - a timing is a machine's and this one runs on whatever CI
 * happens to be. It is here so the figures in
 * benchmarks/lumilang-docs-resident-renderer.yml can be re-derived rather than
 * remembered, with the same frames the checks above compared. */
if (args.includes("--bench")) {
    const N = 300, DROP = 20;                  /* JIT warm-up, dropped */
    const p50 = (v) => v.sort((a, b) => a - b)[v.length >> 1];
    console.log(`\np50 ms/frame at ${SIZE}, ${N - DROP} frames after ${DROP} `
        + `of warm-up, node ${process.versions.node}:`);
    for (const ex of docs) {
        const t50 = {};
        for (const mode of ["cold", "resident"]) {
            const inst = mode === "resident"
                ? await resident(module_, { env, files: new Map() }) : null;
            const ms = [];
            for (let i = 0; i < N; i++) {
                const argv = argvFor(ex.doc, ex.state, SIZE, (i * STEP_MS) % BOOT_MS);
                const t = performance.now();
                if (inst) {
                    inst.files.set("doc.lumi.json", ex.doc);
                    inst.files.set("cmd", enc.encode(argv.join("\0")));
                    inst.call();
                } else {
                    await run(module_, { args: ["render", ...argv], env,
                        files: new Map([["doc.lumi.json", ex.doc]]) });
                }
                ms.push(performance.now() - t);
            }
            t50[mode] = p50(ms.slice(DROP));
        }
        console.log(`  ${ex.name.padEnd(14)} per frame ${t50.cold.toFixed(2)}`
            + `   one instance ${t50.resident.toFixed(2)}`);
    }
}
