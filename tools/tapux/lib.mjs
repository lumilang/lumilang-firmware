/* Shared touch-panel harness for the tap-UX benchmark: render.wasm's resident instance, fake time, one touch sample per frame. */
import { readFileSync } from "node:fs";
import { join } from "node:path";
export const ROOT = process.env.TAPUX_ROOT || join(import.meta.dirname, "..", "..");
export const { resident } = await import(join(ROOT, "tools", "websim", "wasi.js"));
export const SIZES = {
  "480x320": { W: 480, H: 320, dpi: 165, shape: "rect" },
  "320x240": { W: 320, H: 240, dpi: 167, shape: "rect" },
  "240r": { W: 240, H: 240, dpi: 188, shape: "round" },
};
const enc = new TextEncoder();
const lines = (out, tag) => { const r = []; const re = new RegExp("^" + tag + " (.*)$", "gm"); let m; while ((m = re.exec(out))) r.push(JSON.parse(m[1])); return r; };
export async function compile(path) { return WebAssembly.compile(readFileSync(path)); }

/* A panel showing `doc` (Buffer) with `state` (object) at one size. frame(dt, touch) advances fake time by dt ms. */
export async function panel(module, size, doc, state, { meter = null, wantTree = true } = {}) {
  const inst = await resident(module, { env: ["LUMILANG_THEME=hearth-dark", "LUMILANG_THEME_DISPLAY=colour"], files: new Map(), ...(meter ? { meter } : {}) });
  const st = JSON.stringify(state ?? {});
  let booted = false, now = 0;
  const base = ["--size", `${size.W}x${size.H}`, "--dpi", String(size.dpi), "--shape", size.shape, "--nav", "gesture", "--scale", "1",
    "--seed", "1", "--doc", "/doc.lumi.json", "--state", st];
  inst.files.set("doc.lumi.json", doc);
  function frame(dt, touch, tree = false) {
    const argv = [...base, "--tick", String(dt)];
    if (booted) argv.push("--resume");
    if (touch) argv.push("--touch", touch);
    booted = true; now += dt;
    inst.files.set("cmd", enc.encode(argv.join("\0")));
    if (meter) meter.reset();
    const r = inst.call();
    const out = String(r.stdout ?? "");
    return { fev: lines(out, "@@FEV"), w: tree ? lines(out, "@@W") : null, instr: meter ? meter.read().total : 0, scopes: meter ? meter.read().scopes : null, now };
  }
  frame(1000);
  for (let i = 0; i < 30; i++) frame(33);
  const rest = frame(33, null, true);
  const widgets = Object.fromEntries(rest.w.map((x) => [x.name, x]));
  return { frame, inst, widgets, list: rest.w, sig: sigOf(rest.w), get now() { return now; } };
}
export const PXMM = (size) => size.dpi / 25.4;
/* seeded RNG */
export function rng(seed) {
  let s = seed >>> 0;
  const u = () => { s = (s + 0x6D2B79F5) >>> 0; let t = s; t = Math.imul(t ^ (t >>> 15), t | 1); t ^= t + Math.imul(t ^ (t >>> 7), t | 61); return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
  const gauss = () => { let a = 0; while (a === 0) a = u(); return Math.sqrt(-2 * Math.log(a)) * Math.cos(2 * Math.PI * u()); };
  return { u, gauss };
}

export const sigOf = (w) => w.map((x) => `${x.name}|${x.x},${x.y},${x.w},${x.h}|${x.hidden ? 1 : 0}`).join(";");
export const evKey = (e) => `${e.verb}@${e.from}`;
export const evStr = (e) => `${e.verb}@${e.from}${e.value !== undefined ? "=" + JSON.stringify(e.value) : ""}`;
