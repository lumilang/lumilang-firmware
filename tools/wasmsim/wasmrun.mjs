#!/usr/bin/env -S node --no-warnings
// wasmrun's command line on node, whose compiled wasm draws the corpus far faster than WAMR's interpreter. @req CI-3
import { readFileSync } from "node:fs";
import { WASI } from "node:wasi";

const USAGE = `usage: wasmrun.mjs [--dir DIR]... [--] MODULE.wasm [args...]

Runs a wasm32-wasip1 command with "/" preopened and only the LUMILANG_* environment, as wasmrun does; --dir is accepted
and ignored. Exits with the module's code, 2 when it cannot be loaded and 70 on a trap.`;

async function main(words) {
    while (words[0] === "--dir") words = words.slice(2);
    if (words[0] === "--") words = words.slice(1);
    if (words[0] === "--help" || !words.length) {
        console.log(USAGE);
        return words.length ? 0 : 2;
    }
    const environment = Object.fromEntries(Object.entries(process.env).filter(([name]) => name.startsWith("LUMILANG_")));
    const host = new WASI({ version: "preview1", args: words, env: environment, preopens: { "/": "/" }, returnOnExit: true });
    let instance;
    try {
        instance = await WebAssembly.instantiate(await WebAssembly.compile(readFileSync(words[0])), host.getImportObject());
    } catch (error) {
        console.error(`wasmrun.mjs: load: ${error.message}`);
        return 2;
    }
    try {
        return host.start(instance);
    } catch (error) {
        console.error(`wasmrun.mjs: trap: ${error.message}`);
        return 70;
    }
}

process.exitCode = await main(process.argv.slice(2));
