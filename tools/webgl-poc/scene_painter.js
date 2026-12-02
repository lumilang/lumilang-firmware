/* @req CAP-15
 * WebGL for a 3D scene: LumiLang hands over the world geometry once (lumilang_scene_words) and its camera every update
 * (lumilang_scene_camera), and this projects them with the panel's own integer arithmetic, culls back faces, shades each
 * face along its ramp and depth-orders with the depth buffer. What the CPU drew (labels, boxes, flow dots) goes back at
 * its place in the engine's draw order: the engine copies what lay under the scene (lumilang_scene_under) and a pixel of
 * the CPU's frame that differs from it was drawn by the CPU; the pixels inside an entry's reach go over what came before
 * it and under what follows, and what changed after the scene (lumilang_scene_after) goes over all of it. Draw order follows
 * the engine's: a run of solids and faces shares one depth buffer, a line or a shadow is painted over whatever came
 * before, and an item the CPU draws ends the run. */
const SOLID = 0, FACE = 1, LINE = 2, BILL = 3, CAST = 4;
const FACE_FLOATS = 13, LINE_FLOATS = 14, FLOATS_OF = { face: FACE_FLOATS, line: LINE_FLOATS };
const WORD = { NONE: 0xFFFF };
const DECAL_BIAS = 1e-4, ITEM_BIAS = 3e-7, KID_BIAS = 1e-6;
const CAMERA = ["generation", "cos", "sin", "pitchSin", "pitchCos", "kx", "kd", "kz", "originX", "originY", "narrow", "lightU", "lightD",
    "lightZ", "shadowU", "shadowD", "contentX", "contentY", "width", "height", "under", "cpu"];

const numbered = (source) => source.split("\n").map((line, at) => (at + 1) + ": " + line).join("\n");

function compile(gl, type, source) {   // namecheck: ok gl, the WebGL context
    const shader = gl.createShader(type);
    gl.shaderSource(shader, source);
    gl.compileShader(shader);
    if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(shader) + "\n" + numbered(source));
    return shader;
}

function link(gl, vertex, fragment) {   // namecheck: ok gl, the WebGL context
    const made = gl.createProgram();
    gl.attachShader(made, compile(gl, gl.VERTEX_SHADER, vertex));
    gl.attachShader(made, compile(gl, gl.FRAGMENT_SHADER, fragment));
    gl.linkProgram(made);
    if (!gl.getProgramParameter(made, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(made));
    return made;
}

/* The engine's words as arrays: items, faces, the corner numbers of each face, world corners, ramps. */
function readScene(words) {
    let at = 0;
    const [itemCount, faceCount, indexCount, vertexCount, orderCount, generation] = words.subarray(0, 6);
    at = 8;
    const order = Array.from(words.subarray(at, at + orderCount));
    at += orderCount + 1;
    const ramps = [];
    for (let ramp = 0; ramp < 16; ramp++) {
        ramps.push({ count: words[at], colours: words.slice(at + 1, at + 9), knots: words.slice(at + 9, at + 17) });
        at += 17;
    }
    const items = [];
    for (let item = 0; item < itemCount; item++, at += 11) {
        const parentOn = words[at + 9], on = (parentOn >> 16) & 0xFF;
        items.push({ kind: words[at] & 0xFF, type: words[at] >> 8, taken: !!(words[at + 1] & 1), hidden: !!(words[at + 1] & 2), flow: !!(words[at + 1] & 4),
            ramp: words[at + 2], colour: words[at + 3], width: words[at + 4], firstVertex: words[at + 5], vertexCount: words[at + 6],
            firstFace: words[at + 7], faceCount: words[at + 8], parent: parentOn & 0xFFFF, on: on > 127 ? on - 256 : on, kids: words[at + 10] });
    }
    const faces = [];
    for (let face = 0; face < faceCount; face++, at += 6)
        faces.push({ first: words[at], count: words[at + 1], flags: words[at + 2], normal: [words[at + 3], words[at + 4], words[at + 5]] });
    const cornerList = words.subarray(at, at + indexCount);
    at += indexCount;
    const corners = words.subarray(at, at + vertexCount * 3);
    at += vertexCount * 3;
    return { items, faces, cornerList, corners, order, ramps, generation, words: at, triangles: new Map() };
}

/* A polygon flattened along its normal's largest axis, and the turn of three of its corners read against the flattened area's sign. */
function flatten(corners) {
    const count = corners.length, normal = [0, 0, 0];
    for (let corner = 0; corner < count; corner++) {
        const here = corners[corner], next = corners[(corner + 1) % count];
        normal[0] += (here[1] - next[1]) * (here[2] + next[2]);
        normal[1] += (here[2] - next[2]) * (here[0] + next[0]);
        normal[2] += (here[0] - next[0]) * (here[1] + next[1]);
    }
    const axis = [0, 1, 2].sort((first, second) => Math.abs(normal[second]) - Math.abs(normal[first]))[0];
    const [across, down] = [0, 1, 2].filter((dimension) => dimension !== axis);
    const flat = corners.map((corner) => [corner[across], corner[down]]);
    let area = 0;
    for (let corner = 0; corner < count; corner++) area += flat[corner][0] * flat[(corner + 1) % count][1] - flat[(corner + 1) % count][0] * flat[corner][1];
    const sign = Math.sign(area) || 1;
    return (first, second, third) => sign * ((flat[second][0] - flat[first][0]) * (flat[third][1] - flat[second][1])
        - (flat[second][1] - flat[first][1]) * (flat[third][0] - flat[second][0]));
}

/* Ear clipping: the polygon's corners 0..count-1 cut into triangles, one ear at a time. */
function clipEars(count, turn) {
    const triangles = [], left = Array.from({ length: count }, (_, corner) => corner);
    while (left.length > 3) {
        let clipped = false;
        for (let at = 0; at < left.length && !clipped; at++) {
            const [before, here, after] = [left[(at + left.length - 1) % left.length], left[at], left[(at + 1) % left.length]];
            const holds = left.some((other) => other !== before && other !== here && other !== after
                && turn(before, here, other) >= 0 && turn(here, after, other) >= 0 && turn(after, before, other) >= 0);
            if (turn(before, here, after) <= 0 || holds) continue;
            triangles.push([before, here, after]);
            left.splice(at, 1);
            clipped = true;
        }
        if (!clipped) break;
    }
    if (left.length === 3) triangles.push([left[0], left[1], left[2]]);
    return triangles;
}

/* A polygon's triangles as corner numbers: a fan where it is convex, ear clipping where it is not. */
function triangulate(corners, count, stats) {   // namecheck: ok triangulate, the geometry verb
    const turn = flatten(corners);
    let convex = true;
    for (let corner = 0; corner < count; corner++) convex &&= turn(corner, (corner + 1) % count, (corner + 2) % count) >= 0;
    if (!convex) {
        stats.concave++;
        return clipEars(count, turn);
    }
    const triangles = [];
    for (let corner = 1; corner + 1 < count; corner++) triangles.push([0, corner, corner + 1]);
    return triangles;
}

/* The face a decal item lies on, or null. */
function parentFace(scene, item) {
    const owner = item.parent === WORD.NONE ? null : scene.items[item.parent];
    return owner && owner.kind === SOLID && item.on >= 0 && item.on < owner.faceCount ? scene.faces[owner.firstFace + item.on] : null;
}

const cornerAt = (scene, vertex) => [scene.corners[vertex * 3], scene.corners[vertex * 3 + 1], scene.corners[vertex * 3 + 2]];

/* The normal a face is seen by (culled where turned away): a shadow's none, a solid's own, a decal's its solid face's. */
function seenNormalOf(item, record, parent, shadow) {
    if (shadow) return [0, 0, 0];
    return item.kind === SOLID ? record.normal : parent ? parent.normal : [0, 0, 0];
}

/* An item's faces as triangles of `into.face`; each face's triangulation is kept for the scene's generation. */
function addFaces(plan, into, item, bias, shadow) {
    const { scene, stats } = plan, parent = parentFace(scene, item);
    for (let face = item.firstFace; face < item.firstFace + item.faceCount; face++) {
        const record = scene.faces[face];
        if (record.flags & 5) continue;   /* S3F_OPEN, S3F_UNDER */
        const corners = [];
        for (let corner = 0; corner < record.count; corner++) corners.push(cornerAt(scene, scene.cornerList[record.first + corner]));
        const normal = parent ? parent.normal : record.normal, seenNormal = seenNormalOf(item, record, parent, shadow);
        if (!scene.triangles.has(face)) scene.triangles.set(face, triangulate(corners, record.count, stats));
        for (const triangle of scene.triangles.get(face))
            for (const corner of triangle) into.face.push(...corners[corner], ...normal, ...seenNormal, item.colour, item.ramp, bias, shadow ? 1 : 0);
        stats.faces++;
    }
}

/* stroke_cap_steps(): the points of a round cap by the stroke's width. */
function capSteps(width) {
    const limits = [2, 4, 8, 16];
    const steps = [1, 2, 3, 5, 7];
    return steps[limits.filter((limit) => width >= limit).length];
}

/* A line's segments, each a fan round the polygon outline_q() makes: two cap steps (stroke_cap_steps()) and four corners. */
function addLine(plan, into, item, bias) {
    const { scene } = plan, parent = parentFace(scene, item), seenNormal = parent ? parent.normal : [0, 0, 0], last = item.firstVertex + item.vertexCount - 1;
    const steps = capSteps(item.width);
    for (let vertex = item.firstVertex; vertex < last; vertex++)
        for (let ring = 1; ring < 2 * steps + 3; ring++)
            for (const at of [0, ring, ring + 1])
                into.line.push(...cornerAt(scene, vertex), ...cornerAt(scene, vertex + 1), ...seenNormal, at, 0, bias, item.colour, item.width);
    plan.stats.segments += Math.max(0, last - item.firstVertex);
}

/* The run of solids and faces gathered so far, as depth-tested batches: its faces, then its lines, the first after a depth clear. */
function flushRun(plan) {
    if (!plan.run) return;
    let clear = true;
    for (const program of ["face", "line"]) {
        const first = plan.sink[program].length / FLOATS_OF[program], floats = plan.run[program];
        for (const value of floats) plan.sink[program].push(value);   /* not push(...): a long run overflows the stack */
        if (floats.length) plan.batches.push({ program, depth: true, first, count: floats.length / FLOATS_OF[program], clear });
        clear &&= !floats.length;
    }
    plan.run = plan.tail = null;
}

/* What `write` adds to the plan's own arrays, painted over what came before; consecutive ones of one program are one draw. */
function addPainted(plan, program, write) {
    flushRun(plan);
    const before = plan.sink[program].length;
    write(plan.sink);
    const added = (plan.sink[program].length - before) / FLOATS_OF[program];
    if (plan.tail && plan.tail.program === program) plan.tail.count += added;
    else plan.batches.push(plan.tail = { program, depth: false, first: before / FLOATS_OF[program], count: added, clear: false });
}

/* An item the CPU draws: its pixels go over what came before, from the engine's reach for its place in the order. */
function addOver(plan, position) {
    flushRun(plan);
    if (plan.hostsCpu) plan.batches.push({ program: "over", position });
}

/* A line or a shadow: never sorted, so it ends a run whether or not it shows; a lead or a flow's dots follow it from the CPU. */
function addPaintedItem(plan, item, position) {
    flushRun(plan);
    if (item.taken && !item.hidden) {
        const cast = item.kind === CAST;
        addPainted(plan, cast ? "face" : "line", (into) => cast ? addFaces(plan, into, item, 0, true) : addLine(plan, into, item, 0));
    }
    if (!item.taken || item.flow) addOver(plan, position);
}

/* A solid or face of the run, then its decals, each a little nearer than the one before. */
function addRunItem(plan, top, item) {
    const { scene } = plan, bias = plan.runIndex++ * ITEM_BIAS;
    plan.run ||= { face: [], line: [] };
    addFaces(plan, plan.run, item, bias, false);
    for (let decalAt = top + 1, decalOrder = 0; decalAt <= top + item.kids; decalAt++, decalOrder++) {
        const decal = scene.items[decalAt], decalBias = bias + DECAL_BIAS + decalOrder * KID_BIAS;
        if (decal.hidden || !decal.taken) continue;
        if (decal.kind === LINE) addLine(plan, plan.run, decal, decalBias);
        else addFaces(plan, plan.run, decal, decalBias, false);
    }
}

/* The draw plan: vertex arrays and batches in the engine's draw order. A run of solids and faces is drawn together, its
 * decals' lines after its faces (the depth test orders them), after one depth clear; a line or a shadow is painted over
 * what came before it, and consecutive ones of one kind are one draw. */
function buildPlan(scene, stats, order, hostsCpu) {
    const plan = { scene, stats, hostsCpu, sink: { face: [], line: [] }, batches: [], run: null, tail: null, runIndex: 0 };
    for (const [position, top] of order.entries()) {
        const item = scene.items[top];
        if (item.kind === LINE || item.kind === CAST) addPaintedItem(plan, item, position);
        else if (!item.taken) addOver(plan, position);   /* a box, or a solid the CPU keeps */
        else if (!item.hidden) addRunItem(plan, top, item);
    }
    flushRun(plan);
    return { faceVertices: new Float32Array(plan.sink.face), lineVertices: new Float32Array(plan.sink.line), batches: plan.batches };
}

/* The shader sources (shaders/*.glsl) with `#include projection` read in. */
function sources(shaders) {
    const read = (name) => shaders[name].replace("#include projection", shaders.projection);
    return { face: read("face.vert"), line: read("line.vert"), flat: shaders["flat.frag"], screenVertex: shaders["screen.vert"], screenFragment: shaders["screen.frag"] };
}

const LAYOUTS = {
    face: [["position", 3], ["normal", 3], ["seenNormal", 3], ["paint", 1], ["extra", 3]],
    line: [["startAt", 3], ["endAt", 3], ["seenNormal", 3], ["corner", 3], ["paint", 1], ["width", 1]],
};

/* The WebGL context, the three programs, a buffer and a vertex array for each vertex layout, and the CPU frame's texture. */
function createPipeline({ canvas, antialias, width, height, shaders }) {
    const gl = canvas.getContext("webgl2", { alpha: false, antialias, depth: true, stencil: false, preserveDrawingBuffer: false });   // namecheck: ok gl, the name every WebGL sample and spec gives the context
    if (!gl) throw new Error("no WebGL 2");
    const code = sources(shaders);
    const passes = { face: link(gl, code.face, code.flat), line: link(gl, code.line, code.flat), screen: link(gl, code.screenVertex, code.screenFragment) };
    const buffers = {}, arrays = {};
    for (const [name, layout] of Object.entries(LAYOUTS)) {
        buffers[name] = gl.createBuffer();
        arrays[name] = gl.createVertexArray();
        gl.bindVertexArray(arrays[name]);
        gl.bindBuffer(gl.ARRAY_BUFFER, buffers[name]);
        const stride = (name === "face" ? FACE_FLOATS : LINE_FLOATS) * 4;
        let offset = 0;
        for (const [attribute, size] of layout) {
            const location = gl.getAttribLocation(passes[name], attribute);
            gl.enableVertexAttribArray(location);
            gl.vertexAttribPointer(location, size, gl.FLOAT, false, stride, offset);
            offset += size * 4;
        }
    }
    const frameTexture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, frameTexture);
    gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA8, width, height);
    gl.viewport(0, 0, width, height);
    return { gl, passes, buffers, arrays, frameTexture, underTexture: gl.createTexture(), afterTexture: gl.createTexture(), underSize: [0, 0], width, height, plan: null, generation: -1, scene: null, order: null };   // namecheck: ok gl, the WebGL context
}

const uniform = ({ gl }, program, name) => gl.getUniformLocation(program, name);   // namecheck: ok gl, the WebGL context

/* The engine's camera, as the words of lumilang_scene_camera() name them. */
function readCamera(exports) {
    const words = new Int32Array(exports.memory.buffer, exports.lumilang_scene_camera(), 24);
    return Object.fromEntries(CAMERA.map((name, at) => [name, words[at]]));
}

function setCamera(pipeline, program, view) {
    const { gl } = pipeline;   // namecheck: ok gl, the WebGL context
    gl.useProgram(program);
    gl.uniform4i(uniform(pipeline, program, "cam0"), view.cos, view.sin, view.pitchSin, view.pitchCos);
    gl.uniform4i(uniform(pipeline, program, "cam1"), view.kx, view.kd, view.kz, 0);
    gl.uniform4i(uniform(pipeline, program, "cam2"), view.originX, view.originY, view.shadowU, view.shadowD);
    gl.uniform4i(uniform(pipeline, program, "cam3"), view.lightU, view.lightD, view.lightZ, 0);
    gl.uniform4i(uniform(pipeline, program, "box"), view.contentX, view.contentY, pipeline.width, pipeline.height);
    gl.uniform1i(uniform(pipeline, program, "debugMode"), globalThis.sceneDebug?.mode ?? 0);
}

/* The plan for `order` (the engine's draw order this update), its buffers. */
function planScene(pipeline, order, hostsCpu) {
    const { gl } = pipeline;   // namecheck: ok gl, the WebGL context
    const counted = { faces: 0, segments: 0, concave: 0 };
    pipeline.plan = buildPlan(pipeline.scene, counted, order, hostsCpu);
    pipeline.plan.counted = counted;
    pipeline.order = order;
    gl.bindBuffer(gl.ARRAY_BUFFER, pipeline.buffers.face);
    gl.bufferData(gl.ARRAY_BUFFER, pipeline.plan.faceVertices, gl.STATIC_DRAW);
    gl.bindBuffer(gl.ARRAY_BUFFER, pipeline.buffers.line);
    gl.bufferData(gl.ARRAY_BUFFER, pipeline.plan.lineVertices, gl.STATIC_DRAW);
}

/* The scene's geometry read again: the scene, its ramps. */
function loadScene(pipeline, exports) {
    const { gl } = pipeline, count = exports.lumilang_scene_word_count();   // namecheck: ok gl, the WebGL context
    const scene = readScene(new Int32Array(exports.memory.buffer, exports.lumilang_scene_words(), count));
    if (scene.words !== count) throw new Error(`scene words: read ${scene.words} of ${count}`);
    pipeline.scene = scene;
    pipeline.order = null;
    const counts = new Int32Array(16), colours = new Int32Array(128), knots = new Int32Array(128);
    scene.ramps.forEach((ramp, at) => { counts[at] = ramp.count; colours.set(ramp.colours, at * 8); knots.set(ramp.knots, at * 8); });
    gl.useProgram(pipeline.passes.face);
    gl.uniform4iv(uniform(pipeline, pipeline.passes.face, "rampCount"), counts);
    gl.uniform4iv(uniform(pipeline, pipeline.passes.face, "rampColour"), colours);
    gl.uniform4iv(uniform(pipeline, pipeline.passes.face, "rampKnot"), knots);
    pipeline.generation = scene.generation;
}

/* This update's draw order and each entry's reach (content px; x2 < x1: nothing), as the engine left them after sorting and framing. */
function readFrame(exports, count) {
    const words = new Int32Array(exports.memory.buffer, exports.lumilang_scene_frame(), count * 5);
    return { order: Array.from({ length: count }, (_, at) => words[at * 5]), reach: Array.from({ length: count }, (_, at) => Array.from(words.subarray(at * 5 + 1, at * 5 + 5))) };
}

const sameOrder = (first, second) => !!second && first.length === second.length && first.every((value, at) => value === second[at]);

/* The CPU's frame, what lay under the scene and what lay there once its CPU items were drawn (RGB565, one unsigned short a pixel), into their textures. */
function uploadFrame(pipeline, exports, view, pixels) {
    const { gl, width, height } = pipeline, [boxWidth, boxHeight] = [view.width, view.height];   // namecheck: ok gl, the WebGL context
    gl.bindTexture(gl.TEXTURE_2D, pipeline.frameTexture);
    gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, width, height, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    const resized = pipeline.underSize[0] !== boxWidth || pipeline.underSize[1] !== boxHeight;
    const copies = [[gl.TEXTURE1, "underTexture", exports.lumilang_scene_under()]];
    if (view.cpu) copies.push([gl.TEXTURE2, "afterTexture", exports.lumilang_scene_after()]);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 2);
    for (const [unit, name, at] of copies) {
        gl.activeTexture(unit);
        if (resized) {
            gl.deleteTexture(pipeline[name]);
            pipeline[name] = gl.createTexture();
            gl.bindTexture(gl.TEXTURE_2D, pipeline[name]);
            gl.texStorage2D(gl.TEXTURE_2D, 1, gl.R16UI, boxWidth, boxHeight);
            gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
            gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
        }
        gl.bindTexture(gl.TEXTURE_2D, pipeline[name]);
        gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, boxWidth, boxHeight, gl.RED_INTEGER, gl.UNSIGNED_SHORT, new Uint16Array(exports.memory.buffer, at, boxWidth * boxHeight));
    }
    if (resized) pipeline.underSize = [boxWidth, boxHeight];
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
    gl.activeTexture(gl.TEXTURE0);
}

/* The CPU's frame over the scissored part of the screen: all of it, or (`unit` of the copy to compare with) only what differs from that copy. */
function screenPass(pipeline, view, unit) {
    const { gl } = pipeline, program = pipeline.passes.screen;   // namecheck: ok gl, the WebGL context
    gl.useProgram(program);
    gl.uniform1i(uniform(pipeline, program, "frame"), 0);
    gl.uniform1i(uniform(pipeline, program, "under"), unit || 1);
    gl.uniform4i(uniform(pipeline, program, "box"), view.contentX, view.contentY, pipeline.width, pipeline.height);
    gl.uniform1i(uniform(pipeline, program, "over"), unit ? 1 : 0);
    gl.bindVertexArray(null);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
}

/* The scissor on a rectangle of the scene's box (content px), clipped to the box. */
function boxScissor(pipeline, view, [x1, y1, x2, y2]) {   // namecheck: ok scissor, the GL call's own word
    const { gl } = pipeline;   // namecheck: ok gl, the WebGL context
    const left = Math.max(0, x1), top = Math.max(0, y1), right = Math.min(view.width - 1, x2), bottom = Math.min(view.height - 1, y2);
    if (right < left || bottom < top) return false;
    gl.scissor(view.contentX + left, pipeline.height - (view.contentY + bottom) - 1, right - left + 1, bottom - top + 1);
    return true;
}

/* The plan's batches in order, a run of solids after a clear of the depth buffer; returns the triangles drawn. An
 * `over` batch puts back what the CPU drew inside its entry's reach. */
function drawBatches(pipeline, view, frame) {
    const { gl } = pipeline;   // namecheck: ok gl, the WebGL context
    let triangles = 0;
    gl.depthFunc(gl.LEQUAL);
    for (const batch of pipeline.plan.batches) {
        if (batch.program === "over") {
            gl.disable(gl.DEPTH_TEST);
            if (boxScissor(pipeline, view, frame.reach[batch.position])) screenPass(pipeline, view, 1);
            boxScissor(pipeline, view, [0, 0, view.width - 1, view.height - 1]);
            continue;
        }
        if (batch.depth) {
            gl.enable(gl.DEPTH_TEST);
            gl.depthMask(true);
            if (batch.clear) { gl.clearDepth(1); gl.clear(gl.DEPTH_BUFFER_BIT); }
        } else gl.disable(gl.DEPTH_TEST);
        gl.useProgram(pipeline.passes[batch.program]);
        gl.bindVertexArray(pipeline.arrays[batch.program]);
        gl.drawArrays(gl.TRIANGLES, batch.first, batch.count);
        triangles += batch.count / 3;
    }
    return triangles;
}

/* One frame: the CPU's picture, the scene inside its box with the CPU's items at their places in it, and what the CPU drew after the scene over it. Times are software GL's: no figure of a GPU's. */
function drawFrame(pipeline, exports, pixels) {
    const { gl, height } = pipeline, view = readCamera(exports);   // namecheck: ok gl, the WebGL context
    if (!view.under || !view.narrow) throw new Error(`scene sink: ${view.under ? "a camera past the narrow arithmetic" : "nothing copied from under the scene"}`);
    const stats = { drawCalls: 0, triangles: 0, shapes: 0, concave: 0, rebuilt: 0 };
    const started = performance.now();
    if (view.generation !== pipeline.generation) { loadScene(pipeline, exports); stats.rebuilt = 1; }
    const frame = view.cpu ? readFrame(exports, pipeline.scene.order.length) : null;
    const order = frame ? frame.order : pipeline.scene.order;
    if (!sameOrder(order, pipeline.order)) { planScene(pipeline, order, !!frame); stats.rebuilt = 1; }
    const built = performance.now();
    uploadFrame(pipeline, exports, view, pixels);
    const uploaded = performance.now();
    gl.disable(gl.SCISSOR_TEST);
    gl.disable(gl.DEPTH_TEST);
    gl.disable(gl.BLEND);
    screenPass(pipeline, view, 0);
    gl.enable(gl.SCISSOR_TEST);
    boxScissor(pipeline, view, [0, 0, view.width - 1, view.height - 1]);
    setCamera(pipeline, pipeline.passes.face, view);
    setCamera(pipeline, pipeline.passes.line, view);
    stats.triangles = drawBatches(pipeline, view, frame);
    gl.disable(gl.DEPTH_TEST);
    screenPass(pipeline, view, view.cpu ? 2 : 1);
    stats.drawCalls = pipeline.plan.batches.length + 2;
    stats.shapes = pipeline.plan.counted.faces + pipeline.plan.counted.segments;
    stats.concave = pipeline.plan.counted.concave;
    stats.milliseconds = { build: built - started, upload: uploaded - built, draws: performance.now() - uploaded };
    return stats;
}

export function scenePainter({ canvas, width, height, antialias, exports, shaders }) {
    const pipeline = createPipeline({ canvas, antialias, width, height, shaders }), { gl } = pipeline;   // namecheck: ok gl, the WebGL context
    return {
        draw(pixels) { return drawFrame(pipeline, exports, pixels); },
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
