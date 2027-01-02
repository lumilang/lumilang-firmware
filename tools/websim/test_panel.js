/* panel.js over a fake transport: it announces as mqtt_link.c does, reports
 * watch-launcher built, emits each button's verb as test_tap.mjs expects and a
 * checked tap as one valued emit, puts the last document back after a refused
 * one, and its will is the board's. A frame is the RGBA a cold render's RGB
 * is, and only what changed: null when idle, the pressed area after a tap.
 * A new document goes into the live tree, so a scrolled list stays put.
 * Moves faster than frames coalesce, so a drag is where the finger is at lift.
 * A server's theme reaches the renderer, survives a cold frame and clears.
 * g.time.* follows the browser's clock each minute, in dn/config/time's zone once one is given.
 * Panels that take their frames by onFrame share one instance: each shows and says what it does alone, also after one stops it.
 *
 *   node tools/websim/test_panel.js [render.wasm]
 *
 * @req WEB-17
 * @req HA-1
 * @req HA-2
 * @req UI-61
 * @req UI-46
 * @req UI-89
 * @req WEB-23
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { resident, timeGlobals } from "./wasi.js";
import { Contexts } from "./contexts.js";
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

/* A page that shows through: nothing under the document, straight alpha, and what went away leaves no pixel behind. */
const st = fakeTransport();
const see = await startPanel({ module, transport: st, id: "see", display: { w: 200, h: 120, dpi: 119, shape: "rect", color: "argb8888" } });
const seen = new Uint8Array(200 * 120 * 4);
const shows = async () => {
    for (let k = 0; k < 4; k++) {
        const f = await see.frame(k ? 33 : 1000), [x, y, w, h] = f?.dirty ?? [0, 0, 0, 0];
        for (let r = y; r < y + h; r++) seen.set(f.rgba.subarray((r * 200 + x) * 4, (r * 200 + x + w) * 4), (r * 200 + x) * 4);
    }
    return [0, 1, 2, 3].map((k) => seen[(60 * 200 + 100) * 4 + k]).join();
};
st.send("lumilang/doc", JSON.stringify({ lumilang: 1, id: "see", root: { type: "box", width: "fill", height: "fill", children: [
    { type: "box", id: "tile", at: [50, 50], width: 80, height: 60, hidden: "{page >= 1}", style: { "background-color": "#ff0000", "border-radius": 12 } }] } }));
st.send("lumilang/state", JSON.stringify({ page: 0 }));
const there = await shows(), corner = seen[3], soft = [];
for (let i = 0; i < seen.length; i += 4) if (seen[i + 3] > 0 && seen[i + 3] < 255) soft.push(seen[i]);
st.send("lumilang/state", JSON.stringify({ page: 1 }));
await shows();
check(there === "255,0,0,255" && corner === 0 && soft.length > 0 && soft.every((red) => red > 240),
    `a see-through screen is clear where nothing is drawn, and its soft edges keep their colour (${there}, corner ${corner}, ${soft.length} soft, reddest least ${Math.min(...soft)})`);
check(seen.every((v, i) => i % 4 !== 3 || v === 0), "and a tile that went away leaves nothing behind");
see.close();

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

/* @req WEB-23 - the panels of a page that give onFrame share one instance and show what each would alone. */
const real = WebAssembly.instantiate;
let instances = 0, liftTraps = false;
/* Counts them, and stops one in the middle of a frame, by a trap or by leaving, where what it reads says so. */
WebAssembly.instantiate = async (compiled, imports) => {
    instances += 1;
    const wasi = imports.wasi_snapshot_preview1;
    let memory;
    const fd_read = (fd, vectors, count, out) => {
        const answer = wasi.fd_read(fd, vectors, count, out), view = new DataView(memory.buffer);
        let read = "";
        for (let i = 0; i < count; i++)
            read += Buffer.from(memory.buffer, view.getUint32(vectors + 8 * i, true), view.getUint32(vectors + 8 * i + 4, true)).toString();
        if (read.includes("TRAPS HERE") || (liftTraps && read.includes("-1000,-1000"))) throw new WebAssembly.RuntimeError("unreachable");
        if (read.includes("LEAVES HERE")) wasi.proc_exit(3);
        return answer;
    };
    const instance = await real(compiled, { ...imports, wasi_snapshot_preview1: { ...wasi, fd_read } });
    ({ memory } = instance.exports);
    return instance;
};
const GLASSES = [[300, 120], [180, 56], [400, 300], [240, 240], [120, 48]].map(([w, h]) => ({ w, h, dpi: 119, shape: "rect" }));
const LAMP = JSON.stringify({ lumilang: 1, id: "lamp", globals: { "g.time.hour": 0, "g.time.minute": 0 }, root: { type: "col", width: "fill", height: "fill", children: [
    { type: "row", id: "key", width: "fill", height: "fill", checked: { $: "on" }, on: { tap: "lamp.set" }, children: [{ type: "label", id: "n", text: "{n}" }] },
    { type: "label", id: "time", text: "{g.time.hour}:{g.time.minute}" }] } });
async function page(share, count = GLASSES.length) {
    return Promise.all(GLASSES.slice(0, count).map(async (display, i) => {
        const canvas = new Uint8Array(display.w * display.h * 4), link = fakeTransport(), one = { canvas, link, display };
        const paint = ({ rgba, areas }) => {
            one.pixels = 0;
            for (const [x, y, dw, dh] of areas) {
                for (let row = y; row < y + dh; row++) canvas.set(rgba.subarray((row * display.w + x) * 4, (row * display.w + x + dw) * 4), (row * display.w + x) * 4);
                one.pixels += dw * dh;
            }
        };
        one.panel = await startPanel({ module, transport: link, id: `card${i}`, display, clock: () => now, ...(share ? { onFrame: paint } : {}) });
        one.frame = async (ms) => { const drawn = await one.panel.frame(ms); if (drawn && !share) paint(drawn); return drawn; };
        link.send("config/time", '{"tz":"Europe/Berlin"}');
        link.send("lumilang/doc", LAMP);
        link.send("lumilang/state", JSON.stringify({ on: i % 2, n: i }));
        return one;
    }));
}
const same = (one, other) => Buffer.compare(Buffer.from(one.canvas), Buffer.from(other.canvas)) === 0;
now = at;
instances = 0;
const cards = await page(true), alone = await page(false);
await Promise.all(cards.map((card) => card.frame(1000)));   // together: one that waits for the instance does not lose its picture to the next
check(instances === 1, `panels that give onFrame start one instance (${instances})`);
await Promise.all(alone.map((card) => card.frame(1000)));
check(cards.every((card, i) => same(card, alone[i])), "and each first picture is the one it has alone");
let differ = 0;
for (let step = 0; step < 40; step++) {
    now = new Date(at.getTime() + step * 7000);
    for (const [i, card] of cards.entries()) for (const one of [card, alone[i]]) {
        if (step % 5 === i % 5) one.link.send("lumilang/patch", JSON.stringify({ n: step * 10 + i, on: step % 2 }));
        if (step % 8 === i) one.panel.touch(card.display.w / 2, 20, true);
        if (step % 8 === i + 1) one.panel.touch(card.display.w / 2, 20, false);
        await one.frame(33);
    }
    differ += cards.filter((card, i) => !same(card, alone[i]) || card.pixels > alone[i].pixels).length;
}
check(differ === 0, `40 frames of values, presses and a clock differ on none, nor hand over more pixels (${differ})`);
const told = (card) => card.link.sent.filter((m) => m.leaf === "lumilang/emit").map((m) => m.text).join();
check(cards.every((card, i) => told(card) && told(card) === told(alone[i])), "a press reaches its own panel, once");
cards[0].canvas.fill(7);
cards[0].panel.redraw();
check(await cards[0].frame(16) && cards[0].pixels === 300 * 120 && await alone[0].frame(16) === null && same(cards[0], alone[0]), "redraw() draws all of a panel whose canvas was lost");
check(JSON.stringify(cards[1].panel.tree()) === JSON.stringify(alone[1].panel.tree()), "tree() is the panel's own");

/* One that stops the instance stops it for all: it goes on in its own, the others together in a new one. */
const newest = (i, step) => JSON.stringify({ on: 1, n: step + i });
for (const [step, how] of ["TRAPS HERE", "LEAVES HERE"].entries()) {
    const bad = cards[2 + step], others = cards.filter((card) => card !== bad), fault = LAMP.replace('"lamp"', `"${how}"`);
    instances = 0;
    for (const [i, card] of cards.entries()) card.link.send("lumilang/state", newest(i, 70 * (step + 1)));
    const good = bad.canvas.slice();
    bad.link.send("lumilang/doc", fault);
    const threw = await bad.frame(33).then(() => false, () => true);
    for (const card of others) await card.frame(1000);
    check(threw === (step === 0) && instances === 1, `${how}: the others start again in one instance (${instances})`);
    check(Buffer.compare(Buffer.from(good), Buffer.from(bad.canvas)) === 0, "the one that stopped it leaves its canvas as it was");
    const fresh = await page(false);
    for (const [i, card] of fresh.entries()) { card.link.send("lumilang/state", newest(i, 70 * (step + 1))); await card.frame(1000); }
    check(others.every((card) => same(card, fresh[cards.indexOf(card)])), "and show their newest state");
    instances = 0;
    const next = await page(true, 1);
    next[0].link.send("lumilang/doc", fault);
    await next[0].frame(1000).catch(() => null);
    for (const card of others) { card.panel.redraw(); await card.frame(16); }
    check(instances === 1 && others.every((card) => same(card, fresh[cards.indexOf(card)])), `another panel with that document gets an instance of its own and stops nobody (${instances})`);
    bad.link.send("lumilang/doc", LAMP);
    await bad.frame(1000);
    check(same(bad, fresh[2 + step]), "a good document brings the one that stopped back");
    for (const card of [...fresh, ...next]) card.panel.close();
}

/* What comes while a frame waits, and what one panel leaves behind, reaches no other. */
for (const card of [...cards, ...alone]) card.panel.close();
check(await cards[0].frame(33) === null, "a closed panel draws nothing");
const THEME = JSON.stringify({ seed: "#b00020", mode: "light" }), alike = (some, others) => some.every((card, i) => same(card, others[i]));
const lone = await page(false, 3);
for (const card of lone) await card.frame(1000);
async function trio() {
    const mates = await page(true, 3);
    for (const card of mates) await card.frame(1000);
    return mates;
}
const shut = (some) => { for (const card of some) card.panel.close(); };

// A module of its own: its instance is not there yet
const other = await WebAssembly.compile(readFileSync(wasm)), early = await Promise.all([0, 1].map(async (i) => {
    const link = fakeTransport(), one = { link, canvas: new Uint8Array(300 * 120 * 4) };
    one.panel = await startPanel({ module: other, transport: link, id: `early${i}`, display: GLASSES[0], clock: () => now, onFrame: ({ rgba }) => one.canvas.set(rgba) });
    link.send("config/time", '{"tz":"Europe/Berlin"}');
    link.send("lumilang/doc", LAMP);
    link.send("lumilang/state", JSON.stringify({ on: 0, n: 0 }));
    return one;
}));
instances = 0;
const waits = early[0].panel.frame(1000);
early[0].link.send("lumilang/theme", THEME);
await Promise.all([waits, early[0].panel.frame(16)]);   // the second finds no instance to leave yet
await early[1].panel.frame(1000);
check(instances === 2 && same(early[1], lone[0]) && !same(early[0], lone[0]), `a theme that arrives while the instance starts colours its own panel only (${instances})`);
shut(early);

let mates = await trio();
mates[0].link.send("lumilang/doc", LAMP.replace('"lamp"', '"TRAPS HERE"'));
await mates[0].frame(33).catch(() => null);
for (const card of mates.slice(1)) await card.frame(1000);
instances = 0;
mates[1].link.send("lumilang/doc", LAMP.replace('"lamp"', '"TRAPS HERE"'));
await mates[1].frame(33).catch(() => null);
const still = await mates[2].frame(16);   // started again, it would draw all of itself
check(instances === 1 && still === null && same(mates[2], lone[2]), `a running panel sent a document known to stop the engine leaves the others in theirs (${instances})`);
shut(mates);

mates = await trio();
mates[0].link.send("lumilang/doc", LAMP.replace('"lamp"', '"kept"'));
await mates[0].frame(33);
mates[0].link.send("lumilang/doc", "{");
await mates[0].frame(33);
mates[0].link.send("lumilang/state", '{"on":0,"n":"TRAPS HERE"}');
await mates[0].frame(33).catch(() => null);
instances = 0;
const again = await page(true, 2);
again[0].link.send("lumilang/doc", LAMP.replace('"lamp"', '"kept"'));
for (const card of again) await card.frame(1000);
check(instances === 2 && same(again[1], lone[1]), `after a refused document it is the drawn one that is kept apart (${instances})`);
shut([...mates, ...again]);

mates = await trio();
const { publish } = mates[0].link;
mates[0].link.publish = (leaf, ...rest) => { if (leaf === "lumilang/emit") mates[0].panel.close(); return publish.call(mates[0].link, leaf, ...rest); };
mates[0].panel.touch(150, 20, true);
await mates[0].frame(33);
mates[0].panel.touch(150, 20, false);
const ends = await mates[0].frame(33).then(() => "ends", (error) => error.message);
check(ends === "ends" && told(mates[0]) && await mates[0].frame(33) === null, `a panel may be closed by its own press (${ends})`);
shut(mates.slice(1));

mates = await trio();
mates[2].panel.touch(200, 20, true);
await mates[2].frame(33);
mates[2].panel.close();
const [heir] = await page(true, 1);
await heir.frame(1000);
for (let i = 0; i < 40; i++) await heir.frame(33);
const unasked = told(heir);
heir.panel.touch(150, 20, true);
await heir.frame(33);
heir.panel.touch(150, 20, false);
for (let i = 0; i < 3; i++) await heir.frame(33);
check(!unasked && told(heir).split("lamp.set").length === 2, `a finger on a closed panel is not on the next one, whose first press counts (${told(heir)})`);
shut([heir, ...mates.slice(0, 2)]);

mates = await trio();
mates[0].panel.touch(150, 20, true);
await mates[0].frame(33);
for (const down of [false, true, false]) mates[0].panel.touch(150, 20, down);
mates[0].link.send("lumilang/theme", THEME);
const already = told(mates[0]).split("lamp.set").length;
for (let i = 0; i < 5; i++) await mates[0].frame(33);
for (const [i, card] of mates.entries()) if (i) { card.link.send("lumilang/doc", LAMP.replace('"lamp"', '"after"')); await card.frame(33); }
check(alike(mates.slice(1), lone.slice(1)) && told(mates[0]).split("lamp.set").length > already, "a theme that comes while a finger is down colours no other panel, and loses no tap behind it");
shut(mates);

mates = await trio();
mates[1].panel.touch(90, 20, true);
await mates[1].frame(33);
const say = mates[0].link.publish;
mates[0].link.publish = (leaf, ...rest) => { if (leaf === "lumilang/emit") mates[1].panel.close(); return say(leaf, ...rest); };
for (const down of [true, false]) { mates[0].panel.touch(150, 20, down); lone[0].panel.touch(150, 20, down); await mates[0].frame(33); await lone[0].frame(33); }
check(told(mates[0]) && same(mates[0], lone[0]) && await mates[1].frame(33) === null, "a press that closes another panel with a finger on it draws its own picture");
shut([mates[0], mates[2]]);

mates = await trio();
instances = 0;
const ink = fakeTransport(), itsPaper = await startPanel({ module, transport: ink, id: "itsPaper", display: { ...GLASSES[0], color: "mono" }, clock: () => now, onFrame() {} });
ink.send("lumilang/doc", LAMP);
await itsPaper.frame(1000);
for (const card of mates) card.link.send("lumilang/doc", LAMP.replace('"lamp"', '"after"'));
for (const card of mates) await card.frame(33);
check(instances === 1 && alike(mates, lone), `an e-paper panel has another instance than a colour one (${instances})`);
itsPaper.close();
shut(mates);

mates = await trio();
const LIFTS = LAMP.replace('"lamp"', '"lifts"');
mates[0].link.send("lumilang/doc", LIFTS);
mates[0].panel.touch(90, 20, true);
await mates[0].frame(33);
await mates[0].frame(33);
liftTraps = true;
mates[0].panel.close();
liftTraps = false;
instances = 0;
const [held] = await page(true, 1);
held.link.send("lumilang/doc", LIFTS);
await held.frame(1000);
for (const card of mates.slice(1)) { card.panel.redraw(); await card.frame(1000); }
check(instances === 2 && alike(mates.slice(1), lone.slice(1)), `a document that stops the engine as its finger goes up is kept apart from then on (${instances})`);
shut([held, ...mates.slice(1)]);

mates = await trio();
mates[0].link.send("lumilang/doc", LAMP.replace('"lamp"', '"TRAPS HERE too"'));
await mates[0].frame(33).catch(() => null);
const moving = mates[1].frame(1000);
mates[1].link.send("lumilang/doc", "");
check(await moving === null && mates[1].panel.tree().length === 0, "a document cleared while its panel gets a new place leaves no nodes of another");
shut(mates);

const { open, redraw } = Contexts.prototype;
let opened = 0;
Contexts.prototype.open = function () { opened += 1; return open.call(this); };
const [twice] = await page(true, 1);
await Promise.all([twice.frame(1000), twice.frame(16), twice.frame(16)]);
check(opened === 1 && same(twice, lone[0]), `frames asked for together take one place (${opened})`);
Contexts.prototype.open = open;
shut([twice]);

mates = await trio();
const TREED = LAMP.replace('"lamp"', '"treed"'), { select } = Contexts.prototype;
mates[0].link.send("lumilang/doc", TREED);
await mates[0].frame(33);
Contexts.prototype.select = () => { throw new WebAssembly.RuntimeError("unreachable"); };   // the instance stops while the nodes are read
const nodes = mates[0].panel.tree();
Contexts.prototype.select = select;
instances = 0;
for (const card of mates.slice(1)) { card.panel.redraw(); await card.frame(1000); }
await mates[0].frame(1000);
const [reread] = await page(true, 1);
reread.link.send("lumilang/doc", TREED);
await reread.frame(1000);
for (const card of mates.slice(1)) { card.panel.redraw(); await card.frame(16); }
check(nodes.length === 0 && instances === 3 && alike(mates.slice(1), lone.slice(1)), `a document that stops the engine while its nodes are read is kept apart from then on (${instances})`);
shut([reread, ...mates]);

const late = fakeTransport();
let arm = false;
const lateTheme = await startPanel({ module, transport: late, id: "lateTheme", display: GLASSES[0], clock: () => now, onFrame() {},
    onOutput() { if (arm) { arm = false; late.send("lumilang/theme", THEME); } } });
late.send("lumilang/doc", LAMP);
await lateTheme.frame(1000);
arm = true;
await lateTheme.frame(33);
const lost = late.take("lumilang/report").map((m) => JSON.parse(m.text)).filter((r) => r.what === "theme");
for (let i = 0; i < 3; i++) await lateTheme.frame(33);
check(!lost.length && late.take("lumilang/theme").length === 1, `a theme that comes by a callback during a frame is taken in the next (${JSON.stringify(lost)})`);
lateTheme.close();

mates = await trio();
instances = 0;
Contexts.prototype.redraw = () => { throw new WebAssembly.RuntimeError("unreachable"); };
mates[0].link.send("lumilang/doc", LAMP.replace('"lamp"', '"stops"'));
mates[0].panel.redraw();
const broke = await mates[0].frame(16).then(() => false, () => true);
Contexts.prototype.redraw = redraw;
for (const card of mates.slice(1)) await card.frame(1000);
check(broke && instances === 1 && alike(mates.slice(1), lone.slice(1)), `an engine that stops while asked for a whole picture is left by all (${instances})`);
shut([...mates, ...lone]);
WebAssembly.instantiate = real;

check(boardWill === "offline" && t.will?.leaf === "status" && t.will.payload === boardWill && t.will.qos === 1 && t.will.retain,
    `the transport holds the board's will (${JSON.stringify(t.will)})`);
t.drop();
const status = t.take("status");
check(status.length === 1 && status[0].text === boardWill && status[0].retain, "a dropped transport leaves offline retained");
check(WILL.payload === boardWill, "WILL is mqtt_link.c's MQTT_LINK_WILL");
panel.close();

console.log(fail.length ? `\n${fail.length} FAILED` : "\nthe browser panel says what the board says");
process.exitCode = fail.length ? 1 : 0;
