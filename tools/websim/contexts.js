/* Many live documents in one render.wasm instance: each is a context with its own tree, clock and touch, and they share the
 * module, the theme, the fonts, the caches and one framebuffer. <lumilang-widget>, the website's panels and test_contexts.js
 * all switch contexts here.
 *
 *   const contexts = Contexts.of(module, instance);   // null: this module has none, so give each document an instance
 *   const id = contexts.open();
 *   contexts.select(id); instance.call(); for (const [x, y, w, h] of contexts.areas()) ...
 *
 * No `await` may lie between select() and reading the picture: the framebuffer is the next context's after it.
 * One instance draws one density and one display class: it has one set of faces (lumilang_fonts.c), and a context that
 * asks for another refills it under the others' feet. Give each density, and each theme environment, an instance.
 * A context's part of the module is LVGL's displays, timers and animations (host_render.c lumilang_ctx_select) and the
 * statics the module's own section lumilang.contexts names, which this swaps. @req WEB-23
 */
const SECTION = "lumilang.contexts";

/** The statics a context of `module` owns, [address, bytes] each; null where the module names none. */
export function contextBlocks(module) {
    const [section] = WebAssembly.Module.customSections(module, SECTION);
    const blocks = section ? JSON.parse(new TextDecoder().decode(section)) : [];
    return blocks.length ? blocks : null;
}

export class Contexts {
    /** `instance` is wasi.js's resident(module), before its first call. */
    static of(module, instance) {
        const { lumilang_ctx_select, lumilang_ctx_redraw, lumilang_fb_areas } = instance.exports;
        const blocks = lumilang_ctx_select && lumilang_ctx_redraw && lumilang_fb_areas ? contextBlocks(module) : null;
        return blocks && new Contexts(instance.exports, blocks);
    }

    constructor(exports, blocks) {
        this.exports = exports;
        this.blocks = blocks;
        this.bytes = blocks.reduce((sum, [, length]) => sum + length, 0);
        this.saved = new Map();   // context -> its statics while another is current
        this.current = 0;         // the instance's own, never a document's: it holds what a new context starts from
        this.next = 1;
        this.spare = [];
        this.saved.set(0, this.#statics(new Uint8Array(this.bytes), true));
        exports.lumilang_fb_areas();   // from the first frame on, each changed area by itself
    }

    #statics(kept, save) {
        const memory = new Uint8Array(this.exports.memory.buffer);
        let offset = 0;
        for (const [address, length] of this.blocks) {
            if (save) kept.set(memory.subarray(address, address + length), offset);
            else memory.set(kept.subarray(offset, offset + length), address);
            offset += length;
        }
        return kept;
    }

    /** A context for a new document, whose first frame must be a cold one: it may be one that was freed. */
    open() { return this.spare.pop() ?? this.next++; }

    /** Its document is gone; what it holds goes when the next document draws in it. */
    free(id) { this.spare.push(id); }

    /** The next call draws context `id`. Throws where the module has no memory for it: then the instance is spent. */
    select(id) {
        if (id === this.current) return;
        if (this.current) {
            if (!this.saved.has(this.current)) this.saved.set(this.current, new Uint8Array(this.bytes));
            this.#statics(this.saved.get(this.current), true);
        }
        this.#statics(this.saved.get(id) ?? this.saved.get(0), false);
        this.current = id;
        if (this.exports.lumilang_ctx_select(id) < 0) throw new Error("the renderer has no memory for another screen");
    }

    /** The current context's next frame draws its whole screen: its canvas lost its picture. */
    redraw() { this.exports.lumilang_ctx_redraw(); }

    /** [x, y, width, height] of each area the last frame drew, in the framebuffer; what lies between them is another context's. */
    areas() {
        const at = this.exports.lumilang_fb_areas(), count = this.exports.lumilang_fb_area_count();
        const all = new Int32Array(this.exports.memory.buffer, at, 4 * count);
        return Array.from({ length: count }, (_, area) => [...all.subarray(4 * area, 4 * area + 4)]);
    }
}
