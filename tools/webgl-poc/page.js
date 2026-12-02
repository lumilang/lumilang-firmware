/* The live view, and window.poc, which measure.js drives. */
import { openDocument } from "./renderer.js";
import { createMeter } from "./meter.js";

const STEP_MS = 33, WIDTH = 410, HEIGHT = 854;
const index = await (await fetch("documents.json")).json();
const info = (name) => ({ state: index.state, ...index.per[name] });
/* A turning document gets its angle written into the state each frame: the key a drag would write. */
const stateAt = (name, frame) => {
    const { turn, state } = info(name);
    return turn ? JSON.stringify({ ...JSON.parse(state || "{}"), [turn.key]: frame * turn.degrees }) : undefined;
};
const modules = new Map();
const SHADERS = ["projection", "face.vert", "line.vert", "flat.frag", "screen.vert", "screen.frag"];
const shaders = Object.fromEntries(await Promise.all(SHADERS.map(async (name) => [name, await (await fetch(`shaders/${name}.glsl`)).text()])));
const compiled = async (name) => modules.get(name) || modules.set(name, await WebAssembly.compile(await (await fetch(name)).arrayBuffer())).get(name);

async function open(name, path, { antialias = true, metered = false } = {}) {
    const module = await compiled(metered ? "render.meter.wasm" : "render.wasm");
    const meter = metered ? createMeter(module) : null;
    const canvas = document.createElement("canvas");
    document.getElementById("stage").appendChild(canvas);
    const documentBytes = new Uint8Array(await (await fetch(`documents/${name}.lumi.json`)).arrayBuffer());
    const view = await openDocument({ module, documentBytes, state: info(name).state, width: WIDTH, height: HEIGHT, path, antialias, canvas, meter, shaders });
    view.meter = meter;
    view.canvas = canvas;
    return view;
}

const ranked = (values, part) => [...values].sort((first, second) => first - second)[Math.floor((values.length - 1) * part)];
const summary = (values) => ({ median: ranked(values, 0.5), p90: ranked(values, 0.9) });
const nextTask = () => new Promise((resolve) => { const channel = new MessageChannel(); channel.port1.onmessage = resolve; channel.port2.postMessage(0); });

/* Main-thread time only: `wasm` is lumilang_frame(), `present` the JavaScript and the WebGL or canvas calls after it.
 * With `sync` a one-pixel read follows, so `present` also waits for the rasteriser. */
async function time(name, path, { frames, warmup, sync = false, antialias = true }) {
    const view = await open(name, path, { antialias });
    const wasm = [], present = [], total = [], parts = {};
    let stats;
    for (let frame = -warmup; frame < frames; frame++) {
        const start = performance.now();
        view.advance(STEP_MS, stateAt(name, frame + warmup + 1));
        const drawn = performance.now();
        stats = view.present();
        if (sync) view.painter.sync();
        const end = performance.now();
        if (frame >= 0) {
            wasm.push(drawn - start); present.push(end - drawn); total.push(end - start);
            for (const [part, value] of Object.entries(stats.milliseconds || {})) (parts[part] ||= []).push(value);
        }
        await nextTask();
    }
    view.canvas.remove();
    const parted = Object.fromEntries(Object.entries(parts).map(([part, values]) => [part, ranked(values, 0.5)]));
    return { wasm: summary(wasm), present: summary(present), total: summary(total), parts: parted, lastFrame: stats };
}

/* wasm instructions a frame (tools/wasmsim/wasmmeter.py), median over `frames`; the same on every run. */
async function instructions(name, path, frames) {
    const view = await open(name, path, { metered: true });
    const counts = {};
    for (let frame = 0; frame < frames; frame++) {
        const { meter } = view.meter.measure(() => view.advance(STEP_MS, stateAt(name, frame + 1)));
        for (const [scope, count] of [["total", meter.total], ...Object.entries(meter.scopes)]) (counts[scope] ||= []).push(count);
        view.present();
    }
    const footprint = { memoryBytes: view.memoryBytes(), sinkBytes: view.sinkBytes() };
    view.canvas.remove();
    return { ...Object.fromEntries(Object.entries(counts).map(([scope, values]) => [scope, ranked(values, 0.5)])),
        totalSummed: counts.total.reduce((sum, value) => sum + value, 0), totalMin: Math.min(...counts.total), totalMax: Math.max(...counts.total), frames, ...footprint };
}

function png(pixels) {
    const canvas = document.createElement("canvas");
    canvas.width = WIDTH;
    canvas.height = HEIGHT;
    canvas.getContext("2d").putImageData(new ImageData(new Uint8ClampedArray(pixels), WIDTH, HEIGHT), 0, 0);
    return canvas.toDataURL("image/png").split(",")[1];
}

/* The same frame by both paths. `underlay` is what the CPU still draws in the WebGL path: a pixel that either path
 * changes from it is a polygon pixel, the denominator of the second percentage. */
async function compare(name, frame, antialias) {
    const cpu = await open(name, "cpu-full"), gpu = await open(name, hostPath(name), { antialias });
    for (let step = 1; step <= frame; step++) { cpu.advance(STEP_MS, stateAt(name, step)); gpu.advance(STEP_MS, stateAt(name, step)); }
    const reference = cpu.framebuffer();
    const stats = gpu.present();
    const drawn = gpu.painter.read();
    const underlay = gpu.framebuffer();
    const difference = new Uint8ClampedArray(reference.length);
    const counts = { screen: WIDTH * HEIGHT, polygonPixels: 0, differing: 0, over8: 0, over32: 0, over128: 0, largest: 0, summed: 0 };
    for (let at = 0; at < reference.length; at += 4) {
        let worst = 0, touched = false;
        for (let channel = 0; channel < 3; channel++) {
            worst = Math.max(worst, Math.abs(reference[at + channel] - drawn[at + channel]));
            touched ||= reference[at + channel] !== underlay[at + channel] || drawn[at + channel] !== underlay[at + channel];
        }
        counts.polygonPixels += touched;
        counts.differing += worst > 0;
        counts.over8 += worst > 8;
        counts.over32 += worst > 32;
        counts.over128 += worst > 128;
        counts.largest = Math.max(counts.largest, worst);
        counts.summed += worst;
        const grey = (reference[at] + reference[at + 1] + reference[at + 2]) / 12;
        difference.set(worst ? [255, 255 - Math.min(255, worst * 2), 0, 255] : [grey, grey, grey, 255], at);
    }
    const images = { cpu: png(reference), webgl: png(drawn), difference: png(difference), underlay: png(underlay) };
    const result = { counts, stats, gl: gpu.painter.renderer(), images };
    cpu.canvas.remove();
    gpu.canvas.remove();
    return result;
}

const hostPath = (name) => info(name).paths?.at(-1) || "webgl";
/* What a tap at each point of a grid reaches (the `<id>.tap` a hit-items box emits), with the colour the path drew there. */
async function taps(name, frame, spacing, path) {
    const view = await open(name, path || hostPath(name));
    for (let step = 1; step <= frame; step++) view.advance(STEP_MS, stateAt(name, step));
    view.present();
    const picture = view.painter.read ? view.painter.read() : view.framebuffer();
    const colourAt = (x, y) => Array.from(picture.subarray((y * WIDTH + x) * 4, (y * WIDTH + x) * 4 + 3));
    const points = [];
    for (let y = spacing; y < HEIGHT - 1; y += spacing)
        for (let x = spacing; x < WIDTH - 1; x += spacing) {
            const colour = colourAt(x, y);
            const flat = [[-1, 0], [1, 0], [0, -1], [0, 1]].every(([dx, dy]) => colourAt(x + dx * 2, y + dy * 2).every((value, at) => Math.abs(value - colour[at]) < 3));
            const log = view.advance(STEP_MS, stateAt(name, frame), ["--touch", `${x},${y},1`]) + view.advance(STEP_MS, stateAt(name, frame), ["--touch", `${x},${y},0`]);
            points.push({ x, y, colour, flat, reached: [...log.matchAll(/([A-Za-z0-9_]+)\.tap/g)].map((match) => match[1]) });
        }
    return points;
}

window.poc = { time, instructions, compare, taps, documents: index.names, per: index.per, isolated: crossOriginIsolated };

if (!navigator.webdriver) {
    const name = new URLSearchParams(location.search).get("doc") || index.names[0];
    const views = [await open(name, "cpu-full"), await open(name, hostPath(name))];
    let frame = 0;
    const step = () => {
        frame++;
        for (const view of views) { view.advance(STEP_MS, stateAt(name, frame)); view.present(); }
        requestAnimationFrame(step);
    };
    document.getElementById("status").textContent = `${name}; WebGL renderer: ${views[1].painter.renderer().renderer}`;
    step();
}
