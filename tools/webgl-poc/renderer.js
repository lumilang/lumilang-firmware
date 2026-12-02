/* One document in one resident render.wasm, drawn by one of three paths:
 *   cpu-partial  the board's way: banded, only what changed is redrawn, 2D canvas
 *   cpu-full     the whole screen redrawn each frame, 2D canvas
 *   webgl        cpu-full without the polygons; WebGL draws that frame as a texture and the polygons over it
 *   webgl3d      cpu-full without a 3D scene's solids, faces, lines and shadows; WebGL projects, depth-orders and fills
 *                them (scene_painter.js) and what the CPU drew after the scene goes back over them
 * With `webgl`, a polygon that a later CPU draw (a label, a box) overlaps is drawn by the CPU, in its place (shape_sink.c); the others go over the frame. */
import { resident } from "./wasi.js";
import { scenePainter } from "./scene_painter.js";

const encoder = new TextEncoder();
const SHAPE_HEADER_WORDS = 8, CUT_WORDS = 5;

export async function openDocument({ module, documentBytes, state, width, height, path, antialias, canvas, meter, shaders }) {
    const instance = await resident(module, { env: ["LUMILANG_THEME=hearth-dark"], meter });
    instance.files.set("doc.lumi.json", documentBytes);
    const { exports } = instance;
    canvas.width = width;
    canvas.height = height;
    const painter = path === "webgl" ? gpuPainter(canvas, width, height, antialias)
        : path === "webgl3d" ? scenePainter({ canvas, width, height, antialias, exports, shaders }) : canvasPainter(canvas, width, height);

    function frame(milliseconds, cold, stateText = state, extra = []) {
        const args = ["--size", `${width}x${height}`, "--dpi", "160", "--shape", "rect", "--nav", "gesture", "--scale", "1",
            "--seed", "1", "--no-tree", "--fb", "--color", "rgb565", "--tick", String(milliseconds), "--doc", "/doc.lumi.json"];
        if (path === "cpu-partial" || path === "webgl3d") args.push("--partial");   /* the board's bands: only what changed is redrawn */
        if (stateText) args.push("--state", stateText);
        args.push(...extra);
        if (!cold) args.push("--resume", "--same-doc");
        instance.files.set("cmd", encoder.encode(args.join("\0")));
        const out = instance.call();
        if (out.code !== 0) throw new Error(`lumilang_frame ${out.code}: ${out.stderr}${out.stdout}`);
        return out.stderr + out.stdout;
    }

    function present() {
        const pixels = new Uint8Array(exports.memory.buffer, exports.lumilang_fb(), width * height * 4);
        if (path === "webgl3d") return painter.draw(pixels);
        if (path !== "webgl") return painter.draw(pixels, new Int32Array(exports.memory.buffer, exports.lumilang_fb_dirty(), 4));
        if (exports.lumilang_shape_dropped()) throw new Error("the shape list overflowed");
        return painter.draw(pixels, new Int32Array(exports.memory.buffer, exports.lumilang_shape_list(), exports.lumilang_shape_list_words()),
            new Int32Array(exports.memory.buffer, exports.lumilang_shape_cuts(), exports.lumilang_shape_cut_count() * CUT_WORDS));
    }

    if (path === "webgl3d") exports.lumilang_scene_enable();   /* before the build: it picks what the host takes */
    frame(0, true);   /* builds the tree and makes the display; the polygon sink goes on after it */
    if (path === "webgl") exports.lumilang_shape_enable();
    else present();   /* a still document draws nothing after its first frame */

    return {
        painter,
        present,
        advance(milliseconds, stateText, extra) { return frame(milliseconds, false, stateText, extra); },
        memoryBytes() { return exports.memory.buffer.byteLength; },
        sinkBytes() {   /* the words and the copy of what lies under the scene, both the engine's */
            if (path !== "webgl3d") return 0;
            const camera = new Int32Array(exports.memory.buffer, exports.lumilang_scene_camera(), 24), [width, height] = camera.subarray(18, 20);
            const [, , , , orderCount] = new Int32Array(exports.memory.buffer, exports.lumilang_scene_words(), 5);
            return exports.lumilang_scene_word_count() * 4 + width * height * 2 * (1 + camera[21]) + camera[21] * orderCount * 20;
        },
        framebuffer() { return new Uint8Array(exports.memory.buffer, exports.lumilang_fb(), width * height * 4).slice(); },
    };
}

function canvasPainter(canvas, width, height) {
    const context = canvas.getContext("2d", { alpha: false });
    return {
        draw(pixels, [x, y, dirtyWidth, dirtyHeight]) {
            if (!dirtyWidth) return { drawCalls: 0 };
            const image = new ImageData(new Uint8ClampedArray(pixels.buffer, pixels.byteOffset, pixels.length), width, height);
            context.putImageData(image, 0, 0, x, y, dirtyWidth, dirtyHeight);
            return { drawCalls: 1, pixelsPresented: dirtyWidth * dirtyHeight };
        },
        sync() { context.getImageData(0, 0, 1, 1); },
    };
}

const VERTEX_SHADER = `#version 300 es
in vec2 position; in vec4 color; uniform vec2 screen; out vec4 shade; out vec2 texel;
void main() {
    shade = color; texel = position / screen;
    gl_Position = vec4(position.x / screen.x * 2.0 - 1.0, 1.0 - position.y / screen.y * 2.0, 0.0, 1.0);
}`;
const FRAGMENT_SHADER = `#version 300 es
precision mediump float;
in vec4 shade; in vec2 texel; uniform sampler2D under; uniform bool textured; out vec4 result;
void main() { result = textured ? texture(under, texel) : shade; }`;

function program(gl) {   // namecheck: ok gl, the WebGL context
    const made = gl.createProgram();
    for (const [type, source] of [[gl.VERTEX_SHADER, VERTEX_SHADER], [gl.FRAGMENT_SHADER, FRAGMENT_SHADER]]) {
        const shader = gl.createShader(type);
        gl.shaderSource(shader, source);
        gl.compileShader(shader);
        if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(shader));
        gl.attachShader(made, shader);
    }
    gl.linkProgram(made);
    if (!gl.getProgramParameter(made, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(made));
    return made;
}

/* Whether every turn goes the same way and the edges wind once: then a fan is the fill, with no stencil. */
function convex(points, count) {
    let turned = 0, reversals = 0, lastDirection = 0;
    for (let corner = 0; corner < count; corner++) {
        const here = corner * 2, next = (corner + 1) % count * 2, after = (corner + 2) % count * 2;
        const cross = (points[next] - points[here]) * (points[after + 1] - points[next + 1])
            - (points[next + 1] - points[here + 1]) * (points[after] - points[next]);
        const turn = Math.sign(cross);
        if (turn && turned && turn !== turned) return false;
        turned ||= turn;
        const direction = Math.sign(points[next] - points[here]);
        if (direction && lastDirection && direction !== lastDirection) reversals++;
        lastDirection = direction || lastDirection;
    }
    return reversals <= 2;
}

const FLOATS = 6;   // x y r g b a
const BACKDROP = [0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0];   // one triangle over the screen, in screens

/* One shape's words, its points into `outline`; its colour, clip and box. */
function readShape(list, at, outline) {
    const count = list[at] & 0xff, isConvex = list[at] >> 8 & 1, opacity = (list[at] >> 16 & 0xff) / 255;
    const packed = list[at + 1], red = packed >> 11, green = packed >> 5 & 63, blue = packed & 31;
    /* fb_rgb565()'s widening, so an opaque inside matches the CPU's byte for byte */
    const color = [(red << 3 | red >> 2) / 255, (green << 2 | green >> 4) / 255, (blue << 3 | blue >> 2) / 255, opacity];
    const clip = [list[at + 2], list[at + 3], list[at + 4], list[at + 5]];
    const box = [Infinity, Infinity, -Infinity, -Infinity];
    for (let point = 0; point < count; point++) {
        const x = list[at + SHAPE_HEADER_WORDS + point * 2] / 256, y = list[at + SHAPE_HEADER_WORDS + point * 2 + 1] / 256;
        outline[point * 2] = x; outline[point * 2 + 1] = y;
        box[0] = Math.min(box[0], x); box[1] = Math.min(box[1], y); box[2] = Math.max(box[2], x); box[3] = Math.max(box[3], y);
    }
    return { count, isConvex, color, clip, box, words: SHAPE_HEADER_WORDS + count * 2 };
}

/* A rectangle [x1, y1, x2, y2] with `cut` taken out: up to four rectangles. */
function minusCut([left, top, right, bottom], [cutLeft, cutTop, cutRight, cutBottom]) {
    if (cutRight < left || cutLeft > right || cutBottom < top || cutTop > bottom) return [[left, top, right, bottom]];
    return [[left, top, right, cutTop - 1], [left, cutBottom + 1, right, bottom],
        [left, Math.max(top, cutTop), cutLeft - 1, Math.min(bottom, cutBottom)], [cutRight + 1, Math.max(top, cutTop), right, Math.min(bottom, cutBottom)]]
        .filter(([x1, y1, x2, y2]) => x1 <= x2 && y1 <= y2);
}

/* `clip` less every cut taken after shape number `shape` that reaches its box. */
function piecesOf(clip, [left, top, right, bottom], shape, cuts) {
    let pieces = [clip];
    for (let at = 0; at < cuts.length; at += CUT_WORDS) {
        const [taken, ...cut] = cuts.subarray(at, at + CUT_WORDS);
        if (taken <= shape || cut[2] < left - 1 || cut[0] > right + 1 || cut[3] < top - 1 || cut[1] > bottom + 1) continue;
        pieces = pieces.flatMap((piece) => minusCut(piece, cut));
    }
    return pieces;
}

/* A convex shape's vertices as draws, one a clip piece; it joins the run before it where the clip is the same and the vertices follow. */
function addSolid(ranges, open, clips, first, total) {
    let last = open;
    for (const piece of clips) {
        const key = piece.join();
        if (last && last.key === key && last.first + last.count === first) last.count += total;
        else ranges.push(last = { key, clip: piece, first, count: total });
    }
    return last;
}

/* The shapes become one vertex buffer in draw order, and a list of ranges: a run of convex shapes under one clip is
 * one draw; a concave one is two (its winding into the stencil, then its box where that is not zero). */
function rangeBuilder() {
    const vertices = new Float32Array(1 << 20);
    const outline = new Float32Array(512);
    let used = 0;

    const vertex = (x, y, color) => {
        vertices[used++] = x; vertices[used++] = y;
        vertices[used++] = color[0]; vertices[used++] = color[1]; vertices[used++] = color[2]; vertices[used++] = color[3];
    };
    const fan = (count, color) => {
        for (let corner = 1; corner + 1 < count; corner++)
            for (const point of [0, corner, corner + 1]) vertex(outline[point * 2], outline[point * 2 + 1], color);
    };

    return function build(list, cuts, stats) {
        const ranges = [];
        let open = null, shape = 0;
        used = 0;
        for (let at = 0; at < list.length; shape++) {
            const { count, isConvex, color, clip, box: [left, top, right, bottom], words } = readShape(list, at, outline);
            at += words;
            stats.shapes++;
            if (right <= clip[0] || left > clip[2] + 1 || bottom <= clip[1] || top > clip[3] + 1) continue;
            const clips = piecesOf(clip, [left, top, right, bottom], shape, cuts);   /* where the CPU drew over it, it is left out */
            if (!clips.length) { stats.cut++; continue; }
            const first = used / FLOATS;
            const solid = isConvex || convex(outline, count);
            fan(count, color);
            if (solid) { open = addSolid(ranges, open, clips, first, used / FLOATS - first); continue; }
            stats.concave++;
            const cover = used / FLOATS;
            for (const [x, y] of [[left, top], [right, top], [right, bottom], [left, top], [right, bottom], [left, bottom]]) vertex(x, y, color);
            for (const piece of clips) ranges.push({ key: piece.join(), clip: piece, first, count: cover - first, cover });
            open = null;
        }
        if (used > vertices.length) throw new Error("the vertex buffer overflowed");   /* a typed array drops the rest */
        return { ranges, vertexData: vertices.subarray(0, used) };
    };
}

/* One buffer of FLOATS a vertex, and the texture the CPU's frame goes into. */
function bindInputs(gl, shaders, width, height) {   // namecheck: ok gl, the WebGL context
    gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
    for (const [name, size, offset] of [["position", 2, 0], ["color", 4, 2]]) {
        const location = gl.getAttribLocation(shaders, name);
        gl.enableVertexAttribArray(location);
        gl.vertexAttribPointer(location, size, gl.FLOAT, false, FLOATS * 4, offset * 4);
    }
    gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
    gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA8, width, height);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
}

function gpuPainter(canvas, width, height, antialias) {
    const gl = canvas.getContext("webgl2", { alpha: false, antialias, stencil: true, preserveDrawingBuffer: false });   // namecheck: ok gl, the name every WebGL sample and spec gives the context
    if (!gl) throw new Error("no WebGL 2");
    const shaders = program(gl);
    gl.useProgram(shaders);
    gl.uniform2f(gl.getUniformLocation(shaders, "screen"), width, height);
    const textured = gl.getUniformLocation(shaders, "textured");
    bindInputs(gl, shaders, width, height);
    gl.viewport(0, 0, width, height);
    gl.blendFuncSeparate(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA, gl.ZERO, gl.ONE);
    const build = rangeBuilder();
    const backdrop = new Float32Array(BACKDROP.map((value, at) => value * (at % FLOATS ? height : width)));
    let stats;

    function triangles(first, count) {
        gl.drawArrays(gl.TRIANGLES, first, count);
        stats.drawCalls++;
        stats.triangles += count / 3;
    }

    return {
        draw(pixels, list, cuts) {
            stats = { drawCalls: 0, triangles: 0, shapes: 0, concave: 0, cut: 0 };
            const started = performance.now();
            const { ranges, vertexData } = build(list, cuts, stats);
            const built = performance.now();
            gl.disable(gl.SCISSOR_TEST);
            gl.disable(gl.STENCIL_TEST);
            gl.disable(gl.BLEND);
            gl.clearStencil(0);
            gl.clear(gl.STENCIL_BUFFER_BIT);
            gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, width, height, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
            const uploaded = performance.now();
            gl.bufferData(gl.ARRAY_BUFFER, backdrop, gl.STREAM_DRAW);   /* the CPU's frame */
            gl.uniform1i(textured, 1);
            triangles(0, 3);
            gl.uniform1i(textured, 0);
            gl.bufferData(gl.ARRAY_BUFFER, vertexData, gl.STREAM_DRAW);
            gl.enable(gl.BLEND);
            gl.enable(gl.SCISSOR_TEST);
            for (const range of ranges) {
                const [x1, y1, x2, y2] = range.clip;
                gl.scissor(x1, height - 1 - y2, x2 - x1 + 1, y2 - y1 + 1);
                if (range.cover === undefined) { triangles(range.first, range.count); continue; }
                gl.enable(gl.STENCIL_TEST);
                gl.colorMask(false, false, false, false);
                gl.stencilFunc(gl.ALWAYS, 0, 0xff);
                gl.stencilOpSeparate(gl.FRONT, gl.KEEP, gl.KEEP, gl.INCR_WRAP);
                gl.stencilOpSeparate(gl.BACK, gl.KEEP, gl.KEEP, gl.DECR_WRAP);
                triangles(range.first, range.count);
                gl.colorMask(true, true, true, true);
                gl.stencilFunc(gl.NOTEQUAL, 0, 0xff);
                gl.stencilOp(gl.ZERO, gl.ZERO, gl.ZERO);
                triangles(range.cover, 6);
                gl.disable(gl.STENCIL_TEST);
            }
            stats.milliseconds = { build: built - started, upload: uploaded - built, draws: performance.now() - uploaded };
            return stats;
        },
        /* Top row first; call right after draw(), before the browser takes the buffer. */
        read() {
            const raw = new Uint8Array(width * height * 4), flipped = new Uint8ClampedArray(raw.length);
            gl.readPixels(0, 0, width, height, gl.RGBA, gl.UNSIGNED_BYTE, raw);
            for (let row = 0; row < height; row++)
                flipped.set(raw.subarray((height - 1 - row) * width * 4, (height - row) * width * 4), row * width * 4);
            const failed = gl.getError();
            if (failed) throw new Error(`WebGL error 0x${failed.toString(16)}`);
            return flipped;
        },
        sync() { gl.readPixels(0, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4)); },
        renderer() {
            const info = gl.getExtension("WEBGL_debug_renderer_info");
            return { renderer: gl.getParameter(info ? info.UNMASKED_RENDERER_WEBGL : gl.RENDERER),
                vendor: gl.getParameter(info ? info.UNMASKED_VENDOR_WEBGL : gl.VENDOR), samples: gl.getParameter(gl.SAMPLES) };
        },
    };
}
