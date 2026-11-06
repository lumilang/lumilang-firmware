// The package's sessionFromTranscript over a JSON array of console texts on stdin, or with `inventory` its inventoryFromRecord over a JSON array of records, for test_fp_console.py.
// Ends by itself: process.exit after a write drops what a full pipe still holds.
// @req HW-34
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const boardFingerprint = await import(pathToFileURL(resolve(process.argv[2], "index.js")).href);
const inputs = JSON.parse(readFileSync(0, "utf8"));
const ranking = process.argv[3] === "inventory" ? await import(pathToFileURL(resolve(process.argv[2], "rank.js")).href) : null;
process.stdout.write(JSON.stringify(inputs.map((input) => (ranking ? ranking.inventoryFromRecord(input) : boardFingerprint.sessionFromTranscript(input)))));
