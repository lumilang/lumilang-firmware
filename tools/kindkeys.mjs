/* lumilangcheck's verdict on every document tools/kindkeys.py writes, in one process: a document a line on stdin, a line
 * of JSON on stdout for each, `{"errors": [...], "warnings": [...]}`, each finding as "rule: message". @req FMT-24
 * `node tools/kindkeys.mjs < probes.jsonl` */
import * as fc from "@lumilang/check";
import { createInterface } from "node:readline";

const text = (finding) => `${finding.rule}: ${finding.message}`;
for await (const line of createInterface({ input: process.stdin, crlfDelay: Infinity })) {
  if (!line.trim()) continue;
  let findings;
  try { findings = fc.check(JSON.parse(line), {}); }
  catch (error) { findings = [{ severity: "error", rule: "crash", message: String(error) }]; }
  process.stdout.write(JSON.stringify({
    errors: findings.filter((finding) => finding.severity === "error").map(text),
    warnings: findings.filter((finding) => finding.severity === "warning").map(text),
  }) + "\n");
}
