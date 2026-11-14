// std_specialise.mjs [--help] [FILE...] : documents as lumilanglib resolved them (lumilang/libdoc.py), their instances of the
// std scale family written for the template path: every literal param of an instance, and every default that reads only
// such params, folded to a number with lumilang-tools' float32 evaluator (fvalue.js over fnumber.js, held bit for bit to the
// engine's lumilang_value_number.inc by test_value_v5.mjs); a dial's `majors` and `steps` counts written; the instance
// written out (lumilangexpand.js, SPEC section 6); then every subtree folded that reads no name, or only the index of a
// repeat with a literal count and gives one number at every index of it (each index evaluated, bit for bit), a pick
// with a constant condition taking its branch and a shapes group's binding that folded to a number substituted into
// its group; what draws nothing left out (a class name whose class is empty, an empty `class` or `style`, `hidden:
// false`). A param bound to state, or written as an expression that reads, never folds. Where the written-out
// document is one lumilangcheck refuses (a value past the panel's 255 bytes or 8 levels: a param that reads w, h or a unit
// is inlined as text; a definition both written out and kept), or where an instance binds a param to state, the
// instances stay shared and only their folded params and `majors` are written. Nothing is folded across w/h, state,
// g.uptime, a unit (mm needs the panel's dpi), fixed()/pad() or rand(). A document with no std scale definition is left
// as it is. Each FILE is rewritten in place; with none, one document is read from stdin and written to stdout.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const PKG = path.join(path.dirname(fileURLToPath(import.meta.url)), "..", "node_modules", "@LumiLang", "lumilangcheck");
const imp = (m) => import(pathToFileURL(path.join(PKG, m)).href);

if (process.argv[2] === "--help") {
  process.stdout.write(`${fs.readFileSync(fileURLToPath(import.meta.url), "utf8").split("\nimport ")[0].replace(/^\/\/ ?/gm, "")}\n`);
  process.exit(0);
}
const { expand } = await imp("lumilangexpand.js");
const { compileValue, evalValue } = await imp("fvalue.js");
const { numberOfDigits } = await imp("fnumber.js");
const { lumilangSchema } = await imp("data.js");
const { check } = await imp("lumilangcheck.js");
const { liveParams } = await imp("prune.js");
const { formatJson } = await import("@lumilang/format");
const NODE_TYPES = new Set(lumilangSchema.$defs.node.properties.type.enum);
/** The std components written out here; any other definition stays shared. */
const STD = new Set(["scale_dial", "scale_horizontal", "scale_vertical", "ticks", "hand", "shadowed_ticks",
  "shadowed_needle", "bezel", "dome", "soft_shadow"]);

const isObj = (v) => v !== null && typeof v === "object" && !Array.isArray(v);
const F32 = new Float32Array(1), U32 = new Uint32Array(F32.buffer);
const bits = (x) => { F32[0] = x; return U32[0]; };

/** The shortest decimal the engine reads back as the float32 `x` (numberOfDigits: its decimal reader), negative in brackets. */
function literal(x) {
  const neg = x < 0 || Object.is(x, -0), a = Math.abs(x);
  let text = null;
  for (let k = 1; k <= 12 && text === null; k++) {
    let t = a.toPrecision(k);
    if (/e/.test(t)) t = Number(t).toFixed(20).replace(/0+$/, "").replace(/\.$/, "");
    if (bits(numberOfDigits(t.replace(/^0+(?=\d)/, ""))) === bits(a)) text = t;
  }
  if (text === null) text = String(a);
  return neg && a !== 0 ? `(-${text})` : text;
}

/** The one number expression `text` gives, bit for bit, at every index of the repeat `index` ({name, count}) where it
 * reads that index alone, or with no name at all; else undefined. */
function constant(text, index = null) {
  const c = compileValue(`{${text}}`);
  if (c.kind !== "ok" || c.tick || (c.units && c.units.length)) return undefined;
  if (c.names.length && !(index && c.names.every((x) => x === index.name))) return undefined;
  let number;
  for (let instance = 0; instance < (c.names.length ? index.count : 1); instance++) {
    const r = evalValue(c, { lookup: () => instance });
    if (r.text || r.nil || r.missing || r.dec >= 0 || r.pad || !Number.isFinite(r.num)) return undefined;
    if (instance && bits(r.num) !== bits(number)) return undefined;
    number = r.num;
  }
  return number;
}

/* ------------------------------------------------------------------ step 3: folding inside one value string */
const FREE = new Set(["var", "has", "i", "total", "tick"]);
const NOFOLD_CALLS = new Set(["fixed", "pad", "rand"]);
/** Whether subexpression `n` reads nothing but the index of `index` (null: nothing at all): no other name, no unit,
 * clock, text template or call whose result must stay. */
function readsOnly(n, index) {
  if (!n || typeof n !== "object") return true;
  if (n.t === "var") return index !== null && n.name === index.name;
  if (FREE.has(n.t) || n.t === "tpl" || (n.t === "num" && n.unit) || (n.t === "call" && NOFOLD_CALLS.has(n.name))) return false;
  return Object.values(n).every((v) => (Array.isArray(v) ? v.every((x) => readsOnly(x, index)) : readsOnly(v, index)));
}

/** `s` with every subexpression that reads nothing, or only the index of the repeat `index`, written as its number. */
function foldString(s, index = null) {
  const c = compileValue(s);
  if (c.kind !== "ok") return s;
  const edits = [];
  (function visit(n) {
    if (!n || typeof n !== "object") return;
    if (Array.isArray(n)) { n.forEach(visit); return; }
    if (n.t === "tpl") { n.parts.forEach(visit); return; }
    if (typeof n.at === "number" && n.t !== "num" && readsOnly(n, index)) {
      const v = constant(s.slice(n.at, n.end), index);
      if (v !== undefined) { edits.push([n.at, n.end, literal(v)]); return; }
    }
    if (n.t === "tern" && readsOnly(n.cond, index)) {
      const v = constant(s.slice(n.cond.at, n.cond.end), index);
      if (v !== undefined) {
        const pick = v !== 0 ? n.yes : n.no;
        const inner = foldString(`{${s.slice(pick.at, pick.end)}}`, index).slice(1, -1);
        edits.push([n.at, n.end, `(${inner})`]);
        return;
      }
    }
    for (const v of Object.values(n)) if (typeof v === "object") visit(v);
  })(c.ast);
  let o = s;
  for (const [a, b, t] of edits.sort((x, y) => y[0] - x[0])) o = o.slice(0, a) + t + o.slice(b);
  return o;
}

/** A whole value string that folded to one literal: a number (or a quoted text) in place of the string. */
function settle(s, index = null) {
  const t = foldString(s, index);
  const m = /^\{\(?(-?[0-9.]+)\)?\}$/.exec(t);
  if (m) return Number(m[1]);
  const q = /^\{\('([^'{}]*)'\)\}$/.exec(t) || /^\{'([^'{}]*)'\}$/.exec(t);
  if (q) return q[1];
  return t;
}

const FLAGS = new Set(["hidden", "disabled", "checked"]);
/** `v` with its value strings folded; `index` is the innermost repeat with an `as` and a literal count around them. */
function foldTree(v, key = null, index = null) {
  if (Array.isArray(v)) return v.map((x) => foldTree(x, key, index));
  if (isObj(v)) {
    const inner = v.type === "repeat" && typeof v.as === "string" && Number.isInteger(v.count) ? { name: v.as, count: v.count } : index;
    const o = {};
    for (const [k, x] of Object.entries(v)) o[k] = k === "expr" && typeof x === "string" ? foldString(`{${x}}`, index).slice(1, -1) : foldTree(x, k, k === "children" ? inner : index);
    return o;
  }
  if (typeof v === "string" && v.includes("{") && key !== "id") {
    const t = settle(v, index);
    return FLAGS.has(key) && typeof t === "number" ? t !== 0 : t;
  }
  return v;
}

/** A shapes group's bindings that are plain numbers now: substituted into its subtree's expressions and dropped. */
function substituteBindings(v) {
  if (Array.isArray(v)) return v.map(substituteBindings);
  if (!isObj(v)) return v;
  if (v.type === "shapes" && isObj(v.binding)) {
    const consts = {};
    for (const [k, b] of Object.entries(v.binding)) {
      const val = typeof b === "number" ? b : typeof b === "string" ? settle(b) : undefined;
      if (typeof val === "number") consts[k] = val;
    }
    if (Object.keys(consts).length) {
      const rename = (x, key) => {
        if (Array.isArray(x)) return x.map((y) => rename(y, key));
        if (isObj(x)) return Object.fromEntries(Object.entries(x).map(([k, y]) => [k, k === "expr" && typeof y === "string" ? sub(`{${y}}`).slice(1, -1) : rename(y, k)]));
        return typeof x === "string" && x.includes("{") ? settle(sub(x)) : x;
      };
      const sub = (s) => {
        const c = compileValue(s);
        if (c.kind !== "ok") return s;
        const edits = [];
        (function visit(n) {
          if (!n || typeof n !== "object") return;
          if (Array.isArray(n)) { n.forEach(visit); return; }
          if (n.t === "var" && Object.hasOwn(consts, n.name)) edits.push([n.at, n.end, literal(Math.fround(consts[n.name]))]);
          for (const w of Object.values(n)) if (typeof w === "object") visit(w);
        })(c.ast);
        let o = s;
        for (const [a, b, t] of edits.sort((x, y) => y[0] - x[0])) o = o.slice(0, a) + t + o.slice(b);
        return o;
      };
      const out = { ...v, binding: Object.fromEntries(Object.entries(v.binding).filter(([k]) => !Object.hasOwn(consts, k))) };
      if (!Object.keys(out.binding).length) delete out.binding;
      out.children = rename(v.children, "children");
      v = out;
    }
  }
  return Object.fromEntries(Object.entries(v).map(([k, x]) => [k, substituteBindings(x)]));
}

/* ------------------------------------------------------------------ step 1: an instance's parameters folded */
function foldInstances(doc, roots = true, live = false) {
  const comps = isObj(doc.components) ? doc.components : {};
  const walk = (n) => {
    if (Array.isArray(n)) { n.forEach(walk); return; }
    if (!isObj(n)) return;
    const def = typeof n.type === "string" && Object.hasOwn(comps, n.type) ? comps[n.type] : null;
    if (def && isObj(def.params)) {
      const known = {};
      for (const [k, v] of Object.entries(def.params)) if (typeof v === "number") known[k] = v;
      for (const [k, v] of Object.entries(n)) if (typeof v === "number" && Object.hasOwn(def.params, k)) known[k] = v;
      for (const [k, v] of Object.entries(n)) if (typeof v === "boolean" && Object.hasOwn(def.params, k)) known[k] = v ? 1 : 0;
      // literals the instance wrote as `{number}` count too
      for (const [k, v] of Object.entries(n)) if (typeof v === "string" && Object.hasOwn(def.params, k)) { const s = settle(v); if (typeof s === "number") known[k] = s; }
      // a parameter the instance writes as anything else (a state binding, an expression that reads) is never known,
      // whatever its definition's default: a state read never folds
      for (const [k, v] of Object.entries(n)) if (Object.hasOwn(def.params, k) && typeof v !== "number" && typeof v !== "boolean" && !(typeof v === "string" && typeof settle(v) === "number")) delete known[k];
      // a dial's `majors`, its number run's count (a repeat count is a literal): floor((ticks - 1) / major_every) + 1, 0
      // with its numbers off (every one would be hidden)
      if (Object.hasOwn(def.params, "majors") && !Object.hasOwn(n, "majors")
          && (known.labels === 0 || (Number.isInteger(known.ticks) && Number.isInteger(known.major_every))))
        n.majors = known.majors = known.labels === 0 ? 0 : Math.floor((known.ticks - 1) / Math.max(1, known.major_every)) + 1;
      // a dial's `steps`, its tick run's count: ticks - 1 (its last tick is never the run's)
      if (Object.hasOwn(def.params, "steps") && !Object.hasOwn(n, "steps") && Number.isInteger(known.ticks) && known.ticks >= 1)
        n.steps = known.steps = known.ticks - 1;
      let moved = true;
      for (let round = 0; moved && round < 12; round++) {
        moved = false;
        for (const [k, v] of Object.entries(def.params)) {
          if (Object.hasOwn(known, k) || Object.hasOwn(n, k) || typeof v !== "string" || !v.startsWith("{")) continue;
          const c = compileValue(v);
          if (c.kind !== "ok" || c.tick || !c.names.every((x) => Object.hasOwn(known, x))) continue;
          const r = evalValue(c, { lookup: (x) => known[x] });
          if (r.text || r.nil || r.missing) continue;
          known[k] = r.num;
          moved = true;
        }
      }
      // a shared instance takes only the params its parts that can show read: a folded param nothing reads costs its parse
      const read = live ? liveParams(def, n) : null;
      const wanted = (k) => !read || read.has("\0refused") || read.has(k);
      for (const [k, v] of Object.entries(known)) if (!Object.hasOwn(n, k) || typeof n[k] !== "number") {
        if ((typeof def.params[k] === "string" && wanted(k)) || Object.hasOwn(n, k)) n[k] = v;
      }
    }
    for (const v of Object.values(n)) walk(v);
  };
  if (roots) {
    walk(doc.root);
    (doc.layers || []).forEach((l) => walk(l));
  }
  // an instance inside a kept definition (a dial in a document's own gauge component) folds alike: what it writes as a
  // literal is the same in every use of that definition
  for (const [name, c] of Object.entries(comps)) if (!STD.has(name) && isObj(c)) walk(c.root);
}

/** Each std definition's computed defaults that every instance of it in `doc` states as a number, written as 0: the
 * panel never reads them, and their text costs its parse. */
function shortDefaults(doc) {
  const comps = doc.components, uses = new Map();
  const walk = (n) => {
    if (Array.isArray(n)) { n.forEach(walk); return; }
    if (!isObj(n)) return;
    if (typeof n.type === "string" && STD.has(n.type) && isObj(comps[n.type])) uses.set(n.type, [...(uses.get(n.type) ?? []), n]);
    Object.values(n).forEach(walk);
  };
  walk([doc.root, doc.layers, Object.values(comps).map((c) => (isObj(c) ? c.root : null))]);
  for (const [name, inst] of uses) {
    const params = comps[name].params;
    if (!isObj(params)) continue;
    for (const [k, v] of Object.entries(params))
      if (typeof v === "string" && v.startsWith("{") && inst.every((n) => typeof n[k] === "number")) params[k] = 0;
  }
}

/** Whether a std instance passes a param as a state binding (`{"$": key}`): written out, it would land inside an
 * expression, where a binding cannot stand; such a document keeps its instances shared. */
function bindsState(doc) {
  let found = false;
  const walk = (n) => {
    if (found || !n || typeof n !== "object") return;
    if (Array.isArray(n)) { n.forEach(walk); return; }
    if (typeof n.type === "string" && STD.has(n.type) && Object.hasOwn(doc.components, n.type))
      found = Object.entries(n).some(([k, v]) => k !== "children" && JSON.stringify(v ?? null).includes('"$"'));
    Object.values(n).forEach(walk);
  };
  walk(doc.root);
  walk(doc.layers);
  return found;
}

const refused = (doc) => check(doc).filter((f) => f.severity === "error").length;

/** `out` with its top-level keys and its definitions in `doc`'s order, new ones after: the panel reads a document in
 * order, and a definition read after the root costs it RAM (pages_sonos +270 B, nothing else changed). */
function inOrder(out, doc) {
  const order = (o, like) => {
    const r = {};
    for (const k of Object.keys(like)) if (Object.hasOwn(o, k)) r[k] = o[k];
    for (const k of Object.keys(o)) if (!Object.hasOwn(r, k)) r[k] = o[k];
    return r;
  };
  const r = order(out, doc);
  if (isObj(r.components) && isObj(doc.components)) r.components = order(r.components, doc.components);
  return r;
}

/** `doc` (a resolved document) with its std scale instances written out and folded, or where lumilangcheck refuses that,
 * with their folded params and `majors` written; `doc` itself when it holds none. */
function specialise(doc) {
  if (!isObj(doc.components) || !Object.keys(doc.components).some((k) => STD.has(k))) return doc;
  const out = bindsState(doc) ? null : written(doc);
  if (out && refused(out) <= refused(doc)) return inOrder(out, doc);
  const shared = structuredClone(doc);
  foldInstances(shared, true, true);
  shortDefaults(shared);
  return shared;
}

/** `doc` without what draws nothing, which the written-out instances carry: a class name whose class is empty, an
 * empty `class` or `style`, `hidden: false` (no class or style states `hidden`), and an empty class nothing names now. */
function withoutNoops(doc) {
  const classes = isObj(doc.classes) ? doc.classes : {};
  const empty = new Set(Object.keys(classes).filter((k) => isObj(classes[k]) && !Object.keys(classes[k]).length));
  const hides = JSON.stringify(classes).includes('"hidden"');
  const walk = (n) => {
    if (Array.isArray(n)) { n.forEach(walk); return; }
    if (!isObj(n)) return;
    if (typeof n.type === "string") {
      if (Array.isArray(n.class)) n.class = n.class.filter((c) => !(typeof c === "string" && empty.has(c)));
      if (typeof n.class === "string" && empty.has(n.class)) delete n.class;
      if (Array.isArray(n.class) && !n.class.length) delete n.class;
      if (isObj(n.style) && !Object.keys(n.style).length) delete n.style;
      if (n.hidden === false && !hides && !(isObj(n.style) && Object.hasOwn(n.style, "hidden"))) delete n.hidden;
    }
    Object.values(n).forEach(walk);
  };
  walk([doc.root, doc.layers, Object.values(doc.components ?? {})]);
  const named = JSON.stringify({ ...doc, classes: undefined });
  for (const k of empty) if (!named.includes(JSON.stringify(k).slice(1, -1))) delete classes[k];
  if (isObj(doc.classes) && !Object.keys(doc.classes).length) delete doc.classes;
  return doc;
}

/** `doc` with its std scale instances written out and folded. */
function written(doc) {
  if (!isObj(doc.components) || !Object.keys(doc.components).some((k) => STD.has(k))) return doc;
  let out = structuredClone(doc);
  const kept = {};
  for (const k of Object.keys(out.components)) if (!STD.has(k)) { kept[k] = out.components[k]; delete out.components[k]; }
  foldInstances(out);
  const ex = expand(out, NODE_TYPES);
  if (!ex.tooBig) out = ex.doc;
  if (Object.keys(kept).length) {
    // a std definition still used inside a kept definition stays, as resolved: those instances are not written out
    const keep = { ...kept };
    const used = new Set();
    const scan = (v) => { if (Array.isArray(v)) v.forEach(scan); else if (isObj(v)) { if (typeof v.type === "string") used.add(v.type); Object.values(v).forEach(scan); } };
    for (let grow = true; grow;) {
      grow = false;
      used.clear();
      scan(Object.values(keep));
      for (const t of used) if (!Object.hasOwn(keep, t) && Object.hasOwn(doc.components, t)) { keep[t] = doc.components[t]; grow = true; }
    }
    out.components = { ...(out.components || {}), ...keep };
    foldInstances(out, false);
  }
  return withoutNoops(substituteBindings(foldTree(substituteBindings(foldTree(out)))));
}

const files = process.argv.slice(2);
const text = (doc) => formatJson(`${JSON.stringify(doc, null, 2)}\n`);
if (!files.length) {
  const doc = JSON.parse(fs.readFileSync(0, "utf8"));
  process.stdout.write(text(specialise(doc)));
}
for (const f of files) {
  const doc = JSON.parse(fs.readFileSync(f, "utf8"));
  const out = specialise(doc);
  if (out !== doc) fs.writeFileSync(f, text(out));
}
