/* A finger turning an `arc` through render.wasm's resident instance: a press in its dead centre turns nothing,
 * one held on the ring brings the value to the finger, a turn moves it, a finger crossing the gap holds the end
 * it left, and each move reports the value through `on.change`. LVGL's lv_arc failed only the gap check (100, 7, 0).
 *
 *   node panel/test/test_arc_turn.mjs [render.wasm]
 *
 * @req UI-124 @req UI-57
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_arc_turn.mjs [render.wasm]\n"
    + "Presses, turns and crosses the gap of a 160 px arc (0-100, 135 to 45 degrees) at 320x240 and checks the value it reports.");
  process.exit(0);
}
const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..");
const { resident } = await import(join(ROOT, "tools", "websim", "wasi.js"));
const wasm = resolve(process.argv[2] || join(ROOT, "tools", "wasmsim", "build", "render.wasm"));
if (!existsSync(wasm)) {
  console.error(`test_arc_turn: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
  process.exit(2);
}
const DOC = JSON.stringify({ lumilang: 1, id: "turn", root: { type: "col", align: "center", justify: "center", children: [
  { type: "arc", id: "dial", width: 160, height: 160, value: { $: "v", min: 0, max: 100 }, on: { change: "dial.turn" } }] } });
const encoder = new TextEncoder();
const module = await WebAssembly.compile(readFileSync(wasm));
const lines = (out, tag) => out.split("\n").filter((l) => l.startsWith(`${tag} `)).map((l) => JSON.parse(l.slice(tag.length + 1)));
const fail = [];
const check = (ok, what) => { console.log(`${ok ? "ok  " : "FAIL"} ${what}`); if (!ok) fail.push(what); };

async function panel(value) {
  const instance = await resident(module, { env: ["LUMILANG_THEME_DISPLAY=colour"], files: new Map() });
  const frame = (tick, touch, resume = true) => {
    const argv = ["--size", "320x240", "--dpi", "150", "--shape", "rect", "--nav", "gesture", "--scale", "1",
      "--tick", String(tick), "--seed", "1", "--doc", "/doc.lumi.json", "--state", JSON.stringify({ v: value }), "--raw", "/f"];
    if (resume) argv.push("--resume");
    if (touch) argv.push("--touch", touch);
    instance.files.set("doc.lumi.json", encoder.encode(DOC));
    instance.files.set("cmd", encoder.encode(argv.join("\0")));
    return lines(String(instance.call().stdout ?? ""), "@@FEV");
  };
  const box = (() => {
    instance.files.set("doc.lumi.json", encoder.encode(DOC));
    const argv = ["--size", "320x240", "--dpi", "150", "--shape", "rect", "--nav", "gesture", "--scale", "1", "--tick", "1000",
      "--seed", "1", "--doc", "/doc.lumi.json", "--state", JSON.stringify({ v: value }), "--raw", "/f"];
    instance.files.set("cmd", encoder.encode(argv.join("\0")));
    return lines(String(instance.call().stdout ?? ""), "@@W").find((widget) => widget.name === "dial");
  })();
  const half = box.w / 2, cx = box.x + half, cy = box.y + half, ring = half - 8;   /* the middle of a 15 px stroke at 150 dpi */
  const at = (degrees, radius = ring) => `${Math.round(cx + radius * Math.cos(degrees * Math.PI / 180))},${Math.round(cy + radius * Math.sin(degrees * Math.PI / 180))}`;
  /* Held at each point in turn for `hold` ms, 50 ms a frame; every report on the way, the last value. */
  const press = (points, hold = 600) => {
    const events = [];
    for (const point of points) for (let t = 0; t < hold; t += 50) events.push(...frame(50, `${point},1`));
    events.push(...frame(50, `${points[points.length - 1]},0`));
    const values = events.filter((event) => event.verb === "dial.turn").map((event) => event.value);
    return { values, last: values.length ? values[values.length - 1] : null };
  };
  return { press, at, cx, cy };
}

const first = await panel(50);
const centre = first.press([`${Math.round(first.cx)},${Math.round(first.cy)}`, `${Math.round(first.cx) + 5},${Math.round(first.cy)}`]);
check(centre.values.length === 0, `a press in the dead centre turns nothing (${centre.values.join(" ")})`);

const held = first.press([first.at(180)]);
check(held.last !== null && Math.abs(held.last - 17) <= 2, `a finger held at nine o'clock brings the value to about 17 (${held.last})`);

const second = await panel(17);
const turn = second.press([first.at(180), first.at(225), first.at(270)]);
check(turn.last !== null && Math.abs(turn.last - 50) <= 2, `turned from nine to twelve o'clock it reads about 50 (${turn.last})`);
check(turn.values.every((value, index) => index === 0 || value >= turn.values[index - 1]), `and it only rises on the way (${turn.values.join(" ")})`);

const third = await panel(90);
const gap = third.press([first.at(30), first.at(45), first.at(90), first.at(135)], 300);
check(gap.last === 100, `a finger leaving the top end and crossing the gap holds the top end (${gap.values.join(" ")})`);

console.log(`arc turn: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
