/* Per call, scope and widget counts from a wasmmeter.py module. @req MEA-3 */

// Must match names in wasmmeter.py's DEFAULT_SCOPES.
const DRAW = "lv_obj_redraw";
const WIDGET = "widget_text";

/** null for an unmetered module; pass it to wasi.js's run()/resident(). */
export function createMeter(module) {
  const sec = WebAssembly.Module.customSections(module, "meter.scopes");
  if (!sec.length) return null;
  const names = new TextDecoder().decode(sec[0]).split("\n");
  let count = null;
  let base, stack, depth, scopes, draws, order;
  const now = () => (count ? Number(count.value) : 0);

  const reset = () => {
    base = now();
    stack = [];
    depth = names.map(() => 0);
    scopes = Object.fromEntries(names.map((n) => [n, 0]));
    draws = new Map();
    order = [];
  };
  reset();

  const enter = (id, arg) => {
    depth[id]++;
    stack.push({ id, arg, t0: now(), inner: 0 });
    if (names[id] === WIDGET) order.push(arg);
  };
  const leave = (id) => {
    const f = stack.pop();
    const span = now() - f.t0;
    if (--depth[id] === 0) scopes[names[id]] += span;
    if (names[id] !== DRAW) return;
    draws.set(f.arg, (draws.get(f.arg) || 0) + span - f.inner);
    for (let i = stack.length - 1; i >= 0; i--) {
      if (names[stack[i].id] === DRAW) { stack[i].inner += span; break; }
    }
  };

  // widgets[i].node indexes the tree dump's @@W lines, -1 for none.
  const read = () => ({
    total: now() - base,
    scopes: { ...scopes },
    widgets: [...draws].map(([obj, draw]) => ({ obj, draw, node: order.indexOf(obj) })),
  });

  return {
    names,
    imports: { meter: { enter, leave } },
    bind(exports) { count = exports.meter_count; base = now(); },
    reset,
    read,
    measure(fn) { reset(); const result = fn(); return { result, meter: read() }; },
  };
}
