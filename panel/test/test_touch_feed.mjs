/* Every pointer read hands its sample to lumilang_touch_sample(), and a render_harness tap goes through grab areas and
 * overlap arbitration as render.wasm's does: the same node for the same document and point. @req UI-113 @req UI-64
 *
 *   node panel/test/test_touch_feed.mjs [render.wasm]
 */
import { spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { touchPanels } from "./touch_panel.mjs";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node panel/test/test_touch_feed.mjs [render.wasm]\n"
    + "Checks every pointer read feeds lumilang_touch_sample(), and that render_harness taps pick what render.wasm picks.\n"
    + "Needs python3 lumilang/render_harness/build.py and a render.wasm.");
  process.exit(0);
}
const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..");
const HARNESS = join(ROOT, "lumilang", "render_harness", "build", "render_harness");
if (!existsSync(HARNESS)) {
  console.error(`test_touch_feed: no ${HARNESS}\n  build it: python3 lumilang/render_harness/build.py`);
  process.exit(2);
}
const { panel, check, fail } = await touchPanels("test_touch_feed", process.argv[2]);

/* Each pointer read callback in a file: its name and body, braces matched. */
function readCallbacks(source) {
  const found = [];
  const head = /^static void (\w+)\(lv_indev_t \*\w+, lv_indev_data_t \*\w+\)\n\{/gm;
  for (let match; (match = head.exec(source));) {
    let depth = 1, at = head.lastIndex;
    while (depth && at < source.length) depth += { "{": 1, "}": -1 }[source[at++]] || 0;
    found.push({ name: match[1], body: source.slice(head.lastIndex, at) });
  }
  return found;
}

function feeds() {
  for (const file of ["panel/main/panel_input.c", "panel/main/board_qemu.c", "plugin/host/render/host_render.c", "plugin/host/board/host_board.c",
    "lumilang/render_harness/render_harness.c"]) {
    const pointer = readCallbacks(readFileSync(join(ROOT, file), "utf8")).filter((read) => /LV_INDEV_STATE_PRESSED/.test(read.body) && /->point/.test(read.body));   /* a keypad read presses too */
    const unfed = pointer.filter((read) => (read.body.match(/->state\s*=/g) || []).length
      > (read.body.match(/lumilang_touch_sample\(/g) || []).length);
    check(pointer.length === 1 && !unfed.length,
      `${file}: its one pointer read hands every sample to lumilang_touch_sample() (${pointer.map((read) => read.name)}; unfed: ${unfed.map((read) => read.name)})`);
  }
}

const work = mkdtempSync(join(tmpdir(), "touch_feed-"));
const STATE = { picked: "none" };
const doc = (root) => ({ lumilang: 1, id: "feed", root: { type: "col", padding: 40, gap: "2mm", children: [root,
  { type: "label", id: "out", text: { $: "picked" } }] } });
const key = (id, size, zone) => ({ type: "box", id, width: size, height: size, style: { "background-color": "surface-2" },
  on: { tap: { set: { picked: id } } }, ...(zone ? { zone } : {}) });

/* What render_harness's tap at (x, y) set `picked` to. */
function harnessTap(document, x, y) {
  writeFileSync(join(work, "doc.json"), JSON.stringify(document));
  writeFileSync(join(work, "state.json"), JSON.stringify(STATE));
  const run = spawnSync(HARNESS, ["--doc", join(work, "doc.json"), "--state", join(work, "state.json"), "--size", "320x240",
    "--dpi", "150", "--tap", `${Math.round(x)}:${Math.round(y)}@100`, "--dump", join(work, "tree.json"), "--out", join(work, "out.png")],
  { encoding: "utf8" });
  if (run.status !== 0) return `exit ${run.status}: ${run.stderr.trim()}`;
  return JSON.parse(readFileSync(join(work, "tree.json"), "utf8")).nodes.find((node) => node.name === "out").text;
}

/* What render.wasm's tap at (x, y) set `picked` to, and the laid-out tree before it. */
async function wasmTap(document, x, y) {
  const touch = await panel(document);
  touch.setState(STATE);
  touch.frame(1000, null, false);
  const at = `${Math.round(x)},${Math.round(y)}`;
  touch.frame(50, `${at},1`);
  return touch.frame(120, `${at},0`).w.out.text;
}

async function layout(document) {
  const touch = await panel(document);
  touch.setState(STATE);
  return touch.frame(1000, null, false).w;
}

async function overlappingPads() {
  const keypad = doc({ type: "col", gap: "2mm", children: [
    { type: "row", gap: "2mm", children: [key("k1", "4mm"), key("k2", "4mm")] },
    { type: "row", gap: "2mm", children: [key("k4", "4mm"), key("k5", "4mm")] }] });
  const tree = await layout(keypad);
  const bottom = tree.k2.y + tree.k2.h - 1;
  for (const [dy, want] of [[4, "k2"], [9, "k5"]]) {
    const x = tree.k2.x + 12, y = bottom + dy;
    const harness = harnessTap(keypad, x, y), wasm = await wasmTap(keypad, x, y);
    check(harness === want && wasm === want,
      `a tap in the gap where two grab pads overlap picks the nearer centre in both renderers (harness ${harness}, render.wasm ${wasm}, want ${want})`);
  }
}

async function padReach() {
  const button = doc({ type: "row", children: [key("wide", "5mm", { pad: "4mm" })] });
  const tree = await layout(button);
  const harness = harnessTap(button, tree.wide.x + tree.wide.w + 18, tree.wide.y + tree.wide.h / 2);
  check(harness === "wide", `a harness tap 3 mm outside a 5 mm button with a 4 mm pad fires it (${harness})`);
}

feeds();
await overlappingPads();
await padReach();
rmSync(work, { recursive: true, force: true });
console.log(`UI-113 touch feed: ${fail.length} failure(s)`);
process.exitCode = fail.length ? 1 : 0;
