/* LumiLang's XML form against every example and fixture, and lumilang-lsp's diagnostics. @req WEB-13 */
import { readdirSync, readFileSync } from "node:fs";
import { jsonToXml, mapDiagnostics, parseXml, printJson, xmlToJson, XmlError } from "./lumilangxml.js";
import { diagnose } from "../lumilang-lsp/lsp.js";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node tools/lumilang-xml/test_lumilangxml.js\n"
    + "JSON->XML->JSON equality and XML->JSON->XML stability on every lumilang/examples, lumilang/fixtures\n"
    + "and tools/lumilang-lsp/fixtures document; the source map; XML error positions; lumilang-lsp's\n"
    + "diagnostics mapped onto the XML. Needs npm ci --prefix lumilang, tools/lumilang-lsp and tools/lumilang-xml. Exit 1 on a failure.");
  process.exit(0);
}

const HERE = new URL(".", import.meta.url).pathname;
const REPO = new URL("../../", import.meta.url).pathname;
const fail = [];
const ok = (cond, msg) => { if (!cond) fail.push(msg); if (!cond || process.env.VERBOSE) console.log(`${cond ? "ok  " : "FAIL"} ${msg}`); };
const read = (p) => readFileSync(`${REPO}${p}`, "utf8");
const canon = (v) => JSON.stringify(v, (_, x) => (x && typeof x === "object" && !Array.isArray(x)
  ? Object.fromEntries(Object.keys(x).sort().map((k) => [k, x[k]])) : x));

/* ---------------------------------------------------------- documents --- */

const docs = [];
const dir = (d, pick) => readdirSync(`${REPO}${d}`).sort().forEach((n) => pick(n, `${d}/${n}`));
dir("lumilang/examples", (n, p) => { try { docs.push([p, JSON.parse(read(`${p}/${n}.lumi.json`))]); } catch { /* not an example */ } });
dir("lumilang/fixtures", (n, p) => {
  if (n.endsWith(".lumi.json")) docs.push([p, JSON.parse(read(p))]);
  if (n.endsWith("_cases.json")) JSON.parse(read(p)).forEach((c, k) => c.doc && docs.push([`${p}#${k}`, c.doc]));
});
dir("tools/lumilang-lsp/fixtures", (n, p) => docs.push([p, JSON.parse(read(p))]));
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

let unmapped = 0, bad = 0;
for (const [name, doc] of docs) {
  const xml = jsonToXml(doc);
  let conv;
  try { conv = xmlToJson(xml); } catch (e) { ok(false, `${name}: its own XML does not parse (${e.message})`); continue; }
  ok(canon(conv.json) === canon(doc), `${name}: JSON -> XML -> JSON is the same value`);
  ok(jsonToXml(conv.json) === xml, `${name}: XML -> JSON -> XML is the same text`);
  ok(conv.text === JSON.stringify(conv.json, null, 2), `${name}: printJson is JSON.stringify(doc, null, 2)`);
  unmapped += [...conv.jsonMap.keys()].filter((p) => !conv.map.has(p)).length;
  const why = charsHold(xml, conv);
  if (why) { bad++; ok(false, `${name}: ${why}`); }
}
ok(unmapped === 0, `every JSON path of every document has an XML span (${unmapped} without)`);
ok(bad === 0, "every mapped string's characters read back from the XML");

/* ------------------------------------------- the SPEC.md example, by hand --- */

const spec = readFileSync(`${HERE}SPEC.md`, "utf8");
const block = (lang) => spec.split(`\`\`\`${lang}\n`)[1].split("```")[0];
const specXml = block("xml");
const specConv = xmlToJson(specXml);
ok(canon(specConv.json) === canon(JSON.parse(block("json"))), "SPEC.md's XML example converts to its JSON example");
ok(jsonToXml(JSON.parse(block("json"))) === specXml, "... and its JSON example prints as its XML example");

const handXml = `<?xml version="1.0"?>
<!-- written by hand: single quotes, entities, CDATA, comments, loose spacing -->
<lumilang version='1'   id="hand">
  <col class="card  {on eq=1 then=lit}" gap = '0'>
    <label id="t">Temp &amp; <![CDATA[<humidity>]]></label>
    <box h="{= rail &lt; 10 ? 0 : rail * 2}" on.tap.emit="{.verb}" on.hold.emit='x'/>
    <label text="{temp_txt}" when.wide.font="display"/>
  </col>
</lumilang>`;
const hand = xmlToJson(handXml);
ok(charsHold(handXml, hand) === null, `every hand-written string reads back from its XML characters (${charsHold(handXml, hand)})`);
const once = jsonToXml(hand.json);
ok(jsonToXml(xmlToJson(once).json) === once, "hand-written XML -> JSON -> XML is stable after one pass");
ok(hand.json.root.children[0].text === "Temp & <humidity>", `element text decodes entities and CDATA (${JSON.stringify(hand.json.root.children[0].text)})`);
ok(canon(hand.json.root.children[1].on) === canon({ tap: { emit: { $: ".verb" } }, hold: { emit: "x" } }), "dotted attributes build one object");
ok(canon(hand.json.root.s) === canon(["card", { $: "on", eq: 1, then: "lit" }]), "class is a token list, conditions included");
ok(hand.json.root.gap === 0 && hand.json.lumilang === 1, "a number attribute is a number");

const span = (conv, ptr, which = "value") => conv.map.get(ptr)?.[which];
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);
const idx = (s, needle, from = 0) => { const i = s.indexOf(needle, from); if (i < 0) throw new Error(`no ${needle}`); return i; };
const tv = idx(handXml, "{temp_txt}");
ok(eq(span(hand, "/root/children/2/text"), [tv, tv + 10]), "an attribute's value maps to the attribute value's span");
ok(eq(span(hand, "/root/children/2/text", "key"), [tv - 6, tv - 2]), "... and its key to the attribute name");
ok(eq(span(hand, "/root/children/2/text/$"), [tv + 1, tv + 9]), "a binding's key maps inside the braces");
const ex = hand.map.get("/root/children/1/h/expr");
const rail2 = idx(handXml, "rail * 2");
ok(ex.chars[hand.json.root.children[1].h.expr.indexOf("rail * 2")] === rail2,
  "a character after an entity inside an expression maps to its own XML offset");
ok(eq(span(hand, "/root/children/1/on/hold/emit", "key"), [idx(handXml, "hold.emit") + 5, idx(handXml, "hold.emit") + 9]),
  "a dotted name's last part is that key's span");
ok(eq(span(hand, "/root/s/1/then"), [idx(handXml, "lit}"), idx(handXml, "lit}") + 3]), "a value inside class maps to its token");

const proto = { lumilang: 1, id: "constructor", root: { t: "label", toString: "hasOwnProperty", constructor: "x", text: "valueOf" } };
ok(canon(xmlToJson(jsonToXml(proto)).json) === canon(proto), "keys and values named like Object.prototype members round-trip");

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
refuse('<lumilang id="x" id="y"/>', 1, 15, /given twice/);
refuse('<lumilang id="x">\n  <box>hello</box>\n</lumilang>', 2, 8, /text belongs in a <label>/);
refuse('<lumilang id="x">\n  <box h="{= a"/>\n</lumilang>', 2, 11, /unterminated \{/);
refuse('<lumilang id="x">\n  <box on="{}" on.tap.emit="a"/>\n</lumilang>', 2, 16, /on is given twice/);
refuse('<lumilang id="x">\n  <box/>\n  <col/>\n</lumilang>', 3, 4, /root is given twice/);
refuse('<lumilang id="x">\n  <box', 2, 7, /Expecting/);
refuse('<lumilang id="x"/>text', 1, 16, /Redundant input/);
refuse('<doc/>', 1, 2, /document element is <lumilang>/);
refuse('<lumilang id="&constructor;"/>', 1, 12, /unknown entity/);

const half = parseXml('<lumilang id="x">\n  <col>\n    <label text="{t}" \n    <box/>\n  </col>\n</lumilang>');
ok(half.errors.length > 0 && half.root?.kids[0]?.tag === "col" && half.root.kids[0].kids[0]?.attrs[0]?.name === "text",
  `half-typed XML still yields its elements and attributes, with the error (${half.errors[0]?.message})`);

/* --------------------------------------------------------- diagnostics --- */

/* lumilang-lsp's own diagnose(), with offsets for positions: the JSON ranges it publishes. */
const jsonDiagnostics = (text) => diagnose({ getText: () => text, positionAt: (o) => o });

function onXml(fixture) {
  const xml = jsonToXml(JSON.parse(read(`tools/lumilang-lsp/fixtures/${fixture}`)));
  const conv = xmlToJson(xml);
  const diags = jsonDiagnostics(conv.text).filter((d) => d.severity === 1);
  return { xml, conv, mapped: mapDiagnostics(conv, diags) };
}

const u = onXml("unknown-property.lumi.json");
const txet = u.mapped.find((d) => /"txet" is not a property/.test(d.message));
ok(!!txet && txet.range.start === idx(u.xml, "txet="), `an unknown property lands on its attribute (${txet?.range.start} vs ${idx(u.xml, "txet=")})`);

const d = onXml("duplicate-id.lumi.json");
const again = d.mapped.find((x) => /already used/.test(x.message));
const second = idx(d.xml, "<label", idx(d.xml, "<label") + 1);
ok(!!again && again.range.start === second && d.xml.slice(again.range.end - 8, again.range.end) === "</label>",
  `a walker-path message (root/1) covers the second <label> element (${again?.range.start}..${again?.range.end})`);

const c = onXml("complete.lumi.json");
ok(c.mapped.length === 0, "a clean LSP fixture maps to no error");

/* An expression error at a character: lumilangcheck names the position, the LSP's JSON range points there. */
const exprXml = readFileSync(`${HERE}fixtures/expr-error.lumi.xml`, "utf8");
const exprConv = xmlToJson(exprXml);
const bogus = jsonDiagnostics(exprConv.text).find((x) => /unknown unit suffix at position (\d+)/.test(x.message));
ok(!!bogus, `lumilangcheck refuses the expression (${bogus?.message})`);
const pos = Number(/position (\d+)/.exec(bogus?.message || "position 0")[1]);
const jsonExpr = exprConv.jsonMap.get("/root/children/0/h/expr");
const at = jsonExpr.value[0] + 1 + pos;
const [mapped] = mapDiagnostics(exprConv, [{ ...bogus, range: { start: at, end: at + 3 } }]);
const want = idx(exprXml, "3px");
ok(mapped.range.start === want && mapped.range.end === want + 3,
  `... and the error lands on 3px inside the XML attribute (${mapped.range.start}..${mapped.range.end}, want ${want}..${want + 3})`);
const naive = exprConv.map.get("/root/children/0/h/expr").value[0] + pos;
ok(naive !== want, `... where counting characters without the entities would miss (${naive})`);

ok(printJson({ a: "é\"\n😀" }).text === JSON.stringify({ a: "é\"\n😀" }, null, 2), "printJson escapes as JSON.stringify does");

console.log(fail.length ? `\n${fail.length} failure(s)` : `\nall passed (${docs.length} documents)`);
process.exit(fail.length ? 1 : 0);
