/* render.wasm's resident instance as a touch panel, for the tests that press
 * it: `panel(doc)` shows a document, `frame(tick, touch)` is one call with one
 * touch sample ("x,y,1" down, "x,y,0" up), returning the @@W rows, @@FEV
 * reports and pixels. @req UI-57 @req UI-64 */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..");

export async function touchPanels(name, wasmArg) {
  const { resident } = await import(join(ROOT, "tools", "websim", "wasi.js"));
  const wasm = resolve(wasmArg || join(ROOT, "tools", "wasmsim", "build", "render.wasm"));
  if (!existsSync(wasm)) {
    console.error(`${name}: no renderer at ${wasm}\n  build one: python3 tools/wasmsim/wasmsim.py build`);
    process.exit(2);
  }
  const module = await WebAssembly.compile(readFileSync(wasm));
  const enc = new TextEncoder();
  const fail = [];
  const check = (ok, what) => { console.log(`${ok ? "ok  " : "FAIL"} ${what}`); if (!ok) fail.push(what); };
  const lines = (out, tag) => out.split("\n").filter((l) => l.startsWith(`${tag} `)).map((l) => JSON.parse(l.slice(tag.length + 1)));
  async function panel(doc, display = "colour", opt = "320x240") {
    const { size = "320x240", dpi = 150 } = typeof opt === "string" ? { size: opt } : opt;
    const inst = await resident(module, { env: ["LUMILANG_THEME=hearth-dark", `LUMILANG_THEME_DISPLAY=${display}`], files: new Map() });
    let state = "{}";
    const frame = (tick, touch, resume = true) => {
      const argv = ["--size", size, "--dpi", String(dpi), "--shape", "rect", "--nav", "gesture", "--scale", "1",
        "--tick", String(tick), "--seed", "1", "--doc", "/doc.lumi.json", "--state", state, "--raw", "/f"];
      if (resume) argv.push("--resume");
      if (touch) argv.push("--touch", touch);
      inst.files.set("doc.lumi.json", enc.encode(JSON.stringify(doc)));
      inst.files.set("cmd", enc.encode(argv.join("\0")));
      const r = inst.call();
      const out = String(r.stdout ?? "");
      return { out, log: String(r.stderr ?? ""), w: Object.fromEntries(lines(out, "@@W").map((x) => [x.name, x])), fev: lines(out, "@@FEV"),
        px: inst.files.get(`f-${size}.rgb`) };
    };
    return { frame, setState: (s) => { state = JSON.stringify(s); } };
  }
  return { panel, check, fail };
}
