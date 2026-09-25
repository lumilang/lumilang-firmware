/* The LumiLang language server over the protocol, as an editor drives it:
 * spawns server.js --stdio and checks diagnostics, completion, hover and
 * symbols on fixtures and on every worked example. @req WEB-12 */
import { spawn } from "node:child_process";
import { readdirSync, readFileSync } from "node:fs";
import {
  createProtocolConnection, StreamMessageReader, StreamMessageWriter,
} from "vscode-languageserver/node";

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.log("usage: node tools/lumilang-lsp/test_lsp.mjs\n"
    + "Speaks LSP to server.js --stdio: diagnostics (with ranges), completion, hover and symbols\n"
    + "on tools/lumilang-lsp/fixtures, and no error on any lumilang/examples document. Exit 1 on a failure.");
  process.exit(0);
}

const HERE = new URL(".", import.meta.url).pathname;
const EXAMPLES = new URL("../../lumilang/examples/", import.meta.url).pathname;
const fixture = (name) => readFileSync(`${HERE}fixtures/${name}`, "utf8");

const fail = [];
const ok = (cond, msg) => { if (!cond) fail.push(msg); console.log(`${cond ? "ok  " : "FAIL"} ${msg}`); };

const child = spawn(process.execPath, [`${HERE}server.js`, "--stdio"], { stdio: ["pipe", "pipe", "inherit"] });
const conn = createProtocolConnection(new StreamMessageReader(child.stdout), new StreamMessageWriter(child.stdin));
const published = new Map();
const waiters = new Map();
conn.onNotification("textDocument/publishDiagnostics", (p) => {
  published.set(p.uri, p);
  waiters.get(p.uri)?.(p);
});
conn.listen();

await conn.sendRequest("initialize", { processId: process.pid, rootUri: null, capabilities: {} });
conn.sendNotification("initialized", {});

let seq = 0;
function open(text) {
  const uri = `file:///test/${++seq}.lumi.json`;
  const got = new Promise((resolve) => waiters.set(uri, resolve));
  conn.sendNotification("textDocument/didOpen", { textDocument: { uri, languageId: "json", version: 1, text } });
  return got.then((p) => ({ uri, diagnostics: p.diagnostics }));
}
/* Line and character of the first `needle` in `text`, plus `shift` characters. */
function at(text, needle, shift = 0) {
  const i = text.indexOf(needle) + shift;
  const before = text.slice(0, i).split("\n");
  return { line: before.length - 1, character: before[before.length - 1].length };
}
const errors = (d) => d.filter((x) => x.severity === 1);

/* -------------------------------------------------------- diagnostics --- */

const bad = fixture("unknown-property.lumi.json");
const b = await open(bad);
const bogus = errors(b.diagnostics).find((d) => /"txet" is not a property/.test(d.message));
ok(!!bogus, "an unknown property is an error diagnostic");
ok(bogus && bogus.range.start.line === at(bad, '"txet"').line
  && bogus.range.start.character === at(bad, '"txet"').character,
  `... whose range starts on the property's key (${JSON.stringify(bogus?.range.start)})`);

const dup = fixture("duplicate-id.lumi.json");
const d = await open(dup);
const again = errors(d.diagnostics).find((x) => /already used/.test(x.message));
ok(!!again && again.range.start.line === at(dup, '"two"').line,
  `a walker-path message (root/1) lands on the second node (line ${again?.range.start.line})`);

const syntax = await open('{\n  "lumilang": 1,\n  "id": "x",\n  "root": { "t": "box", }\n}\n');
ok(syntax.diagnostics.length > 0 && syntax.diagnostics.every((x) => x.source === "json")
  && syntax.diagnostics[0].range.start.line === 3,
  `a JSON syntax error is reported at its own line, lumilangcheck not run (${JSON.stringify(syntax.diagnostics.map((x) => x.range.start))})`);

for (const name of readdirSync(EXAMPLES).sort()) {
  let text;
  try { text = readFileSync(`${EXAMPLES}${name}/${name}.lumi.json`, "utf8"); } catch { continue; }
  const e = errors((await open(text)).diagnostics);
  ok(e.length === 0, `example ${name}: no error${e.length ? ` (${e[0].message})` : ""}`);
}

/* --------------------------------------------------------- completion --- */

const items = (r) => (Array.isArray(r) ? r : r?.items || []).map((i) => i.label);
const comp = fixture("complete.lumi.json");
const c = await open(comp);
const inLabel = items(await conn.sendRequest("textDocument/completion", {
  textDocument: { uri: c.uri }, position: at(comp, '"label",', 8) }));
ok(inLabel.includes("text") && !inLabel.includes("value"),
  `inside a label: its properties, not a bar's (${inLabel.length} offered)`);
const inBar = items(await conn.sendRequest("textDocument/completion", {
  textDocument: { uri: c.uri }, position: at(comp, '"bar",', 6) }));
ok(inBar.includes("value") && !inBar.includes("text"), "inside a bar: `value`, not `text`");
const tValue = items(await conn.sendRequest("textDocument/completion", {
  textDocument: { uri: c.uri }, position: at(comp, '"t": "', 6) }));
ok(["\"box\"", "\"label\"", "\"arc\"", "\"repeat\""].every((v) => tValue.includes(v)),
  `the value of \`t\` offers the node types (${tValue.join(" ")})`);

/* -------------------------------------------------------------- hover --- */

const hov = await conn.sendRequest("textDocument/hover", {
  textDocument: { uri: c.uri }, position: at(comp, '"still"', 2) });
const schema = JSON.parse(readFileSync(new URL("../../lumilang/lumilang.schema.json", import.meta.url)));
const want = schema.properties.still.description;
ok(!!hov && hov.contents.value.includes(want), "hover on a key shows its lumilang.schema.json description");

/* ------------------------------------------------------------ symbols --- */

const syms = await conn.sendRequest("textDocument/documentSymbol", { textDocument: { uri: d.uri } });
const names = (s) => s.map((x) => `${x.name}(${(x.children || []).length ? names(x.children) : ""})`).join(" ");
ok(names(syms) === "box(a() a())", `symbols are the node tree by id, else t: ${names(syms)}`);

conn.dispose();
child.kill();
console.log(fail.length ? `\n${fail.length} failure(s)` : "\nall passed");
process.exit(fail.length ? 1 : 0);
