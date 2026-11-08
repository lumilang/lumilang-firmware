/* `bind` through render.wasm: real touch samples on the real slider and arc objects. A finger writes the key every
 * move, continuous, holds a server value back, lands on a fractional step, and reports nothing. @req UI-141
 *
 *   node panel/test/test_bind_gesture.mjs [render.wasm]
 */
import { touchPanels } from "./touch_panel.mjs";

const { panel, check, fail } = await touchPanels("test_bind", process.argv[2]);
const BOUND = { $: "sp", min: 16, max: 30, step: 0.5 };
const READERS = [
  { type: "bar", id: "level", width: 200, height: 12, value: { $: "sp", min: 16, max: 30 } },
  { type: "label", id: "snapped", text: "{sp}" },
  { type: "label", id: "raw", text: "{fixed(sp, 2)}" }];
const doc = (control) => ({ lumilang: 1, id: "bind", root: { type: "col", padding: 20, gap: 8, children: [control, ...READERS] } });

async function slider() {
  const harness = await panel(doc({ type: "slider", id: "control", width: 200, height: 20, bind: BOUND }));
  harness.setState({ sp: 20 });
  const box = harness.frame(1000, null, false).w.control;
  const y = Math.round(box.y + box.h / 2), at = (px) => `${box.x + px},${y},`;
  const moves = [harness.frame(50, `${at(150)}1`), harness.frame(50, `${at(103)}1`)];   /* the press lands far off the knob */
  check(moves[1].w.raw.text === "23.21" && moves[1].w.snapped.text === "23",
    `a move writes the key continuously and a label reads the step (${moves[1].w.raw.text}, ${moves[1].w.snapped.text}; want 23.21, 23)`);
  harness.setState({ sp: 17 });
  const held = harness.frame(50, `${at(105)}1`);
  check(held.w.raw.text === "23.35" && held.w.snapped.text === "23.5", `a server value waits for the lift (${held.w.raw.text}; want 23.35)`);
  const fill = held.w.level.value;
  const off = harness.frame(50, `${at(105)}0`);
  const reports = [...moves, held, off].flatMap((frame) => frame.fev);
  check(off.w.raw.text === "23.50", `a release lands on 0.5 (${off.w.raw.text}; want 23.50, bar ${fill})`);
  check(reports.length === 0, `bind reports nothing (${JSON.stringify(reports)})`);
}

async function arc() {
  const harness = await panel(doc({ type: "arc", id: "control", width: 120, height: 120, bind: BOUND }));
  harness.setState({ sp: 20 });
  const box = harness.frame(1000, null, false).w.control;
  const middle = (axis, side) => box[axis] + side / 2;
  const top = `${middle("x", box.w)},${box.y + 2},`, right = `${box.x + box.w - 3},${middle("y", box.h)},`;
  const frames = [harness.frame(50, `${top}1`), harness.frame(50, `${right}1`)];
  const live = Number(frames[1].w.raw.text);
  check(live > 27.6 && live < 27.75, `a finger on the ring writes the key by its angle (${live}; want 27.67, three o'clock of 135 for 270)`);
  const off = harness.frame(50, `${right}0`);
  check(off.w.raw.text === "27.50", `and lands on the step (${off.w.raw.text}; want 27.50)`);
  check([...frames, off].flatMap((frame) => frame.fev).length === 0, "bind reports nothing");
}

await slider();
await arc();
process.exitCode = fail.length ? 1 : 0;
