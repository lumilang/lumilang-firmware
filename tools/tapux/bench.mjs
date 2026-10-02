/* Orchestrator: every example document x size, N parallel job.mjs processes.
 * Before/after: python3 tools/wasmsim/wasmsim.py build on each tree, then per build
 *   TAPUX_N=100 node bench.mjs render.wasm OUT_<build>   (one tree for the documents of both, so the document is no variable)
 *   node report.mjs OUT_before OUT_after                 (tap, edge, pair, slop, handover, drag, scroll, hold, latency tables)
 *   python3 meterwasm.py render.wasm render.m.wasm <scopes>; sh cpu_all.sh render.m.wasm OUT_c OUT_before; node cpu_report.mjs C_before C_after
 *   sh reg.sh <tree> render.wasm OUT.txt                 (every existing host tap harness)
 * All time is fake (one touch sample per call); trials are seeded, so two runs of one build are identical.
 *   node bench.mjs <render.wasm> <outdir> [--jobs 8] [--parts a,b] [--only substr] [--list]  */
import { spawn, execFileSync } from "node:child_process";
import { readdirSync, readFileSync, existsSync, mkdirSync, statSync, writeFileSync } from "node:fs";
import { join, dirname, basename } from "node:path";
const argv = process.argv.slice(2);
const opt = (k, d) => { const i = argv.indexOf(k); return i >= 0 ? argv[i + 1] : d; };
const [wasm, outdir] = argv;
const ROOT = process.env.TAPUX_ROOT || join(import.meta.dirname, "..", "..");
const jobs = Number(opt("--jobs", 8)), parts = opt("--parts", undefined), only = opt("--only", "");
const docs = [];
const walk = (d, depth) => { for (const e of readdirSync(d, { withFileTypes: true })) { const p = join(d, e.name); if (e.isDirectory() && depth < 2 && !["node_modules", ".git", "build"].includes(e.name)) walk(p, depth + 1); else if (e.name.endsWith(".lumi.json")) docs.push(p); } };
walk(join(ROOT, "lumilang", "examples"), 0);
for (const d of readdirSync(join(ROOT, "plugin", "plugins"))) { const p = join(ROOT, "plugin", "plugins", d); if (statSync(p).isDirectory()) for (const e of readdirSync(p)) if (e.endsWith(".lumi.json")) docs.push(join(p, e)); }
const stateOf = (doc) => {
  const dir = dirname(doc), base = basename(doc).replace(".lumi.json", "");
  const own = join(dir, base + ".state.json");
  if (existsSync(own)) return own;
  const all = readdirSync(dir).filter((f) => f.endsWith(".state.json"));
  return all.length === 1 ? join(dir, all[0]) : "-";
};
/* A document with `use` is drawn as lumilanglib inlines it (FMT-5), as lumilang/libdoc.py does. */
const resolved = join(outdir, "_resolved"); mkdirSync(resolved, { recursive: true });
const resolve = (doc) => {
  if (!/"use"\s*:/.test(readFileSync(doc, "utf8"))) return doc;
  const bin = (t) => join(ROOT, "node_modules", ".bin", t);
  const flat = execFileSync("node", [bin("lumilanglib"), "resolve", doc, "--lib", join(ROOT, "lumilang", "lib")], { maxBuffer: 1 << 28 });
  const text = execFileSync("node", [bin("lumilang-format"), "--stdin", "json"], { input: flat, maxBuffer: 1 << 28 });
  const p = join(resolved, basename(dirname(doc)) + "__" + basename(doc));
  writeFileSync(p, text); return p;
};
const tasks = [];
for (const doc of docs) for (const size of ["480x320", "320x240", "240r"]) {
  const id = `${basename(dirname(doc))}__${basename(doc).replace(".lumi.json", "")}__${size}`;
  if (only && !id.includes(only)) continue;
  tasks.push({ id, doc: resolve(doc), state: stateOf(doc), size });
}
if (argv.includes("--list")) { for (const t of tasks) console.log(t.id, t.state); process.exit(0); }
mkdirSync(outdir, { recursive: true });
if (argv.includes("--reverse")) tasks.reverse();
let next = 0, running = 0, done = 0;
await new Promise((resolve) => {
  const pump = () => {
    while (running < jobs && next < tasks.length) {
      const t = tasks[next++];
      if (existsSync(join(outdir, t.id + ".json")) && !argv.includes("--force")) { done++; continue; }
      running++;
      const c = spawn("node", ["--expose-gc", join(import.meta.dirname, "job.mjs"), wasm, t.doc, t.state, t.size, join(outdir, t.id + ".json"), ...(parts ? [parts] : [])], { stdio: ["ignore", "pipe", "pipe"] });
      let buf = "";
      c.stdout.on("data", (d) => (buf += d)); c.stderr.on("data", (d) => (buf += d));
      c.on("close", (code) => { running--; done++; console.log(`[${done}/${tasks.length}] ${t.id} exit ${code} ${buf.trim().split("\n").slice(-2).join(" | ")}`); pump(); });
    }
    if (running === 0 && next >= tasks.length) resolve();
  };
  pump();
});
