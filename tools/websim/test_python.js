/* The virtual panel runs a Python app: panel.js announces `python`, Scarf Hare (plugin/plugins/scarf-hare, its
 * document and its script) plays frame by frame, and a tap
 * jumps: the emit goes upstream and the score label moves. Then a script follows a `pressed` key, as SPEC "Hold to
 * act" writes it: one verb when the finger lands, one when it lifts or the control's page is left. Last, a script
 * fails a MicroPython check: it alone stops, with no trap, and the next app's script runs (PLG-136). A document that
 * carries a `script` itself is shown and runs none of it.
 *
 *   node tools/websim/test_python.js [render.wasm]
 *
 * @req PLG-103 @req PLG-130 @req UI-196 @req PLG-136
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

const app = join(ROOT, "plugin", "plugins", "scarf-hare");
const manifest = JSON.parse(readFileSync(join(app, "plugin.json"), "utf8"));
const ofApp = (name) => readFileSync(join(app, name), "utf8");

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

panel.app(ofApp(manifest.document), ofApp(manifest.script));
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
check(after === "0", `a tap jumps: the score label moves to "0" (${JSON.stringify(after)})`);
check(sent.some((m) => m.leaf === "lumilang/emit" && JSON.parse(m.text).v === "jump"), "and the jump goes upstream");
await run(60);
const each = (performance.now() - started) / frames;
console.log(`frames: ${frames}, ${each.toFixed(2)} ms each in this V8 (renderer and script together)`);

/* The control is the top 80 px of the screen; the finger slides off it before the first lift. */
const intercom = { lumilang: 1, id: "intercom", root: { type: "col", width: "fill", height: "fill", children: [
    { type: "col", hidden: "{page != 0}", width: "fill", height: "hug", children: [
        { type: "col", id: "talk", width: "fill", height: 80, drag: { pressed: "talking" },
            children: [{ type: "label", text: "Hold to talk" }] }] }] } };
const follow = [
    "import lumilang",
    "talking = False",
    "def follow():",
    "    global talking",
    "    held = lumilang.get('talking') == 1",
    "    if held != talking:",
    "        talking = held",
    "        lumilang.emit('talk.start' if held else 'talk.stop')",
    "lumilang.every(50, follow)",
].join("\n");
panel.app(JSON.stringify(intercom), follow);
await run(10);
const talkVerbs = () => sent.filter((m) => m.leaf === "lumilang/emit").map((m) => JSON.parse(m.text).v).filter((v) => v.startsWith("talk.")).join(" ");
const finger = async (x, y, down) => { panel.touch(x, y, down); await run(30); };
await finger(160, 40, true);
check(talkVerbs() === "talk.start", `a finger held 1 s says start once (${talkVerbs()})`);
await finger(160, 200, true);
check(talkVerbs() === "talk.start", `and nothing more when it slides off the control (${talkVerbs()})`);
await finger(160, 200, false);
check(talkVerbs() === "talk.start talk.stop", `the lift says stop (${talkVerbs()})`);
await finger(160, 40, true);
panel.receive("lumilang/patch", JSON.stringify({ page: 1 }));
await run(10);
check(talkVerbs() === "talk.start talk.stop talk.start talk.stop", `leaving the control's page says stop with the finger still down (${talkVerbs()})`);
await finger(160, 40, false);
check(talkVerbs() === "talk.start talk.stop talk.start talk.stop", `and the lift after it says nothing (${talkVerbs()})`);

// super() over a tuple of classes fails MicroPython v1.29's own check at py/objtype.c:1358.
const scripted = { lumilang: 1, id: "scripted", root: { type: "label", id: "word", text: "{word}" } };
const runs = (script) => panel.app(JSON.stringify(scripted), script);
const word = () => panel.tree().find((w) => w.name === "word")?.text;
let trapped = "";
try {
    runs("super((object,), 1).x\n");
    await run(2);
    runs("lumilang.set(word='after')\n");
    await run(2);
} catch (error) {
    trapped = String(error);
}
check(!trapped && word() === "after", `a failed MicroPython check stops its script alone: the next one runs (${trapped || JSON.stringify(word())})`);

panel.receive("lumilang/doc", JSON.stringify({ ...scripted, id: "design", script: "lumilang.set(word='ran')\n" }));
panel.receive("lumilang/state", JSON.stringify({ word: "shown" }));
await run(5);
check(word() === "shown", `a design's own script is not run, and the design is shown (${JSON.stringify(word())})`);
if (fail.length) {
    console.log(`test_python: ${fail.length} failed`);
    process.exit(1);
}
console.log("test_python: ok");
