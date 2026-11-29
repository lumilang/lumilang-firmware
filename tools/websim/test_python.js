/* The virtual panel runs a document's script: panel.js announces `python`, Flappy (plugin/plugins/flappy, its
 * document with its script joined as plugc.py's python_app_bytes() joins them) plays frame by frame, and a tap
 * flaps: the emit goes upstream and the score label moves. Then a script fails a MicroPython check: it alone
 * stops, with no trap, and the next document's script runs (PLG-136).
 *
 *   node tools/websim/test_python.js [render.wasm]
 *
 * @req PLG-103 @req PLG-136
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { startPanel } from "./panel.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const wasm = resolve(process.argv[2] || join(HERE, "build", "sim", "render.wasm"));
if (!existsSync(wasm)) {
    console.error(`test_python: no renderer at ${wasm}\n  build one: python3 tools/websim/mkwebsim.py`);
    process.exit(2);
}

const fail = [];
function check(ok, what) {
    console.log(`${ok ? "ok  " : "FAIL"} ${what}`);
    if (!ok) fail.push(what);
}

const app = join(ROOT, "plugin", "plugins", "flappy");
const manifest = JSON.parse(readFileSync(join(app, "plugin.json"), "utf8"));
const flappy = JSON.parse(readFileSync(join(app, manifest.document), "utf8"));
flappy.script = readFileSync(join(app, manifest.script), "utf8");

const sent = [];
const transport = {
    connect: async (o) => o.onConnect(),
    publish: (leaf, text) => { sent.push({ leaf, text }); return true; },
    close: () => {},
};
const module = await WebAssembly.compile(readFileSync(wasm));
const panel = await startPanel({ module, transport, id: "virtual-python", fw: "test+fw",
    display: { w: 320, h: 240, dpi: 160, shape: "rect" } });
const announce = JSON.parse(sent.find((m) => m.leaf === "announce").text);
check(announce.caps.includes("python"), `the announce names python (${announce.caps.join(",")})`);

panel.receive("lumilang/doc", JSON.stringify(flappy));
const score = () => panel.tree().find((w) => w.name === "score")?.text;
const started = performance.now();
let frames = 0;
const run = async (count) => { for (let i = 0; i < count; i++, frames++) await panel.frame(33); };
await panel.frame(33);
await run(30);
const before = score();
check(before === "", `the game plays itself first: the score label is empty (${JSON.stringify(before)})`);
panel.touch(160, 120, true);
await run(3);
panel.touch(160, 120, false);
await run(10);
const after = score();
check(after === "0", `a tap flaps: the score label moves to "0" (${JSON.stringify(after)})`);
check(sent.some((m) => m.leaf === "lumilang/emit" && JSON.parse(m.text).v === "flap"), "and the flap goes upstream");
await run(60);
const each = (performance.now() - started) / frames;
console.log(`frames: ${frames}, ${each.toFixed(2)} ms each in this V8 (renderer and script together)`);

// super() over a tuple of classes fails MicroPython v1.27's own check at py/objtype.c:1358.
const scripted = (script) => JSON.stringify({ lumilang: 1, id: "scripted", script, root: { type: "label", id: "word", text: "{word}" } });
const word = () => panel.tree().find((w) => w.name === "word")?.text;
let trapped = "";
try {
    panel.receive("lumilang/doc", scripted("super((object,), 1).x\n"));
    await run(2);
    panel.receive("lumilang/doc", scripted("lumilang.set(word='after')\n"));
    await run(2);
} catch (error) {
    trapped = String(error);
}
check(!trapped && word() === "after", `a failed MicroPython check stops its script alone: the next one runs (${trapped || JSON.stringify(word())})`);
if (fail.length) {
    console.log(`test_python: ${fail.length} failed`);
    process.exit(1);
}
console.log("test_python: ok");
