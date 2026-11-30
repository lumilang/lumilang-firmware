/* The browser host, held against the native renderer. No npm, no browser.
 *
 * `tools/wasmsim/wasmsim.py check` answers "does the renderer draw the same
 * screens when a pointer is four bytes". This answers the question that comes
 * after it: does it draw the same screens when the fifteen WASI calls
 * underneath it are the ones in tools/websim/wasi.js rather than node's own. That
 * is the only thing the web simulator adds to the chain, so it is the only
 * thing this has to check - and it checks it over every render the check
 * already made, rather than one.
 *
 * It runs on node's own WebAssembly, which is V8's - the same engine the page
 * uses in Chrome, and near enough in the others that a divergence here would
 * be a bug in the shim rather than in a browser.
 *
 *   node tools/websim/test_websim.js [BUNDLE]
 *
 * BUNDLE defaults to tools/websim/build/sim, which mkwebsim.py writes. The
 * references are the PNGs `wasmsim.py check` leaves in
 * tools/wasmsim/build/diff/<document>/host-<geometry>.png: the *native*
 * x86-64 build's output, so a pass here is a page that draws what the panel
 * draws, through two ports rather than one.
 *
 * @req CI-3
 */
import { readFileSync, existsSync, readdirSync } from "node:fs";
import { createHash } from "node:crypto";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { run } from "./wasi.js";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const bundle = resolve(process.argv[2] || join(HERE, "build", "sim"));
const refs = join(ROOT, "tools", "wasmsim", "build", "diff");

function refuse(what, how) {
    console.error(`test_websim: ${what}\n  ${how}`);
    process.exit(2);
}

if (!existsSync(join(bundle, "docs.json")))
    refuse(`no bundle at ${bundle}`,
           "build one: python3 tools/websim/mkwebsim.py");
if (!existsSync(refs))
    refuse(`no native renders at ${refs}`,
           "they are what this compares against: "
           + "python3 tools/wasmsim/wasmsim.py check");

const index = JSON.parse(readFileSync(join(bundle, "docs.json"), "utf8"));
const module_ = await WebAssembly.compile(readFileSync(join(bundle, "render.wasm")));
const sha = (b) => createHash("sha256").update(b).digest("hex");

let compared = 0, missing = 0, refusals = 0;
const bad = [];
const t0 = Date.now();

for (const doc of index.documents) {
    /* wasmsim names the directory after the document's stem, which is the
     * file name with ".json" taken off - "each.lumilang". */
    const dir = join(refs, basename(doc.id).replace(/\.json$/, ""));
    const bytes = new Uint8Array(readFileSync(join(bundle, "docs", doc.file)));
    /* WORD_SIZE_VERDICTS records the page the wasm32 build refuses (F111, exit 3): no PNG exists to hold to the
     * native one, so each geometry is held to that refusal instead, and its pixels are not compared. */
    const refusedPage = index.refused_by_wasm?.[doc.id];

    for (const geo of index.geometries) {
        const ref = join(dir, `host-${geo.id}.png`);
        if (!refusedPage && !existsSync(ref)) { missing++; continue; }

        /* The command line wasmsim.py's diff_doc() gave the native build for
         * this reference - the same arguments, in the same order, or the two
         * renders are answering different questions. Notably no --dpi: the
         * reference took host_render.c's default of 150, and the page's own
         * per-panel dpi is a different render. */
        const out = await run(module_, {
            args: ["render", "--doc", "/doc.lumi.json", "--png", "/out",
                   "--size", geo.id, "--shape", geo.shape, "--scale", "1.0",
                   "--tick", "1000", "--seed", "1"],
            files: new Map([["doc.lumi.json", bytes]]),
        });
        const png = out.files.get(`out-${geo.id}.png`);
        compared++;
        if (refusedPage) {
            refusals++;
            const marker = `refusing the build: page '${refusedPage}'`;
            if (out.code !== 3 || png || !(out.stderr || "").includes(marker))
                bad.push(`${doc.id} ${geo.id}: expected the wasm32 refusal of page '${refusedPage}' (exit 3, no PNG), `
                         + `got exit ${out.code}${png ? " with a PNG" : ""}`
                         + (out.stderr ? ` - ${out.stderr.trim().slice(0, 200)}` : ""));
        } else if (out.code !== 0 || !png) {
            bad.push(`${doc.id} ${geo.id}: exit ${out.code}, no PNG`
                     + (out.stderr ? ` - ${out.stderr.trim().slice(0, 200)}` : ""));
        } else if (sha(png) !== sha(readFileSync(ref))) {
            bad.push(`${doc.id} ${geo.id} ${geo.shape}: the browser host's `
                     + `pixels differ from ${ref}`);
        }
    }
}

const secs = ((Date.now() - t0) / 1000).toFixed(1);
if (missing) {
    console.log(`${missing} reference render(s) were not there and were skipped`);
}
if (bad.length) {
    console.error(`${bad.length} of ${compared} renders differ:`);
    for (const b of bad.slice(0, 12)) console.error("  " + b);
    if (bad.length > 12) console.error(`  ... and ${bad.length - 12} more`);
    process.exit(1);
}
if (!compared) refuse("nothing was compared", "see the two paths above");
console.log(`${compared - refusals} renders through tools/websim/wasi.js, byte-identical `
            + `to the native build, and ${refusals} refusals as recorded, in ${secs}s`);
