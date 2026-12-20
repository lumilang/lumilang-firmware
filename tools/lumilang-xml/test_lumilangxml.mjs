/* LumiLang's XML form against every example and fixture, and lumilang-lsp's diagnostics. @req WEB-13 */
import { readdirSync, readFileSync } from "node:fs";
import { jsonToXml, mapDiagnostics, parseXml, printJson, xmlToJson, XmlError } from "@lumilang/xml";
import { diagnose } from "@lumilang/lsp";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node tools/lumilang-xml/test_lumilangxml.mjs\n"
    + "JSON->XML->JSON equality and XML->JSON->XML stability on every lumilang/examples, lumilang/fixtures\n"
    + "and tools/lumilang-lsp/fixtures document; the source map; XML error positions; lumilang-lsp's\n"
    + "diagnostics mapped onto the XML. Needs npm ci at the repository root. Exit 1 on a failure.");
  process.exit(0);
}

const REPO = new URL("../../", import.meta.url).pathname;
const fail = [];
const ok = (cond, msg) => { if (!cond) fail.push(msg); if (!cond || process.env.VERBOSE) console.log(`${cond ? "ok  " : "FAIL"} ${msg}`); };
const read = (p) => readFileSync(`${REPO}${p}`, "utf8");
const canon = (v) => JSON.stringify(v, (_, x) => (x && typeof x === "object" && !Array.isArray(x)
  ? Object.fromEntries(Object.keys(x).sort().map((k) => [k, x[k]])) : x));
// SPEC.md's one exception: a shape's `[x, y]` holding a binding or expression comes back as `{x, y}`.
const pairAsObject = (p) => (Array.isArray(p) && p.length === 2 && !p.every((c) => typeof c === "number") ? { x: p[0], y: p[1] } : p);
const asXmlReads = (v) => JSON.parse(JSON.stringify(v, (k, x) => (x && ["line", "polygon"].includes(x.type) && Array.isArray(x.points)
  ? { ...x, points: x.points.map(pairAsObject) } : x)));

/* ---------------------------------------------------------- documents --- */

const docs = [];
const dir = (d, pick) => readdirSync(`${REPO}${d}`).sort().forEach((n) => pick(n, `${d}/${n}`));
dir("lumilang/examples", (n, p) => { try { docs.push([p, JSON.parse(read(`${p}/${n}.lumi.json`))]); } catch { /* not an example */ } });
dir("lumilang/fixtures", (n, p) => {
  if (n.endsWith(".lumi.json")) docs.push([p, JSON.parse(read(p))]);
  if (n.endsWith("_cases.json")) JSON.parse(read(p)).forEach((c, k) => c.doc && docs.push([`${p}#${k}`, c.doc]));
});
dir("tools/lumilang-lsp/fixtures", (n, p) => n.endsWith(".json") && docs.push([p, JSON.parse(read(p))]));
docs.push(["lumilang/home.lumi.json", JSON.parse(read("lumilang/home.lumi.json"))]);
ok(docs.length > 60, `found ${docs.length} documents`);

function charsHold(xml, conv) {
  for (const [ptr, e] of conv.map) {
    const v = ptr.split("/").slice(1).map((s) => s.replaceAll("~1", "/").replaceAll("~0", "~"))
      .reduce((o, k) => o?.[k], conv.json);
    if (typeof v !== "string" || !e.chars) continue;
    if (e.chars.length !== v.length + 1) return `${ptr}: ${e.chars.length} offsets for ${v.length} characters`;
    for (let k = 0; k < v.length; k++) {
      const x = xml[e.chars[k]];
      if (x !== v[k] && x !== "&" && !(v[k] === "'" && x === "'")) return `${ptr}[${k}]: XML has ${JSON.stringify(x)}, JSON ${JSON.stringify(v[k])}`;
    }
  }
  return null;
}

// A document whose value does not come back, named with its cause: the entry fails once the round trip passes.
const READS_BACK_WRONG = {
  "lumilang/examples/torture_home_full": "lumilang-xml writes its `components` as one object-literal attribute whose line and polygon points read back as [x, y]",
};
let unmapped = 0, bad = 0;
for (const [name, doc] of docs) {
  const xml = jsonToXml(doc);
  let conv;
  try { conv = xmlToJson(xml); } catch (e) { ok(false, `${name}: its own XML does not parse (${e.message})`); continue; }
  const same = canon(conv.json) === canon(asXmlReads(doc));
  if (name in READS_BACK_WRONG) ok(!same, `${name}: its round trip passes now: delete its READS_BACK_WRONG entry`);
  else ok(same, `${name}: JSON -> XML -> JSON is the same value`);
  ok(jsonToXml(conv.json) === xml, `${name}: XML -> JSON -> XML is the same text`);
  ok(conv.text === JSON.stringify(conv.json, null, 2), `${name}: printJson is JSON.stringify(doc, null, 2)`);
  unmapped += [...conv.jsonMap.keys()].filter((p) => !conv.map.has(p)).length;
  const why = charsHold(xml, conv);
  if (why) { bad++; ok(false, `${name}: ${why}`); }
}
ok(unmapped === 0, `every JSON path of every document has an XML span (${unmapped} without)`);
ok(bad === 0, "every mapped string's characters read back from the XML");

/* ------------------------------------------- the SPEC.md example, by hand --- */

const spec = readFileSync(new URL("SPEC.md", import.meta.resolve("@lumilang/xml")), "utf8");
const block = (lang) => spec.split(`\`\`\`${lang}\n`)[1].split("```")[0];
const specXml = block("xml");
const specConv = xmlToJson(specXml);
ok(canon(specConv.json) === canon(JSON.parse(block("json"))), "SPEC.md's XML example converts to its JSON example");
ok(jsonToXml(JSON.parse(block("json"))) === specXml, "... and its JSON example prints as its XML example");

const handXml = `<?xml version="1.0"?>
<!-- written by hand: single quotes, entities, CDATA, comments, loose spacing -->
<lumilang version='1'   id="hand">
  <col class="card  {on == 1 ? 'lit' : ''}" gap = '0'>
    <label id="t">Temp &amp; <![CDATA[<humidity>]]></label>
    <box height="{rail &lt; 10 ? 0 : rail * 2}" on.tap.emit="{$=.verb}" on.hold.emit='x'/>
    <label text="{temp_txt}" when.wide.font="display"/>
  </col>
</lumilang>`;
const hand = xmlToJson(handXml);
ok(charsHold(handXml, hand) === null, `every hand-written string reads back from its XML characters (${charsHold(handXml, hand)})`);
const once = jsonToXml(hand.json);
ok(jsonToXml(xmlToJson(once).json) === once, "hand-written XML -> JSON -> XML is stable after one pass");
ok(hand.json.root.children[0].text === "Temp & <humidity>", `element text decodes entities and CDATA (${JSON.stringify(hand.json.root.children[0].text)})`);
ok(canon(hand.json.root.children[1].on) === canon({ tap: { emit: { $: ".verb" } }, hold: { emit: "x" } }), "dotted attributes build one object");
ok(canon(hand.json.root.class) === canon(["card", "{on == 1 ? 'lit' : ''}"]), "class is a token list, a value string one token");
ok(hand.json.root.gap === 0 && hand.json.lumilang === 1, "a number attribute is a number");

const span = (conv, ptr, which = "value") => conv.map.get(ptr)?.[which];
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);
const idx = (s, needle, from = 0) => { const i = s.indexOf(needle, from); if (i < 0) throw new Error(`no ${needle}`); return i; };
const tv = idx(handXml, "{temp_txt}");
ok(eq(span(hand, "/root/children/2/text"), [tv, tv + 10]), "an attribute's value maps to the attribute value's span");
ok(eq(span(hand, "/root/children/2/text", "key"), [tv - 6, tv - 2]), "... and its key to the attribute name");
ok(hand.json.root.children[2].text === "{temp_txt}" && hand.json.root.children[1].height === "{rail < 10 ? 0 : rail * 2}", "a value string reads back as written");
const ex = hand.map.get("/root/children/1/height");
const rail2 = idx(handXml, "rail * 2");
ok(ex.chars[hand.json.root.children[1].height.indexOf("rail * 2")] === rail2,
  "a character after an entity inside a value string maps to its own XML offset");
ok(eq(span(hand, "/root/children/1/on/hold/emit", "key"), [idx(handXml, "hold.emit") + 5, idx(handXml, "hold.emit") + 9]),
  "a dotted name's last part is that key's span");
const pick = "{on == 1 ? 'lit' : ''}";
ok(eq(span(hand, "/root/class/1"), [idx(handXml, pick), idx(handXml, pick) + pick.length]), "a value string inside class maps to its token");

const proto = { lumilang: 1, id: "constructor", root: { type: "label", toString: "hasOwnProperty", constructor: "x", text: "valueOf" } };
ok(canon(xmlToJson(jsonToXml(proto)).json) === canon(proto), "keys and values named like Object.prototype members round-trip");

/* -------------------------------------------- inline style (UI-52) --- */

const styleXml = `<lumilang version="1" id="s">\n  <box class="card" style=" background-color: surface-3 ;border-radius:2mm; text: 'a;b'; when.wide.height: 9mm; "/>\n</lumilang>`;
const sx = xmlToJson(styleXml);
ok(canon(sx.json.root.style) === canon({ "background-color": "surface-3", "border-radius": "2mm", text: "a;b", when: { wide: { height: "9mm" } } }),
  `style="..." declarations build the node's style object (${JSON.stringify(sx.json.root.style)})`);
ok(charsHold(styleXml, sx) === null, "every character of a style declaration reads back from the XML");
ok(eq(span(sx, "/root/style/border-radius"), [idx(styleXml, "2mm"), idx(styleXml, "2mm") + 3]), "a declaration's value maps to its span");
ok(eq(span(sx, "/root/style/border-radius", "key"), [idx(styleXml, "border-radius"), idx(styleXml, "border-radius") + 13]), "... and its name to its key");
ok(eq(span(sx, "/root/style/when/wide/height", "key"), [idx(styleXml, "height: 9mm"), idx(styleXml, "height: 9mm") + 6]), "a dotted declaration's last part is its key");
ok(jsonToXml(sx.json).includes(`style="background-color: surface-3; border-radius: 2mm; text: 'a;b'; when.wide.height: 9mm"`), "jsonToXml writes a style object as declarations");
// @req UI-54 - a state body is nested like `when`: dotted, in a class's attributes and inside style="...".
const stateXml = '<lumilang version="1" id="s">\n  <classes>\n    <class name="key" background-color="surface-2" states.pressed.background-color="surface-3" states.disabled.background-opacity="40"/>\n  </classes>\n  <row class="key" style="states.checked.color: on-accent"/>\n</lumilang>';
const stateJson = xmlToJson(stateXml).json;
ok(canon(stateJson.classes.key.states) === canon({ pressed: { "background-color": "surface-3" }, disabled: { "background-opacity": 40 } })
  && canon(stateJson.root.style) === canon({ states: { checked: { color: "on-accent" } } }), "states read as nested objects, in a class and in style");
ok(canon(xmlToJson(jsonToXml(stateJson)).json) === canon(stateJson), "states round-trip");
ok(canon(xmlToJson('<lumilang version="1"><box style="{background-color=accent}"/></lumilang>').json.root.style) === canon({ "background-color": "accent" }), "a style opening with { is the value syntax");
refuse('<lumilang id="x">\n  <box style="bg: accent; radius 2mm"/>\n</lumilang>', 2, 27, /expected : after radius 2mm/);
refuse('<lumilang id="x">\n  <box style="bg: accent; bg: ok"/>\n</lumilang>', 2, 27, /bg is given twice/);

// @req UI-59 - a shapes group: <shapes> holding node elements, its binding and a class picked by a value string.
const shapesJ = { lumilang: 1, id: "g", root: { type: "shapes", width: "8mm", height: "30mm",
  binding: { level: { expr: "lvl + 4*sin(tick/3)", ease: "follow" } },
  children: [{ type: "repeat", count: 14, children: [{ type: "box", at: { x: 50, y: "{100 - i * 7}" },
    class: "{level > i ? 'lit' : 'dim'}" }] }] } };
const shapesXml = jsonToXml(shapesJ);
ok(shapesXml.includes("<shapes ") && shapesXml.includes(`class="{level > i ? 'lit' : 'dim'}"`), "a shapes group writes as <shapes> and its class pick as written");
ok(canon(xmlToJson(shapesXml).json) === canon(shapesJ), "a shapes group round-trips");

// @req UI-69 - a component's own styles: an optional first <classes> in its <component>, at its pointer.
const ownJson = { lumilang: 1, id: "o", components: { meter: { params: { look: "cell" }, classes: { cell: { "background-color": "accent" }, dim: { "background-opacity": 25 } },
  root: { type: "box", id: "b", class: ["cell", "dim"] } } }, root: { type: "meter", id: "m" } };
const ownXml = jsonToXml(ownJson);
ok(ownXml.includes('<component name="meter" params.look="cell">\n      <classes>\n        <class name="cell"') && !ownXml.includes(' classes.'), "a component's classes write as a <classes> element before its root");
const ownBack = xmlToJson(ownXml);
ok(canon(ownBack.json) === canon(ownJson), "a component's classes round-trip");
ok(ownXml.slice(...ownBack.map.get("/components/meter/classes/dim").value) .startsWith('<class name="dim"'), "the source map places a component's class");
refuse('<lumilang id="x">\n  <components>\n    <component name="m">\n      <box id="a"/>\n      <classes/>\n    </component>\n  </components>\n</lumilang>', 5, 7, /holds an optional <classes>, then one root element/);

/* ------------------------------------------- a shape's points (UI-43, UI-50) --- */

const ptsXml = `<lumilang version="1" id="p">
  <polygon>
    <points>0,100 0,40</points>
    <point x="100" y="{40 + lvl}"/>
    <repeat count="4" period="2000">
      <point x="{i * 25}" y="{50 + 25 * progress}"/>
    </repeat>
    <points kind="polar">
      26,-9.5 40,-10.7
    </points>
    <point radius="{r}" angle="90"/>
  </polygon>
</lumilang>`;
const pc = xmlToJson(ptsXml);
ok(canon(pc.json.root.points) === canon([[0, 100], [0, 40], { x: 100, y: "{40 + lvl}" },
  { repeat: { count: 4, period: 2000, x: "{i * 25}", y: "{50 + 25 * progress}" } },
  { radius: 26, angle: -9.5 }, { radius: 40, angle: -10.7 }, { radius: "{r}", angle: 90 }]),
`<points>, <point> and <repeat> mix in order into points (${JSON.stringify(pc.json.root.points)})`);
ok(!("children" in pc.json.root), "a shape's point elements are not its children");
ok(eq(span(pc, "/root/points/1/1"), [idx(ptsXml, "40</points>"), idx(ptsXml, "40</points>") + 2]), "a number in <points> maps to its characters");
ok(eq(span(pc, "/root/points/5/angle"), [idx(ptsXml, "-10.7"), idx(ptsXml, "-10.7") + 5]), "... and a polar pair's angle to its own");
ok(eq(span(pc, "/root/points/3/repeat/count", "key"), [idx(ptsXml, "count="), idx(ptsXml, "count=") + 5]), "a repeat's count maps to its attribute");
ok(charsHold(ptsXml, pc) === null, "every point expression's characters read back from the XML");
const ptsBack = jsonToXml(pc.json);
ok(ptsBack.includes('<points>0,100 0,40</points>\n    <point x="100" y="{40 + lvl}"/>\n    <repeat count="4" period="2000">')
  && ptsBack.includes('<points kind="polar">26,-9.5 40,-10.7</points>\n    <point radius="{r}" angle="90"/>'),
  `jsonToXml picks <points> for number runs, <point> for the rest, <repeat> for generated ones:\n${ptsBack}`);
ok(jsonToXml({ lumilang: 1, root: { type: "line", points: [[0, "{a}"], { x: 1, y: 2 }] } }).includes('<point x="0" y="{a}"/>\n    <point x="1" y="2"/>'),
  "an [x, y] holding a value string is a <point>, and so is a number-only {x, y}");
const noForm = (doc) => { try { jsonToXml(doc); return false; } catch (err) { return err instanceof TypeError; } };
ok(noForm({ lumilang: 1, root: { type: "line", points: [[1, 2, 3]] } }) && noForm({ lumilang: 1, root: { type: "line", points: "x" } }),
  "a points value with no element form is a TypeError, not a packed attribute");
refuse('<lumilang id="x">\n  <line points="[0,0 1,1]"/>\n</lumilang>', 2, 9, /points are <point>, <points> and <repeat> elements/);
refuse('<lumilang id="x">\n  <line><points>0,0 1,{a}</points></line>\n</lumilang>', 2, 21, /1,\{a\} is not a number pair/);
refuse('<lumilang id="x">\n  <line><points kind="cartesian">0,0</points></line>\n</lumilang>', 2, 23, /kind is "polar"/);
refuse('<lumilang id="x">\n  <line><repeat count="2"><point x="1" y="1"/><point x="2" y="2"/></repeat></line>\n</lumilang>', 2, 47, /holds one <point>/);
refuse('<lumilang id="x">\n  <line><repeat x="1"><point x="2" y="1"/></repeat></line>\n</lumilang>', 2, 30, /x is given twice/);

/* ---------------------------------------------------------- XML errors --- */

function refuse(xml, line, column, like) {
  try { xmlToJson(xml); ok(false, `refused: ${JSON.stringify(xml)}`); } catch (e) {
    ok(e instanceof XmlError && e.line === line && e.column === column && like.test(e.reason),
      `${JSON.stringify(xml).slice(0, 48)} -> ${e.message}`);
  }
}
refuse('<lumilang id="x">\n  <box>\n</lumilang>', 3, 1, /does not close <box>/);
refuse('<lumilang id="x">\n  <box w="a<b"/>\n</lumilang>', 2, 10, /unexpected character/);
refuse('<lumilang id="x">\n  <box w="&nope;"/>\n</lumilang>', 2, 11, /unknown entity/);
refuse('<lumilang id="x" id="y"/>', 1, 18, /given twice/);
refuse('<lumilang id="x">\n  <box>hello</box>\n</lumilang>', 2, 8, /text belongs in a <label> or a <button>/);
ok(xmlToJson('<lumilang version="1" id="b"><button id="up">Up</button></lumilang>').json.root.text === "Up", "a <button>'s text content is its text");
refuse('<lumilang id="x">\n  <box h="{a=1"/>\n</lumilang>', 2, 11, /unterminated \{/);   // an object; an open value string reads as written, for the checker
refuse('<lumilang id="x">\n  <box on="{}" on.tap.emit="a"/>\n</lumilang>', 2, 16, /on is given twice/);
refuse('<lumilang id="x">\n  <box/>\n  <col/>\n</lumilang>', 3, 4, /root is given twice/);
refuse('<lumilang id="x">\n  <box', 2, 7, /Expecting/);
refuse('<lumilang id="x"/>text', 1, 19, /Redundant input/);
refuse('<doc/>', 1, 2, /document element is <lumilang>/);
refuse('<lumilang id="&constructor;"/>', 1, 15, /unknown entity/);

const half = parseXml('<lumilang id="x">\n  <col>\n    <label text="{t}" \n    <box/>\n  </col>\n</lumilang>');
ok(half.errors.length > 0 && half.root?.kids[0]?.tag === "col" && half.root.kids[0].kids[0]?.attrs[0]?.name === "text",
  `half-typed XML still yields its elements and attributes, with the error (${half.errors[0]?.message})`);

/* --------------------------------------------------------- diagnostics --- */

/* lumilang-lsp's own diagnose(), with offsets for positions: the JSON ranges it publishes. */
const jsonDiagnostics = (text) => diagnose({ uri: "file:///t.lumi.json", getText: () => text, positionAt: (o) => o });

function onXml(fixture) {
  const xml = jsonToXml(JSON.parse(read(`tools/lumilang-lsp/fixtures/${fixture}`)));
  const conv = xmlToJson(xml);
  const diags = jsonDiagnostics(conv.text).filter((d) => d.severity === 1);
  return { xml, conv, mapped: mapDiagnostics(conv, diags) };
}

const u = onXml("unknown-property.lumi.json");
const txet = u.mapped.find((d) => /`txet` is not a property/.test(d.message));
ok(!!txet && txet.range.start === idx(u.xml, "txet="), `an unknown property lands on its attribute (${txet?.range.start} vs ${idx(u.xml, "txet=")})`);

const d = onXml("duplicate-id.lumi.json");
const again = d.mapped.find((x) => /already used/.test(x.message));
const second = idx(d.xml, 'id="a"', idx(d.xml, 'id="a"') + 1) + 4;
ok(!!again && again.range.start === second && again.range.end === second + 1,
  `a duplicate id lands on the second id's value (${again?.range.start}..${again?.range.end}, want ${second})`);

const sXml = '<lumilang version="1" id="s">\n  <box width="fill" style="background-color: accent; align: middle"/>\n</lumilang>';
const sConv = xmlToJson(sXml);
const sBad = mapDiagnostics(sConv, jsonDiagnostics(sConv.text).filter((x) => x.severity === 1)).find((x) => /middle/.test(x.message));
ok(!!sBad && sXml.slice(sBad.range.start, sBad.range.end) === "middle", `a bad value inside style="..." lands on it (${sBad && JSON.stringify(sXml.slice(sBad.range.start, sBad.range.end))})`);

const c = onXml("complete.lumi.json");
ok(c.mapped.length === 0, "a clean LSP fixture maps to no error");

const e = onXml("expr-error.lumi.json");
const on = (re) => { const x = e.mapped.find((m) => re.test(m.message)); return x && e.xml.slice(x.range.start, x.range.end); };
ok(on(/`&` is not an operator/) === "&amp;", `an expression error after entities lands on them in the attribute (${JSON.stringify(on(/is not an operator/))})`);
ok(on(/`cso` is not a function/) === "cso", `an unknown function lands on its name inside its value string (${JSON.stringify(on(/is not a function/))})`);
const early = e.mapped.filter((m) => /the expression ends too early/.test(m.message));
ok(early.length && early.every((m) => e.xml[m.range.start] === "}" && e.xml[m.range.start - 1] === " "),
  "an error inside a value string lands on its character");

ok(printJson({ a: "é\"\n😀" }).text === JSON.stringify({ a: "é\"\n😀" }, null, 2), "printJson escapes as JSON.stringify does");

console.log(fail.length ? `\n${fail.length} failure(s)` : `\nall passed (${docs.length} documents)`);
process.exit(fail.length ? 1 : 0);
