// The package's sessionFromTranscript over a JSON array of console texts on stdin, for test_fp_console.py.
// @req HW-34
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const bf = await import(pathToFileURL(resolve(process.argv[2], "index.js")).href);
const texts = JSON.parse(readFileSync(0, "utf8"));
process.stdout.write(JSON.stringify(texts.map((t) => bf.sessionFromTranscript(t))));
