/* node cpu_report.mjs <dir_before> <dir_after>: wasm instructions per touch phase; the input path (lv_indev_read_timer_cb) and the whole frame */
import { readdirSync, readFileSync, existsSync } from "node:fs";
import { join } from "node:path";
const [A, B] = process.argv.slice(2);
const PH = ["press", "hold1", "move_in_slop", "move_past_slop", "move_far", "release"];
const S = ["lv_indev_read_timer_cb", "lv_indev_search_obj", "press_answers"];
console.log("| screen | phase | indev path before | after | d% | whole frame before | after | d% |");
console.log("|---|---|---|---|---|---|---|---|");
const d = (a, b) => (a ? (100 * (b - a) / a).toFixed(1) : "-");
for (const f of readdirSync(A).filter((x) => x.endsWith(".json")).sort()) {
  if (!existsSync(join(B, f))) continue;
  const a = JSON.parse(readFileSync(join(A, f))), b = JSON.parse(readFileSync(join(B, f)));
  for (const ph of PH) {
    const sa = a.phases[ph].scopes.lv_indev_read_timer_cb, sb = b.phases[ph].scopes.lv_indev_read_timer_cb;
    console.log(`| ${f.replace(".json", "")} (${a.nodes} nodes) | ${ph} | ${sa} | ${sb} | ${d(sa, sb)} | ${a.phases[ph].total} | ${b.phases[ph].total} | ${d(a.phases[ph].total, b.phases[ph].total)} |`);
  }
}
