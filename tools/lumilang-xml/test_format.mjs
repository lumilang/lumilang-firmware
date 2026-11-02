/* The formatter (format.js) on every document in the repository, as JSON and as XML, and on the rules it states. @req WEB-14 */
import { execFileSync } from "node:child_process";
import { readdirSync, readFileSync } from "node:fs";
import { foldLooks, formatExpr, formatJson, formatXml, layoutExpr, sameDocument, sameExpr } from "@lumilang/format";
import { jsonToXml, xmlToJson } from "@lumilang/xml";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node tools/lumilang-xml/test_format.mjs\n"
    + "Formats every lumilang/examples, lumilang/fixtures, tools/lumilang-lsp/fixtures and plugin document as JSON and as XML:\n"
    + "idempotent, and the formatted text parses to the same document; then the layout rules one by one and\n"
    + "lumilang-format --check. Needs npm ci at the repository root. Exit 1 on a failure.");
  process.exit(0);
}

const REPO = new URL("../../", import.meta.url).pathname;
const fail = [];
const ok = (cond, msg) => { if (!cond) fail.push(msg); if (!cond || process.env.VERBOSE) console.log(`${cond ? "ok  " : "FAIL"} ${msg}`); };
const read = (p) => readFileSync(`${REPO}${p}`, "utf8");

const files = execFileSync("git", ["ls-files", "*.lumi.json", "lumilang/fixtures/*.json", "tools/lumilang-lsp/fixtures/*.json"], { cwd: REPO })
  .toString().trim().split("\n");
const docs = [];
for (const f of files) {
  const v = JSON.parse(read(f));
  if (f.endsWith("_cases.json")) v.forEach((c, k) => c.doc && docs.push([`${f}#${k}`, c.doc]));
  else if (v && typeof v === "object" && !Array.isArray(v) && ("root" in v || "lumilang" in v)) docs.push([f, v]);
}
ok(docs.length > 80, `found ${docs.length} documents`);

let xmlDocs = 0;
for (const [name, doc] of docs) {
  const text = JSON.stringify(doc);
  let j;
  try { j = formatJson(text); } catch (e) { ok(false, `${name}: JSON does not format (${e.message})`); continue; }
  ok(formatJson(j) === j, `${name}: JSON formatting is idempotent`);
  ok(sameDocument(JSON.parse(j), foldLooks(doc)), `${name}: formatted JSON is the same document, a condition written twice folded`);
  let xml;
  try { xml = jsonToXml(doc); } catch { continue; }
  xmlDocs++;
  let x;
  try { x = formatXml(xml); } catch (e) { ok(false, `${name}: XML does not format (${e.message})`); continue; }
  ok(formatXml(x) === x, `${name}: XML formatting is idempotent`);
  ok(sameDocument(xmlToJson(x).json, foldLooks(xmlToJson(xml).json)), `${name}: formatted XML is the same document, a condition written twice folded`);
  ok(x.split("\n").every((l) => l.length <= 100 || !l.includes('" ')), `${name}: no formatted XML line holds two attributes past 100 columns`);
}
ok(xmlDocs > 80, `${xmlDocs} documents formatted as XML too`);

/* ------------------------------------------------------ expressions --- */

ok(formatExpr("50+25*sin((tick%2000)/2000*360)") === "50 + 25 * sin((tick % 2000) / 2000 * 360)", `spaces around operators, none inside a call (${formatExpr("50+25*sin((tick%2000)/2000*360)")})`);
ok(formatExpr("-x*-2") === "-x * -2" && formatExpr("a?-1:b>=2") === "a ? -1 : b >= 2", `a unary sign keeps to its operand (${formatExpr("a?-1:b>=2")})`);
ok(formatExpr("50%+2vw") === "50% + 2vw" && formatExpr("50 % 3") === "50 % 3", "a unit suffix stays on its number; mod is spaced");
ok(formatExpr("clamp(a,1,2)") === "clamp(a, 1, 2)", "a space after each comma");
ok(formatExpr("1 +* 2") === "1 +* 2", "an expression that does not parse is left as written");
ok(!sameExpr("50%3", "50 % 3") && sameExpr("a+b", "a + b"), "sameExpr tells a unit from mod, and ignores spacing");
const long = "rail * 2 + tilt * sin(i * 360 / total) - offset * 3 + base_level * 4";
const broken = layoutExpr(long, 60, 100);
ok(broken.split("\n").length === 2 && broken.split("\n")[1].startsWith(`${" ".repeat(60)}- offset`),
  `a long expression breaks before an outermost operator, aligned on its start:\n${broken}`);
ok(broken.replace(/\s+/g, " ") === long, "... and reads back as the same text");
ok(layoutExpr(long, 120) === formatExpr(long), "from a column past the width an expression stays on one line, as no break could fit it");

/* -------------------------------------------------------------- XML --- */

const messy = `<?xml version="1.0"?>
<!-- kept -->
<lumilang id="m" version="1">
  <classes><class padding="1mm" name="card"/></classes>
  <col on.tap="go" style="background-color: surface-3; border-radius: 2mm; padding: 1mm" id="c" gap="0">
    <!-- a note -->
    <label  text-overflow="clip" id="t">Hello &amp; welcome</label>
    <box height="{= rail*2+tilt}" width="fill"/>
    <line width="100" height="50">
      <points>0,0 10,10 20,0 30,10 40,0 50,10 60,0 70,10 80,0 90,10</points>
      <point y="{= 50+lvl}" x="100"/>
    </line>
  </col>
</lumilang>`;
const f = formatXml(messy);
ok(f.startsWith('<?xml version="1.0"?>\n<!-- kept -->\n<lumilang version="1" id="m">'), `prolog and comments kept, version and id first:\n${f}`);
ok(f.includes('  <class name="card" padding="1mm"/>'), "a class's name first");
ok(f.includes('    id="c"\n    gap="0"\n    style="background-color: surface-3;\n           border-radius: 2mm;\n           padding: 1mm"\n    on.tap="go"\n  >'),
  "a long element: one attribute per line, id, own keys, style from 3 declarations one per line, events last");
ok(f.includes("    <!-- a note -->\n"), "a comment among elements is kept in place");
ok(f.includes('<label id="t" text-overflow="clip">Hello &amp; welcome</label>'), "a label's text is kept verbatim");
ok(f.includes('<box width="fill" height="{= rail * 2 + tilt}"/>'), "an expression is spaced; width before height (schema order)");
ok(f.includes("      <points>\n        0,0 10,10 20,0 30,10 40,0 50,10 60,0 70,10\n        80,0 90,10\n      </points>\n      <point x=\"100\" y=\"{= 50 + lvl}\"/>"),
  "<points> wraps at 8 pairs; a point's x before y");
ok(formatXml(f) === f, "formatting its own output changes nothing");
let refused = false;
try { formatXml('<lumilang id="x"><box'); } catch { refused = true; }
ok(refused, "XML that does not convert is refused, not formatted");

const longExpr = `<lumilang version="1" id="e"><box height="{= ${long} + another_level * 5 - yet_another * 6}"/></lumilang>`;
const fe = formatXml(longExpr);
const conv = xmlToJson(fe);
ok(fe.includes("\n") && fe.split("\n").every((l) => l.length <= 100), `a long expression breaks inside its attribute:\n${fe}`);
ok(conv.json.root.height.expr === formatExpr(xmlToJson(longExpr).json.root.height.expr), "... and reads back as one line, a space at each break");

// @req UI-58
const inst = formatXml('<lumilang version="1" id="c"><components><component params.top="1" name="s"><col/></component></components>'
  + '<row><s grow="1" top="2" id="a" at="[1 2]"/></row></lumilang>');
ok(inst.includes('<component name="s" params.top="1">') && inst.includes('<s id="a" top="2" grow="1" at="[1 2]"/>'),
  `a component's name comes first; an instance's parameters sort after its id, before the keys that place it:\n${inst}`);

/* ------------------------------------------------------------- JSON --- */

const j = formatJson('{"lumilang":1,"id":"j","root":{"type":"col","children":[{"type":"label","text":"Hi"},{"type":"box","height":{"expr":"a*2"}}]}}');
ok(j === `{
  "lumilang": 1,
  "id": "j",
  "root": {
    "type": "col",
    "children": [
      { "type": "label", "text": "Hi" },
      { "type": "box", "height": { "expr": "a * 2" } }
    ]
  }
}
`, `JSON: two spaces, short objects and arrays inline, an expression spaced:\n${j}`);

/* ---------------------------------------------------- while (UI-66) --- */

const looks = (list) => JSON.parse(formatJson(JSON.stringify({ classes: { t: { while: list } } }))).classes.t.while;
const eqj = (a, b) => JSON.stringify(a) === JSON.stringify(b);
ok(eqj(looks([{ $: "a", color: "fg" }, { $: "a", "border-color": "warn" }]), [{ $: "a", color: "fg", "border-color": "warn" }]),
  "while: one condition twice is written once, later keys winning");
ok(eqj(looks([{ $: "a", color: "fg", duration: 100 }, { $: "a", "border-color": "warn", duration: 300 }]),
  [{ $: "a", color: { to: "fg", duration: 100 }, "border-color": "warn", duration: 300 }]), "while: each keeps its own timing");
ok(looks([{ $: "a", color: "fg" }, { $: "a", "border-color": "warn", duration: 300 }]).length === 2, "while: a default timing cannot be named on a property: both stay");
ok(looks([{ $: "a", color: "fg" }, { $: "b", color: "ok" }, { $: "a", color: "warn" }]).length === 3,
  "while: an entry between them naming the same property keeps the layering: both stay");
ok(looks([{ $: "a", eq: 1, color: "fg" }, { $: "a", eq: 2, color: "ok" }]).length === 2, "while: another comparison is another condition");
ok(looks([{ state: "pressed", scale: 92, repeat: 2 }, { state: "pressed", color: "fg" }]).length === 2, "while: a repeating entry and a held one stay two");

const xmlLooks = formatXml('<lumilang version="1" id="w"><box id="b" while="[{$=a color=fg} {$=a border-color=warn}]"/></lumilang>\n');
ok(xmlLooks.includes('while="[{a color=fg border-color=warn}]"'), `while: XML folds a condition written twice too (${xmlLooks.trim()})`);
ok(looks([{ expr: "a+1", gt: 1, color: "fg" }, { expr: "a + 1", gt: 1, "border-color": "warn" }]).length === 1,
  "while: an expression's spacing is no part of its condition");

/* -------------------------------------------------------------- CLI --- */

const cli = (...a) => { try { return { out: execFileSync("node", [`${REPO}node_modules/.bin/lumilang-format`, ...a], { cwd: REPO }).toString(), code: 0 }; } catch (e) { return { out: `${e.stdout}`, code: e.status }; } };
const examples = files.filter((p) => p.startsWith("lumilang/examples/"));
ok(cli("--check", ...examples).code === 0, "every lumilang/examples document is formatted (lumilang-format --check)");
ok(cli("--check", "lumilang/fixtures/line_points_expr.lumi.json").code === 1, "... and --check fails on one that is not");

console.log(fail.length ? `\n${fail.length} failure(s)` : `\nall passed (${docs.length} documents)`);
process.exit(fail.length ? 1 : 0);
