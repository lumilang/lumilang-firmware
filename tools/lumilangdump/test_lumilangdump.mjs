/* UI-65's judgements through the wasm modules: render-debug.wasm has them, the published render.wasm has none.
 *   node tools/lumilangdump/test_lumilangdump.mjs DEBUG.wasm LEAN.wasm        @req UI-65 */
import { readFileSync } from "node:fs";
import { touchPanels } from "../../panel/test/touch_panel.mjs";

const OVERFLOW = JSON.parse(readFileSync(new URL("./light-brightness.lumi.json", import.meta.url), "utf8"));

const [debugWasm, leanWasm] = process.argv.slice(2);
if (!debugWasm || !leanWasm) {
  console.error("usage: node tools/lumilangdump/test_lumilangdump.mjs DEBUG.wasm LEAN.wasm");
  process.exit(2);
}
const KEYS = ["clip", "starved", "off", "grab", "glyph_gap"];
const debug = await touchPanels("test_lumilangdump", debugWasm);
const lean = await touchPanels("test_lumilangdump", leanWasm);

const d = (await debug.panel(OVERFLOW)).frame(1000, null, false).w;
debug.check(d.ob_label?.off && d.ob_label?.clip, "render-debug.wasm: the label pushed off the bottom is `off` and `clip`");
debug.check(d.ob_button?.off && Array.isArray(d.ob_button?.grab), "render-debug.wasm: the button past the fold is `off`, with its grab area");

const l = (await lean.panel(OVERFLOW)).frame(1000, null, false).w;
const leaked = Object.values(l).flatMap((n) => KEYS.filter((k) => k in n));
lean.check(Object.keys(l).length > 1 && leaked.length === 0, `render.wasm: the same tree with none of ${KEYS.join("/")} (${leaked})`);

const fail = [...debug.fail, ...lean.fail];
console.log(`UI-65 wasm: ${fail.length} failure(s)`);
process.exit(fail.length ? 1 : 0);
