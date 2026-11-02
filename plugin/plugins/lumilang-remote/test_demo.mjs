/* lumilang-remote's demo through render.wasm, its state re-sent each frame as the plugin sends it: the status page opens
 * it, next walks its four pages under a banner a tap on which comes back, no tap reports, and a
 * moved `page` from the plugin brings the status page back once the last local write has settled. @req PLG-106
 *
 *   node plugin/plugins/lumilang-remote/test_demo.mjs [render.wasm]
 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node plugin/plugins/lumilang-remote/test_demo.mjs [render.wasm]\n"
    + "Walks lumilang-remote's demo document at 320x240 and 480x480 through render.wasm: pages, banner, no report.");
  process.exit(0);
}
const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..", "..");
const { resident } = await import(join(ROOT, "tools", "websim", "wasi.js"));
const wasm = resolve(process.argv[2] || join(ROOT, "tools", "wasmsim", "build", "render.wasm"));
if (!existsSync(wasm)) {
  console.error(`test_demo: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
  process.exit(2);
}
const encoder = new TextEncoder();
const module = await WebAssembly.compile(readFileSync(wasm));
const doc = readFileSync(join(HERE, "demo.lumi.json"));
const lines = (out, tag) => out.split("\n").filter((line) => line.startsWith(`${tag} `)).map((line) => JSON.parse(line.slice(tag.length + 1)));
const fail = [];
const check = (ok, what) => { console.log(`${ok ? "ok  " : "FAIL"} ${what}`); if (!ok) fail.push(what); };
const SETUP = { sys_icon: "mdi:home-assistant", sys_title: "Waiting for approval", sys_more: 1, sys_id: "host-test",
  sys_detail: "In Home Assistant, open Settings > Devices & services and add this panel.", sys_link: "up", page: 0 };
const PAGES = ["thermostat", "light", "energy", "clock"];

async function open(width, height, dpi) {
  const instance = await resident(module, { env: ["LUMILANG_THEME=hearth-dark", "LUMILANG_THEME_DISPLAY=colour"], files: new Map() });
  let booted = false;
  const screen = { state: { ...JSON.parse(readFileSync(join(HERE, "demo.state.json"), "utf8")), ...SETUP }, fev: [] };
  screen.frame = (ms, touch) => {
    const argv = ["--size", `${width}x${height}`, "--dpi", String(dpi), "--shape", "rect", "--nav", "gesture", "--scale", "1",
      "--tick", String(ms), "--seed", "1", "--doc", "/doc.lumi.json", "--state", JSON.stringify(screen.state), "--raw", "/f"];
    if (booted) argv.push("--resume");
    if (touch) argv.push("--touch", touch);
    booted = true;
    instance.files.set("doc.lumi.json", doc);
    instance.files.set("cmd", encoder.encode(argv.join("\0")));
    const result = instance.call();
    const out = String(result.stdout ?? "");
    screen.widgets = Object.fromEntries(lines(out, "@@W").map((widget) => [widget.name, widget]));
    screen.fev.push(...lines(out, "@@FEV"));
    return screen.widgets;
  };
  screen.settle = (frames = 30) => { for (let frame = 0; frame < frames; frame++) screen.frame(33); return screen.frame(33); };
  screen.centre = (id) => [Math.round(screen.widgets[id].x + screen.widgets[id].w / 2), Math.round(screen.widgets[id].y + screen.widgets[id].h / 2)];
  screen.tap = (id) => { const at = screen.centre(id); screen.frame(50, `${at},1`); screen.frame(33, `${at},0`); screen.settle(); };
  const up = (id) => screen.widgets[id] && !screen.widgets[id].hidden;
  screen.shown = () => ["status", ...PAGES].filter((page) => up(page) && (page === "status" || up("demo")));
  screen.frame(1000);
  return screen;
}

/* A document that only writes local keys: no emit anywhere, no verb in the runtime's own namespace. */
const verbs = [];
const walk = (node) => {
  if (Array.isArray(node)) node.forEach(walk);
  else if (node && typeof node === "object") for (const [key, value] of Object.entries(node)) {
    if (key === "emit" || (["tap", "hold", "drag-end"].includes(key) && typeof value === "string")) verbs.push(value);
    walk(value);
  }
};
walk(JSON.parse(doc));
check(verbs.length === 0, `the demo emits nothing (${JSON.stringify(verbs)})`);

for (const [width, height, dpi] of [[320, 240, 167], [480, 480, 170]]) {
  const at = `${width}x${height}`;
  const screen = await open(width, height, dpi);
  check(screen.shown().join() === "status" && screen.widgets.try, `${at}: opens on the status page with its demo key (${screen.shown()})`);
  screen.tap("try");
  check(screen.shown().join() === "thermostat", `${at}: the demo key opens the thermostat (${screen.shown()})`);
  for (const [index, name] of PAGES.entries()) {
    check(screen.shown().join() === name && !!screen.widgets.banner && !!screen.widgets.banner_title, `${at}: ${name} is up under the banner`);
    if (name === "thermostat") screen.tap("up");
    if (name === "light") screen.tap("ct_6500");
    if (name === "energy") screen.tap("solar");
    if (index < PAGES.length - 1) screen.tap("next");
  }
  screen.tap("next");
  check(screen.shown().join() === "thermostat", `${at}: next on the last page wraps to the first (${screen.shown()})`);
  screen.tap("back");
  check(screen.shown().join() === "status", `${at}: the banner opens the status page (${screen.shown()})`);
  check(screen.fev.length === 0, `${at}: nothing tapped in the demo reports (${JSON.stringify(screen.fev)})`);
  screen.tap("try");
  screen.state = { ...screen.state, sys_title: "Nothing to show yet", page: -1 };
  screen.settle(10);
  check(screen.shown().join() === "thermostat", `${at}: a moved page waits while the last tap settles (${screen.shown()})`);
  screen.settle(100);
  check(screen.shown().join() === "status", `${at}: then the status page is back by itself (${screen.shown()})`);
}

if (fail.length) {
  console.error(`\ntest_demo: ${fail.length} failure(s)`);
  process.exitCode = 1;
} else console.log("\ntest_demo: all pass");
