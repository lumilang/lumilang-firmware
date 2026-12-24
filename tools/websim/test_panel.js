/* panel.js over a fake transport: it announces as mqtt_link.c does, reports
 * watch-launcher built, emits each button's verb as test_tap.mjs expects and a
 * checked tap as one valued emit, puts the last document back after a refused
 * one, and its will is the board's. A frame is the RGBA a cold render's RGB
 * is, and only what changed: null when idle, the pressed area after a tap.
 * A new document goes into the live tree, so a scrolled list stays put.
 * Moves faster than frames coalesce, so a drag is where the finger is at lift.
 * A server's theme reaches the renderer, survives a cold frame and clears.
 * g.time.* follows the browser's clock each minute, in dn/config/time's zone once one is given.
 *
 *   node tools/websim/test_panel.js [render.wasm]
 *
 * @req WEB-17
 * @req HA-1
 * @req HA-2
 * @req UI-61
 * @req UI-46
 * @req UI-89
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { resident, timeGlobals } from "./wasi.js";
import { startPanel, viewport, WILL } from "./panel.js";
import { checkMessage, derive, toThemeMessage } from "@lumilang/theme";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
if (process.argv.includes("--help") || process.argv.includes("-h")) {
    console.log("usage: node tools/websim/test_panel.js [render.wasm]\n"
        + "Drives panel.js over a fake transport: announce, render report, one emit per tap (a checked one valued),\n"
        + "a refused document reverted, a server's theme applied and cleared, and the last will published when the transport drops.");
    process.exit(0);
}
const wasm = resolve(process.argv[2]
    || (existsSync(join(HERE, "build", "sim", "render.wasm"))
        ? join(HERE, "build", "sim", "render.wasm")
        : join(ROOT, "tools", "wasmsim", "build", "render.wasm")));
if (!existsSync(wasm)) {
    console.error(`test_panel: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
    process.exit(2);
}

const fail = [];
function check(ok, what) {
    console.log(`${ok ? "ok  " : "FAIL"} ${what}`);
    if (!ok) fail.push(what);
}

/* A broker in miniature: what was published, and the will it holds until a drop. */
function fakeTransport() {
    const t = { sent: [], will: null, handlers: null };
    t.connect = async (o) => { t.will = o.will; t.handlers = o; o.onConnect(); };
    t.publish = (leaf, text, how) => { t.sent.push({ leaf, text, ...how }); return true; };
    t.close = () => { t.will = null; };
    t.drop = () => { if (t.will) t.sent.push({ leaf: t.will.leaf, text: t.will.payload, qos: t.will.qos, retain: t.will.retain }); };
    t.send = (leaf, text) => t.handlers.onMessage(leaf, text);
    t.take = (leaf) => { const got = t.sent.filter((m) => m.leaf === leaf); t.sent = t.sent.filter((m) => m.leaf !== leaf); return got; };
    return t;
}

const src = (p) => readFileSync(join(ROOT, p), "utf8");
const link = src("plugin/plugins/mqtt-link/mqtt_link.c");
const boardWill = link.match(/#define MQTT_LINK_WILL "([^"]*)"/)?.[1];
/* The comma: announce_channel() appends its own field with snprintf(s_announce + n, ...). */
const announceFormat = link.slice(link.indexOf("snprintf(s_announce,"));
const boardKeys = [...announceFormat.slice(0, announceFormat.indexOf(");")).matchAll(/\\"(\w+)\\":/g)].map((match) => match[1]);

const EX = join(ROOT, "lumilang", "examples", "watch-launcher");
const DOC = readFileSync(join(EX, "watch-launcher.lumi.json"), "utf8");
const STATE = readFileSync(join(EX, "watch-launcher.state.json"), "utf8");
const VERBS = JSON.parse(STATE).verbs;
const GEO = { w: 240, h: 240, dpi: 188, shape: "round" };
const module = await WebAssembly.compile(readFileSync(wasm));

check(JSON.stringify(viewport({ innerWidth: 800.6, innerHeight: 480 }))
    === JSON.stringify({ w: 800, h: 480, dpi: 96, shape: "rect" }), "viewport() is the window in CSS pixels at 96 dpi");

const t = fakeTransport();
const panel = await startPanel({ module, transport: t, id: "12345678", fw: "test+fw", display: GEO,
    env: ["LUMILANG_THEME=hearth-dark"] });

check(t.sent.map((m) => m.leaf).join() === "announce,status" && t.sent.every((m) => m.qos === 1 && m.retain),
    "announce, then status, both retained at QoS 1");
const ann = JSON.parse(t.take("announce")[0].text);
check(t.take("status")[0]?.text === "online", "status is online on connect");
check(boardKeys.length > 5 && JSON.stringify(Object.keys(ann))
    === JSON.stringify([...boardKeys.filter((k) => k !== "board" && k !== "ident"), "virtual"]),
    `announce keys are mqtt_link.c's, board and the key-only ident left out, plus virtual (${Object.keys(ann).join(",")})`);
check(JSON.stringify(ann.display) === JSON.stringify({ ...GEO, touch: true, color: "rgb565" })
    && ann.virtual === true && ann.id === "12345678" && ann.fw === "test+fw", "announce carries the chosen display and virtual: true");
check(ann.caps.includes("mdi") && ann.caps.includes("theme"), `caps are the build's, theme included (${ann.caps})`);

t.send("lumilang/doc", DOC);
t.send("lumilang/state", STATE);
const first = await panel.frame(1000);
check(first !== null && first.dirty.join() === `0,0,${GEO.w},${GEO.h}`, `the first frame draws all of it (${first?.dirty})`);
const firstRgb = first && Buffer.from(first.rgb);
check(await panel.frame(16) === null, "an idle frame draws nothing");
const built = t.take("lumilang/report").map((m) => JSON.parse(m.text));
check(built.length === 1 && built[0].t === "built" && built[0].id === "watch_launcher" && built[0].nodes > 0,
    `the render report says built (${JSON.stringify(built)})`);

/* Where the buttons are, from the frame just drawn; the probe is a cold render to compare pixels with. */
const tree = panel.tree(), widgets = Object.fromEntries(tree.map((w) => [w.name, w]));
const probe = await resident(module, { env: ["LUMILANG_THEME=hearth-dark"] });
probe.files.set("doc.lumi.json", new TextEncoder().encode(DOC));
probe.files.set("cmd", new TextEncoder().encode(["--size", "240x240", "--dpi", "188", "--shape", "round",
    "--nav", "gesture", "--scale", "1", "--tick", "1000", "--seed", "1", "--doc", "/doc.lumi.json",
    "--state", STATE, "--raw", "/f"].join("\0")));
const probed = probe.call();
check(JSON.stringify(tree) === JSON.stringify(String(probed.stdout).split("\n")
    .filter((l) => l.startsWith("@@W ")).map((l) => JSON.parse(l.slice(4)))), "tree() is the cold render's tree");
check(firstRgb?.equals(probed.files.get(`f-${GEO.w}x${GEO.h}.rgb`)), "its RGBA is a cold render's RGB, pixel for pixel");

for (const [i, want] of VERBS.entries()) {
    const w = widgets[`app_${i}`];
    if (!w) { check(false, `app_${i} is on the glass`); continue; }
    const x = w.x + w.w / 2, y = w.y + w.h / 2;
    panel.touch(x, y, true);
    panel.touch(x, y, false);
    const pressed = await panel.frame(50);
    await panel.frame(200);
    if (i === 0) check(pressed && pressed.dirty[2] * pressed.dirty[3] < GEO.w * GEO.h,
        `a press redraws only its area (${pressed?.dirty})`);
    const got = t.take("lumilang/emit").map((m) => JSON.parse(m.text));
    check(got.length === 1 && got[0].v === want && got[0].doc === "watch_launcher",
        `tap on app_${i} emits ${JSON.stringify(got)} (want ${want})`);
}

/* @req PLG-92 - a checked tap asks for !checked in one emit, not a plain one and then a valued one. */
t.send("lumilang/doc", JSON.stringify({ lumilang: 1, root: { type: "row", id: "lamp", width: "fill", height: "fill",
    checked: { $: "on" }, on: { tap: "lamp.set" } } }));
t.send("lumilang/state", JSON.stringify({ on: 0 }));
await panel.frame(1000);
t.take("lumilang/report");
panel.touch(GEO.w / 2, GEO.h / 2, true);
panel.touch(GEO.w / 2, GEO.h / 2, false);
await panel.frame(50);
await panel.frame(200);
const lamp = t.take("lumilang/emit").map((m) => JSON.parse(m.text));
check(lamp.length === 1 && lamp[0].v === "lamp.set" && lamp[0].from === "lamp" && lamp[0].value === 1,
    `one tap on a checked node is one valued emit (${JSON.stringify(lamp)})`);

t.send("lumilang/doc", "{");
await panel.frame(33);
const refused = t.take("lumilang/report").map((m) => JSON.parse(m.text));
check(refused.length === 1 && refused[0].t === "refused" && refused[0].what === "doc", `a broken document is refused (${JSON.stringify(refused)})`);
check(await panel.frame(1000) === null && t.take("lumilang/report").length === 0 && panel.tree().some((n) => n.name === "lamp"),
    "and the last one stays on the glass, the refusal left standing");

/* @req HA-2 - a list a finger scrolled keeps its first visible item across a new document with one appended. */
const list = (n) => JSON.stringify({ lumilang: 1, id: "scroll", root: { type: "col", id: "list", width: "fill", height: "fill",
    scroll: "y", children: [...Array(n).keys()].map((k) => ({ type: "box", id: `i_${k}`, width: "fill", height: "12mm",
        style: { "background-color": "surface-1" }, on: { tap: `item.${k}` } })) } });
function firstShown() {
    const nodes = panel.tree(), box = nodes.find((n) => n.name === "list");
    const shown = nodes.filter((n) => n.name?.startsWith("i_") && n.y + n.h > box.y + 1).sort((a, b) => a.y - b.y)[0];
    return shown && `${shown.name}@${shown.y - box.y}`;
}
t.send("lumilang/doc", list(20));
await panel.frame(1000);
for (let i = 0; i <= 10; i++) panel.touch(GEO.w / 2, 200 - i * 12, true);
panel.touch(GEO.w / 2, 80, false);
for (let i = 0; i < 40; i++) await panel.frame(66);
const before = firstShown();
t.send("lumilang/doc", list(21));
await panel.frame(16);
check(before && !before.endsWith("@0") && firstShown() === before, `a scrolled list survives a new document (${before} -> ${firstShown()})`);
t.take("lumilang/report");
t.take("lumilang/emit");
t.send("lumilang/patch", "[1]");
check(JSON.parse(t.take("lumilang/report")[0]?.text ?? "{}").what === "patch", "a patch that is not an object is refused");

/* @req PLG-151 - each sender's values on dn/lumilang/state/<name> stand beside the state, a patch and a new document. */
const GARDEN = JSON.stringify({ lumilang: 1, id: "garden", root: { type: "col", width: "fill", height: "fill",
    children: [["level", "{level}"], ["temp", "{garden.temp}"], ["rain", "{roof.rain}"]].map(([id, text]) => ({ type: "label", id, text })) } });
const senders = fakeTransport(), garden = await startPanel({ module, transport: senders, id: "garden", display: GEO });
async function reads(want, what) {
    await garden.frame(50);
    const nodes = garden.tree(), got = ["level", "temp", "rain"].map((id) => nodes.find((node) => node.name === id)?.text || "-").join();
    check(got === want, `${what} (${got}, want ${want})`);
}
senders.send("lumilang/state/garden", '{"temp":21}');
senders.send("lumilang/doc", GARDEN);
senders.send("lumilang/state", '{"level":40}');
senders.send("lumilang/state/roof", '{"rain":3}');
await reads("40,21,3", "two senders and the state fill one document, whichever came first");
senders.send("lumilang/state/garden", '{"temp":22}');
await reads("40,22,3", "a sender replaces its own values alone");
senders.send("lumilang/state", '{"level":50}');
senders.send("lumilang/patch", '{"level":60}');
senders.send("lumilang/doc", GARDEN + " ");
await reads("60,22,3", "a state, a patch and a new document keep every sender's values");
senders.take("lumilang/report");
for (const [name, text] of [["g", "{}"], ["Roof", "{}"], ["a".repeat(17), "{}"], ["garden", JSON.stringify({ temp: "x".repeat(2048) })], ["garden", "[1]"]])
    senders.send(`lumilang/state/${name}`, text);
for (let place = 0; place < 7; place++) senders.send(`lumilang/state/room_${place}`, '{"on":1}');
const whys = senders.take("lumilang/report").map((sent) => JSON.parse(sent.text)).map((report) => `${report.what}:${report.why}`).join(" ");
check(whys === `state/g:name state/Roof:name state/${"a".repeat(17)}:name state/garden:too_large state/garden:parse state/room_6:too_many`,
    `a bad name, a long message, no object and a ninth sender are refused by name (${whys})`);
senders.send("lumilang/state/roof", "");
await garden.frame(50);
check(!String(garden.tree().find((node) => node.name === "rain")?.text ?? "").includes("3"), "an empty message removes a sender's values");
await reads("60,22," + (garden.tree().find((node) => node.name === "rain")?.text || "-"), "and leaves the others");
garden.close();

/* @req WEB-17 - pointer moves faster than frames coalesce as the board's do: the drag is where the finger is at lift. */
const SPIN = JSON.stringify({ lumilang: 1, id: "spin", root: { type: "box", id: "stage", width: "fill", height: "fill",
    drag: { mode: "relative", slop: "1mm", x: { set: "yaw", min: -3600, max: 3600, step: 1, direction: "to-right", travel: "100mm" } },
    children: [{ type: "label", id: "yaw", text: "{yaw}" }] } });
async function spin(perFrame) {   // 180 px in 12 frames, `perFrame` moves each
    const sp = await startPanel({ module, transport: fakeTransport(), id: "spin", display: GEO });
    sp.receive("lumilang/doc", SPIN);
    await sp.frame(1000);
    const yaw = () => sp.tree().find((n) => n.name === "yaw")?.text;
    sp.touch(30, 120, true);
    await sp.frame(16);
    for (let i = 1; i <= 12 * perFrame; i++) {
        sp.touch(30 + i * 15 / perFrame, 120, true);
        if (i % perFrame === 0) await sp.frame(16);
    }
    const lift = yaw();
    sp.touch(210, 120, false);
    for (let i = 0; i < 20; i++) await sp.frame(16);
    sp.close();
    return [lift, yaw()];
}
const finger = await spin(1), three = await spin(3);
check(!!finger[0] && three.join() === finger.join(),
    `three moves a frame drag as the latest of them would, at lift and after it (${three}; one a frame: ${finger})`);

/* @req UI-61 - dn/lumilang/theme goes to the renderer as lumilang_remote.c hands it to the core; what it did goes up retained. */
const rgbOf = (f) => f && Buffer.from(f.rgb);
t.send("lumilang/state", "");
const plainRgb = rgbOf(await panel.frame(1000));   // cold, so the scroll above is gone
t.send("lumilang/theme", JSON.stringify({ seed: "#03a9f4", mode: "dark", colors: { "surface-1": "#1c1c1c", bg: "#111111" } }));
const themedRgb = rgbOf(await panel.frame(33));
const said = t.take("lumilang/theme");
check(themedRgb !== null, "a theme redraws the glass");
check(said.length === 1 && said[0].retain && !JSON.parse(said[0].text).error, `and what it did goes up retained (${said[0]?.text})`);
t.send("lumilang/theme", `${"[".repeat(200)}${"]".repeat(200)}`);
await panel.frame(33);
const deep = t.take("lumilang/report").map((m) => JSON.parse(m.text));
check(deep.length === 1 && deep[0].what === "theme" && t.take("lumilang/theme").length === 0, `a theme the renderer exits on is refused (${JSON.stringify(deep)})`);
const rebootRgb = rgbOf(await panel.frame(1000));
check(!!themedRgb && !!rebootRgb?.equals(themedRgb), "and the next instance boots on the last theme it took");
t.send("lumilang/theme", "");
const clearedRgb = rgbOf(await panel.frame(33));
check(!!plainRgb && !!clearedRgb?.equals(plainRgb) && t.take("lumilang/theme").length === 1, "a cleared retain puts the panel's own theme back");
t.send("lumilang/theme", "not json");
check(JSON.parse(t.take("lumilang/report")[0]?.text ?? "{}").why === "parse" && await panel.frame(33) === null
    && t.take("lumilang/theme").length === 0, "a theme that is not JSON is refused before the renderer sees it");

/* @req UI-46 - the renderer reports what lumilang-theme says it will, for a message lumilang-theme writes and for one it refuses. */
const panelTheme = (msg) => derive({ direction: "hearth", seed: msg.seed, mode: msg.mode, overrides: msg.colors });
for (const msg of [toThemeMessage({ seed: "#e0398f", direction: "signal", mode: "light" }),
    toThemeMessage({ seed: "#03a9f4", mode: "dark", overrides: { bg: "#111111", muted: "#444444" } }),
    { seed: "blue", mode: "dark", colors: { sky: "#000000", fg: "#fff" }, dir: "lumen" }]) {
    t.send("lumilang/theme", JSON.stringify(msg));
    await panel.frame(33);
    const got = JSON.parse(t.take("lumilang/theme")[0]?.text ?? "{}");
    const took = checkMessage(msg), want = panelTheme(took);
    const same = got.theme === want.theme && JSON.stringify(got.walked) === JSON.stringify(want.walked)
        && JSON.stringify(got.refused) === JSON.stringify(took.refused);
    check(same, `lumilang-theme predicts the report: ${JSON.stringify(got)} vs ${JSON.stringify({ ...want, tokens: undefined, refused: took.refused })}`);
}
t.send("lumilang/theme", "");
await panel.frame(33);
t.take("lumilang/theme");

/* @req UI-89 - g.time.* as panel_globals.c feeds it, from the browser's clock: one redraw a minute, none between. */
const at = new Date(Date.UTC(2026, 9, 6, 7, 41, 5));   // 09:41 in Berlin, 16:41 in Tokyo, a Tuesday
const berlin = timeGlobals(at, "Europe/Berlin");
check(JSON.stringify(berlin) === JSON.stringify({ "g.time.year": 2026, "g.time.month": 10, "g.time.day": 6,
    "g.time.weekday": 2, "g.time.hour": 9, "g.time.minute": 41, "g.time.valid": 1 }), `timeGlobals() in a zone (${JSON.stringify(berlin)})`);
check(timeGlobals(at, "Nowhere/Atlantis")["g.time.hour"] === at.getHours(), "an unknown zone is the browser's own");
/* A board's display.color picks the renderer's format: the e-paper board's is its own frame (--color epd), black and white. */
const et = fakeTransport();
const epd = await startPanel({ module, transport: et, id: "epd", display: { w: 400, h: 300, dpi: 119, shape: "rect", color: "bwr" } });
et.send("lumilang/doc", DOC);
et.send("lumilang/state", STATE);
const ef = await epd.frame(1000);
const levels = ef && new Set(Buffer.from(ef.rgb).filter((_, i) => i % 4 !== 3));
check(JSON.parse(et.take("announce")[0].text).display.color === "mono" && levels?.size === 2 && levels.has(0) && levels.has(255),
    `an e-paper board's panel announces mono and draws only black and white (${levels && [...levels].slice(0, 4)})`);
/* UI-97: the e-paper board is white paper whatever a server's theme says, and reports the dark it ignored. */
const paper = (f) => !!f && Buffer.from(f.rgb).filter((v, i) => i % 3 === 0 && v === 255).length * 2 > f.w * f.h;
const wasPaper = paper(ef);   // a frame views the module's memory, which the next call may grow and detach
et.send("lumilang/theme", JSON.stringify({ seed: "#03a9f4", mode: "dark" }));
const darkFrame = await epd.frame(33);   // null: nothing to redraw, the paper stayed
check(wasPaper && (darkFrame === null || paper(darkFrame)) && JSON.parse(et.take("lumilang/theme")[0]?.text ?? "{}").ignored === "dark",
    "and is white paper, also under a dark theme, which it reports ignored");
/* UI-96: a grey the document draws reaches the glass as ink or paper, cut where the board's frame packer cuts. */
et.send("lumilang/doc", JSON.stringify({ lumilang: 1, id: "greys", root: { type: "row", id: "greys", width: "fill", height: "fill", children: [
    { type: "box", id: "light", width: "fill", height: "fill", style: { "background-color": "#b4b4b4" } },
    { type: "box", id: "dark", width: "fill", height: "fill", style: { "background-color": "#505050" } }] } }));
const greyFrame = await epd.frame(1000);
const greys = greyFrame && new Set(Buffer.from(greyFrame.rgb).filter((_, i) => i % 3 === 0));
const half = greyFrame && Buffer.from(greyFrame.rgb)[3 * (50 * greyFrame.w + greyFrame.w - 20)];
check(greys?.size === 2 && greys.has(0) && greys.has(255) && half === 0,
    `a grey on an e-paper glass is ink or paper (${greys && [...greys].slice(0, 5)}, the dark half ${half})`);
epd.close();

let now = at;
const ct = fakeTransport();
const clockPanel = await startPanel({ module, transport: ct, id: "clock", display: { w: 160, h: 80, dpi: 96, shape: "rect" },
    clock: () => now });
ct.send("config/time", JSON.stringify({ tz: "Europe/Berlin", posix: "CET-1CEST,M3.5.0,M10.5.0/3" }));
ct.send("lumilang/doc", JSON.stringify({ lumilang: 1, id: "clock", globals: { "g.time.hour": 0, "g.time.minute": 0 },
    root: { type: "row", width: "fill", height: "fill", children: [{ type: "label", id: "hh", text: "{g.time.hour}" },
        { type: "label", id: "mm", text: "{g.time.minute}" }] } }));
const shownTime = () => clockPanel.tree().filter((n) => n.name === "hh" || n.name === "mm").map((n) => n.text).join(":");
await clockPanel.frame(1000);
check(shownTime() === "9:41", `a cold frame shows the browser's time (${shownTime()})`);
now = new Date(at.getTime() + 30000);
check(await clockPanel.frame(16) === null && shownTime() === "9:41", "within the minute nothing redraws");
now = new Date(at.getTime() + 60000);
check(await clockPanel.frame(16) !== null && shownTime() === "9:42", `the next minute redraws the live tree (${shownTime()})`);
ct.send("config/time", JSON.stringify({ tz: "Asia/Tokyo", posix: "JST-9" }));
check(await clockPanel.frame(16) !== null && shownTime() === "16:42", `dn/config/time's zone moves it (${shownTime()})`);
clockPanel.close();

check(boardWill === "offline" && t.will?.leaf === "status" && t.will.payload === boardWill && t.will.qos === 1 && t.will.retain,
    `the transport holds the board's will (${JSON.stringify(t.will)})`);
t.drop();
const status = t.take("status");
check(status.length === 1 && status[0].text === boardWill && status[0].retain, "a dropped transport leaves offline retained");
check(WILL.payload === boardWill, "WILL is mqtt_link.c's MQTT_LINK_WILL");
panel.close();

console.log(fail.length ? `\n${fail.length} FAILED` : "\nthe browser panel says what the board says");
process.exitCode = fail.length ? 1 : 0;
