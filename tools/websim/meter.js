/* Per call, scope and widget counts from a wasmmeter.py module. @req MEA-3 */

// Must match wasmmeter.py's DEFAULT_SCOPES and RECORDS_SCOPES: a draw scope and the scope naming its @@W line, one arg.
const ROW_OF_DRAW = { lv_obj_redraw: "dump_plane_row", tree_draw: "tree_dump_fields" };
const ROWS = new Set(Object.values(ROW_OF_DRAW));

/** null for an unmetered module; pass it to wasi.js's run()/resident(). */
export function createMeter(module) {
  const sec = WebAssembly.Module.customSections(module, "meter.scopes");
  if (!sec.length) return null;
  const names = new TextDecoder().decode(sec[0]).split("\n");
  let count = null;
  let base, stack, depth, scopes, draws, order, rows, drawn;
  const now = () => (count ? Number(count.value) : 0);

  const reset = () => {
    base = now();
    stack = [];
    depth = names.map(() => 0);
    scopes = Object.fromEntries(names.map((n) => [n, 0]));
    draws = new Map();
    order = [];
    rows = 0;
    drawn = 0;
  };
  reset();

  const enter = (id, arg) => {
    depth[id]++;
    stack.push({ id, arg, t0: now(), inner: 0 });
    // A row asked for inside another (a records screen's text reads its records' rows) is no @@W line of its own.
    if (ROWS.has(names[id]) && rows++ === 0) order.push(`${names[id]}:${arg}`);
  };
  const leave = (id) => {
    const f = stack.pop();
    const span = now() - f.t0;
    if (--depth[id] === 0) scopes[names[id]] += span;
    if (ROWS.has(names[id])) rows--;
    const row = ROW_OF_DRAW[names[id]];
    if (!row) return;
    const key = `${row}:${f.arg}`;
    draws.set(key, (draws.get(key) || 0) + span - f.inner);
    let enclosed = false;
    for (let frame = stack.length - 1; frame >= 0 && !enclosed; frame--) {
      enclosed = Boolean(ROW_OF_DRAW[names[stack[frame].id]]);
      if (enclosed) stack[frame].inner += span;
    }
    if (!enclosed) drawn += span;
  };

  // widgets[i].node indexes the tree dump's @@W lines, -1 for none; obj is an object's address or a record's index;
  // drawn: the outermost draws of either kind, which the widgets' draws sum to.
  const read = () => ({
    total: now() - base,
    scopes: { ...scopes },
    drawn,
    widgets: [...draws].map(([key, draw]) => ({ obj: Number(key.split(":")[1]), draw, node: order.indexOf(key) })),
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
