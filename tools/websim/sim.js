/* The page. It picks a document and a panel, runs the renderer, and puts the
 * PNG the renderer wrote on the glass.
 *
 * Note what is not here. Nothing in this file knows what a LumiLang document is,
 * what `align` means, or how a millimetre becomes a pixel - all of that is in
 * the wasm module, which is lumilang/engine/lumilang.c and LVGL. This file assembles
 * a command line, supplies a filesystem with one file in it, and reads two
 * things back out: the PNG, and the @@ report lines the renderer prints. A
 * layout question asked here is answered by the same code that answers it on
 * the panel, which is the only reason a browser simulator is worth having.
 */
import { run, iconsOf, timeGlobals } from "./wasi.js";
import { initThemePicker, showThemeReport, themeMessage } from "./theme_ui.js";

const $ = (id) => document.getElementById(id);
const status = $("status");

let module_ = null;       // the compiled renderer, compiled once
let index = null;         // docs.json
let doc = null;           // the selected document
let geo = null;           // the selected panel
let pngUrl = null;        // object URL of the current render, revoked on the next
const cache = new Map();  // document path -> Uint8Array
let last = { bytes: 0, ms: 0 };   // the current render, for a relayout that does not re-render
let generation = 0;       // the newest render(); an older one finishing later is dropped

function say(text, bad) {
    status.textContent = text;
    status.classList.toggle("err", !!bad);
}

/* ---------------------------------------------------------------- boot --- */

async function boot() {
    index = await (await fetch("docs.json")).json();
    /* Which commit this module was built from, on the page rather than only
     * in the workflow log: a screenshot of a panel is worth nothing if it
     * cannot be tied to a tree. */
    if (index.commit) {
        document.querySelector("header .sub").textContent +=
            ` · built from ${index.commit}`;
    }
    buildDocs();
    buildGeos();

    say("compiling the renderer…");
    const t0 = performance.now();
    try {
        module_ = await WebAssembly.compileStreaming(fetch("render.wasm"));
    } catch (e) {
        /* A host that does not serve .wasm as application/wasm refuses the
         * streaming path. The bytes are the same; take the slow road. */
        module_ = await WebAssembly.compile(
            await (await fetch("render.wasm")).arrayBuffer());
    }
    const ms = performance.now() - t0;
    say(`renderer compiled in ${ms.toFixed(0)} ms `
        + `(${(index.wasm_bytes / 1024).toFixed(0)} KB of wasm)`);

    doc = index.documents.find((d) => d.id.endsWith("home.lumi.json"))
        || index.documents[0];
    $("state").value = doc.state ? doc.state.trim() : "";
    geo = index.geometries[0];
    paintPickers();
    await render();
}

/* --------------------------------------------------------------- chrome --- */

function buildDocs() {
    const host = $("docs");
    const groups = [];
    for (const d of index.documents) {
        let g = groups.find((x) => x.name === d.group);
        if (!g) groups.push(g = { name: d.group, items: [] });
        g.items.push(d);
    }
    for (const g of groups) {
        const h = document.createElement("h2");
        h.textContent = g.name;
        host.append(h);
        for (const d of g.items) {
            const b = document.createElement("button");
            b.className = "doc";
            b.dataset.id = d.id;
            b.innerHTML = `${d.name}<small>${d.id}${d.state ? " · has state" : ""}</small>`;
            b.onclick = () => {
                doc = d;
                /* A fixture with a state file arrives with it filled in;
                 * anything else starts empty and is typed into. */
                $("state").value = d.state ? d.state.trim() : "";
                paintPickers(); render();
            };
            host.append(b);
        }
    }
}

function buildGeos() {
    const host = $("geos");
    for (const g of index.geometries) {
        const b = document.createElement("button");
        b.className = "chip";
        b.dataset.id = g.id + g.shape;
        b.innerHTML = `<b>${g.id}</b><span>${g.name} · ${g.diagonal} · `
                    + `${g.dpi} dpi · ${g.shape}</span>`;
        b.onclick = () => { geo = g; paintPickers(); render(); };
        host.append(b);
    }
}

function paintPickers() {
    for (const b of document.querySelectorAll("aside button.doc"))
        b.setAttribute("aria-current", String(b.dataset.id === doc.id));
    for (const b of document.querySelectorAll("#geos .chip"))
        b.setAttribute("aria-pressed", String(b.dataset.id === geo.id + geo.shape));
}

/* ---------------------------------------------------------------- render --- */

async function bytesFor(d) {
    if (!cache.has(d.id)) {
        const r = await fetch(`docs/${d.file}`);
        cache.set(d.id, new Uint8Array(await r.arrayBuffer()));
    }
    return cache.get(d.id);
}

async function render() {
    if (!module_ || !doc || !geo) return;
    const mine = ++generation;
    say(`rendering ${doc.name} at ${geo.id}…`);

    /* The command line host_render.c parses, exactly as tools/wasmsim/
     * wasmsim.py builds it for the command-line run. --no-tree because the
     * page reads the @@PANEL summary rather than a widget tree, and the tree
     * of a large document is thousands of lines of stdout. --partial because
     * every real board links LV_DISPLAY_RENDER_MODE_PARTIAL
     * (panel_display.c) and this rig otherwise falls back to host_render.c's
     * own RENDER_MODE_FULL default, which repaints the whole screen on any
     * invalidation and so cannot show a dirty-rect bug (@req UI-39) - the
     * page would be the one place that draws a mode no board runs. */
    const args = ["render",
        "--size", geo.id, "--dpi", String(geo.dpi), "--shape", geo.shape,
        "--nav", $("nav").value, "--scale", "1", "--partial",
        "--tick", $("tick").value, "--seed", "1", "--no-tree",
        "--doc", "/doc.lumi.json", "--png", "/out"];
    /* --state takes the JSON itself, not a path. An empty box means no
     * --state at all, which is a different render from --state {}. */
    const stateText = $("state").value.trim();
    if (stateText) args.push("--state", stateText);
    const theme = themeMessage();
    if (theme) args.push("--theme-msg", theme);
    args.push("--globals", JSON.stringify(timeGlobals()));   // the page's clock, as a panel's own (UI-89)

    const files = new Map([["doc.lumi.json", await bytesFor(doc)]]);
    /* What the document's `icons.provider` has served so far; an icon this render lacks draws it again once it is here. @req UI-85 */
    const icons = iconsOf(new TextDecoder().decode(files.get("doc.lumi.json")));
    if (icons) args.push(...icons.args);
    icons?.lend(files);
    const t0 = performance.now();
    let out;
    try {
        out = await run(module_, { args, files });
        if (mine !== generation) return;
        icons?.want(out.stdout)?.then((any) => { if (any) render(); });   // a later render may lack the same icon and ask nothing
    } catch (e) {
        if (mine !== generation) return;
        say(`the renderer trapped: ${e.message}`, true);
        $("log").textContent = String(e.stack || e);
        return;
    }
    const ms = performance.now() - t0;

    const png = out.files.get(`out-${geo.id}.png`);
    if (out.code !== 0 || !png) {
        /* A refusal is a result: lumilang_load() says which document it would
         * not open and why, and that is the interesting answer. */
        say(`the renderer refused this document (exit ${out.code})`, true);
        $("log").textContent = (out.stderr + "\n" + out.stdout).trim();
        return;
    }

    if (pngUrl) URL.revokeObjectURL(pngUrl);
    pngUrl = URL.createObjectURL(new Blob([png], { type: "image/png" }));
    $("shot").src = pngUrl;
    last = { bytes: png.length, ms };
    layout();
    report(out.stdout);
}

/* The glass: its size on this screen, its shape, and the honest caption.
 *
 * "Actual size" is the reason the dpi column in TOUCH.md section 13 exists. A
 * 466x466 round panel is 461 dpi and 1.43 inches across - shown at one image
 * pixel per CSS pixel it looks like a large display, and it is smaller than a
 * wristwatch face. Drawing it at its physical size is what makes the tap
 * targets that rule 1 is about mean anything. It assumes the browser's
 * nominal 96 CSS px per inch, which is a convention rather than a
 * measurement of the monitor, so the caption says "about".
 */
function layout() {
    const actual = $("actual").checked;
    const mmW = geo.w / geo.dpi * 25.4, mmH = geo.h / geo.dpi * 25.4;
    const scale = actual ? 96 / geo.dpi : Math.min(2, 800 / geo.w);
    const w = Math.round(geo.w * scale), h = Math.round(geo.h * scale);

    const shot = $("shot");
    shot.width = w; shot.height = h;
    shot.style.width = w + "px"; shot.style.height = h + "px";
    $("bezel").classList.toggle("round", geo.shape === "round");

    /* TOUCH.md: on a round panel the usable area is the inscribed square,
     * about 70% of the diameter. Drawn as an overlay rather than enforced -
     * the renderer is what decides where things go. */
    const safe = $("safe");
    if (geo.shape === "round" && $("inscribed").checked) {
        const side = Math.round(w / Math.SQRT2);
        Object.assign(safe.style, {
            display: "block", width: side + "px", height: side + "px",
            left: Math.round((w - side) / 2) + "px",
            top: Math.round((h - side) / 2) + "px",
        });
    } else {
        safe.style.display = "none";
    }

    $("caption").textContent =
        `${geo.w}x${geo.h} at ${geo.dpi} dpi — about `
        + `${mmW.toFixed(0)}x${mmH.toFixed(0)} mm of glass`
        + (actual ? "" : `, shown at ${scale.toFixed(2)}x`);
    say(`${doc.name} at ${geo.id}: rendered in ${last.ms.toFixed(0)} ms, `
        + `${(last.bytes / 1024).toFixed(0)} KB of PNG`);
}

/* The renderer's own report. host_render.c prints @@PANEL, @@LUMILANG, @@TICK
 * and a @@MEM at each stage; these are the same lines the emulator lab and CI
 * read, so the page shows them rather than inventing its own summary. */
function report(stdout) {
    const tags = {};
    const lines = [];
    for (const line of stdout.split("\n")) {
        const m = line.match(/^@@(\w+) (.*)$/);
        if (!m) { if (line.trim()) lines.push(line); continue; }
        try { tags[m[1]] = { ...(tags[m[1]] || {}), ...JSON.parse(m[2]) }; }
        catch { /* not JSON after the tag; it still goes in the log below */ }
        lines.push(line);
    }
    const p = tags.PANEL || {}, f = tags.LUMILANG || {}, mem = tags.MEM || {};
    const rows = [
        ["nodes", f.nodes],
        ["classes", f.classes],
        ["theme", p.theme && `${p.theme} (${p.mode})`],
        ["display", p.display],
        ["nav bar", p.bar !== undefined && `${p.bar} px (${p.nav})`],
        ["safe area", p.safe !== undefined && `${p.safe} px`],
        ["unknown types", f.unknown_types],
        ["ignored props", f.ignored_props],
        ["truncated", f.truncated],
        ["LVGL heap", mem.max_used !== undefined
            && `${(mem.max_used / 1024).toFixed(1)} KB of `
             + `${(mem.total / 1024).toFixed(0)} KB peak`],
    ];
    $("kv").innerHTML = rows
        .filter(([, v]) => v !== undefined && v !== false && v !== null)
        .map(([k, v]) => `<tr><td>${k}</td><td>${v}</td></tr>`).join("");
    $("log").textContent = lines.join("\n");
    showThemeReport(p.theme, tags.THEME?.report);
}

/* ----------------------------------------------------------------- wire --- */

for (const id of ["nav", "tick"]) $(id).onchange = render;
initThemePicker(render);
$("state").onchange = render;
for (const id of ["actual", "inscribed"]) $(id).onchange = () => layout();
$("png").onclick = () => {
    if (!pngUrl) return;
    const a = document.createElement("a");
    a.href = pngUrl;
    a.download = `${doc.name}-${geo.id}.png`;
    a.click();
};

boot().catch((e) => {
    say(`could not start: ${e.message}`, true);
    $("log").textContent = String(e.stack || e);
});
