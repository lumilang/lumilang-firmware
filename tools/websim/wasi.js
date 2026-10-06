/* A WASI preview1 host, in the browser, for tools/wasmsim's render.wasm.
 *
 * The module this serves is not written for a browser and is not changed to
 * run in one. It is the same wasm32-wasip1 command `wasmsim.py check` renders
 * 125 screens with under WAMR, and the whole design of this file follows from
 * that: the panel's renderer keeps its `main(argc, argv)`, keeps `fopen`ing
 * the document and keeps `fwrite`ing a PNG, and the browser supplies the
 * fifteen imports that make those work. Nothing is reimplemented in
 * JavaScript, because a second renderer is the thing this page exists to
 * avoid.
 *
 * The fifteen are what the module actually imports - `wasmsim.py` prints them
 * and this file implements that list exactly:
 *
 *   args_get args_sizes_get environ_get environ_sizes_get clock_time_get
 *   fd_close fd_fdstat_get fd_fdstat_set_flags fd_prestat_get
 *   fd_prestat_dir_name fd_read fd_seek fd_write path_open proc_exit
 *
 * The filesystem is a Map of Uint8Arrays with one preopened directory, "/",
 * on fd 3. That is enough: a render reads the document and the icons its
 * provider served (`iconsOf()` below), and writes the PNG. Fonts and the theme
 * are linked into the module, so there is nothing else on disk to find.
 *
 * A wasip1 *command* runs once - `_start` ends in `proc_exit` and the
 * instance's memory is spent - so `run()` instantiates the module for each
 * render. Compiling is the expensive half and it is done once; instantiation
 * is cheap, and it is also what makes every render start from the same
 * zeroed heap, which is what the native tool gets from a fresh process.
 *
 * `resident()` below is the other way round: one instance, a frame per call,
 * for a page that draws thirty a second. It is the same picture either way
 * and test_resident.js is what holds it to that.
 */

const ESUCCESS = 0, EBADF = 8, EINVAL = 28, ENOENT = 44, ENOTDIR = 54;

const FILETYPE_UNKNOWN = 0, FILETYPE_CHARACTER_DEVICE = 2,
      FILETYPE_DIRECTORY = 3, FILETYPE_REGULAR_FILE = 4;

const OFLAGS_CREAT = 1, OFLAGS_DIRECTORY = 2, OFLAGS_EXCL = 4, OFLAGS_TRUNC = 8;

const RIGHTS_ALL = 0xffffffffffffffffn;

/* A module with no `lumilang_frame`: not resident-capable, unlike an instantiate that failed (memory). */
export class NoFrameExport extends Error {}

/* proc_exit has no return, so the only way out of `_start` is to unwind. */
export class Exit extends Error {
    constructor(code) { super(`exit ${code}`); this.code = code; }
}

class OpenFile {
    constructor(name, data, append) {
        this.name = name;
        this.data = data;          // Uint8Array, grown on write
        this.len = data.length;
        this.pos = append ? data.length : 0;
    }
    bytes() { return this.data.subarray(0, this.len); }
    write(chunk) {
        const need = this.pos + chunk.length;
        if (need > this.data.length) {
            const grown = new Uint8Array(Math.max(need, this.data.length * 2, 4096));
            grown.set(this.data.subarray(0, this.len));
            this.data = grown;
        }
        this.data.set(chunk, this.pos);
        this.pos = need;
        if (need > this.len) this.len = need;
    }
}

export class Wasi {
    /* files: Map name -> Uint8Array, taken as the initial contents of "/".
     * Names are stored without a leading slash; the module opens "/doc.json"
     * and wasi-libc hands us "doc.json" relative to the preopen. */
    constructor({ args = [], env = [], files = new Map(), stdout, stderr } = {}) {
        this.args = args;
        this.env = env;
        this.files = new Map();
        for (const [k, v] of files) this.files.set(k.replace(/^\/+/, ""), v);
        this.out = stdout || (() => {});
        this.err = stderr || (() => {});
        this.fds = new Map();       // fd -> OpenFile, for 3+
        this.nextFd = 4;            // 0,1,2 stdio; 3 is the preopen "/"
        this.exitCode = null;
        this.memory = null;
        this.decoder = new TextDecoder();
        this.encoder = new TextEncoder();
    }

    bind(instance) { this.memory = instance.exports.memory; }

    /* The memory can grow under us, so the views are made per call rather
     * than cached. This is the one place a stale view would show up as a
     * silently corrupt render. */
    get view() { return new DataView(this.memory.buffer); }
    get u8() { return new Uint8Array(this.memory.buffer); }

    str(ptr, len) { return this.decoder.decode(this.u8.subarray(ptr, ptr + len)); }

    /* Both halves of the args/environ protocol from one list: first call
     * reports the sizes, second writes the pointers and the bytes. */
    #vecSizes(list, countPtr, sizePtr) {
        const v = this.view;
        v.setUint32(countPtr, list.length, true);
        v.setUint32(sizePtr, list.reduce(
            (n, s) => n + this.encoder.encode(s).length + 1, 0), true);
        return ESUCCESS;
    }

    #vecGet(list, ptrPtr, bufPtr) {
        const v = this.view, mem = this.u8;
        let p = bufPtr;
        list.forEach((s, i) => {
            v.setUint32(ptrPtr + i * 4, p, true);
            const b = this.encoder.encode(s);
            mem.set(b, p); p += b.length;
            mem[p++] = 0;
        });
        return ESUCCESS;
    }

    #iovecs(ptr, count) {
        const v = this.view, out = [];
        for (let i = 0; i < count; i++) {
            out.push([v.getUint32(ptr + i * 8, true),
                      v.getUint32(ptr + i * 8 + 4, true)]);
        }
        return out;
    }

    get imports() {
        const self = this;
        return {
            wasi_snapshot_preview1: {
                args_sizes_get: (c, s) => self.#vecSizes(self.args, c, s),
                args_get: (p, b) => self.#vecGet(self.args, p, b),
                environ_sizes_get: (c, s) => self.#vecSizes(self.env, c, s),
                environ_get: (p, b) => self.#vecGet(self.env, p, b),

                /* Deterministic renders do not read the clock - `--tick`
                 * drives LVGL - but wasi-libc's startup can, so it answers
                 * rather than trapping. */
                clock_time_get: (id, precision, out) => {
                    const ms = (typeof performance !== "undefined" && id === 1)
                        ? performance.now() : Date.now();
                    self.view.setBigUint64(out, BigInt(Math.round(ms * 1e6)), true);
                    return ESUCCESS;
                },

                fd_fdstat_get: (fd, out) => {
                    const v = self.view;
                    let type = FILETYPE_UNKNOWN;
                    if (fd === 0 || fd === 1 || fd === 2) type = FILETYPE_CHARACTER_DEVICE;
                    else if (fd === 3) type = FILETYPE_DIRECTORY;
                    else if (self.fds.has(fd)) type = FILETYPE_REGULAR_FILE;
                    else return EBADF;
                    v.setUint8(out, type);
                    v.setUint16(out + 2, 0, true);          // fs_flags
                    v.setBigUint64(out + 8, RIGHTS_ALL, true);
                    v.setBigUint64(out + 16, RIGHTS_ALL, true);
                    return ESUCCESS;
                },
                fd_fdstat_set_flags: () => ESUCCESS,

                /* One preopen, fd 3, named "/". wasi-libc builds its relative
                 * path table from these two calls and nothing else. */
                fd_prestat_get: (fd, out) => {
                    if (fd !== 3) return EBADF;
                    const v = self.view;
                    v.setUint8(out, 0);                     // tag: dir
                    v.setUint32(out + 4, 1, true);          // len("/")
                    return ESUCCESS;
                },
                fd_prestat_dir_name: (fd, ptr, len) => {
                    if (fd !== 3) return EBADF;
                    if (len < 1) return EINVAL;
                    self.u8[ptr] = 0x2f;                    // '/'
                    return ESUCCESS;
                },

                path_open: (dirfd, dirflags, pathPtr, pathLen, oflags,
                            rightsBase, rightsInh, fdflags, out) => {
                    if (dirfd !== 3) return EBADF;
                    if (oflags & OFLAGS_DIRECTORY) return ENOTDIR;
                    const name = self.str(pathPtr, pathLen).replace(/^\/+/, "");
                    let data = self.files.get(name);
                    if (data === undefined) {
                        if (!(oflags & OFLAGS_CREAT)) return ENOENT;
                        data = new Uint8Array(0);
                    } else if (oflags & OFLAGS_EXCL) {
                        return EINVAL;
                    }
                    if (oflags & OFLAGS_TRUNC) data = new Uint8Array(0);
                    const fd = self.nextFd++;
                    const f = new OpenFile(name, data, false);
                    if (oflags & (OFLAGS_CREAT | OFLAGS_TRUNC)) {
                        /* A file the module creates is published back into
                         * the tree as soon as it is closed; see fd_close. */
                        f.created = true;
                    }
                    self.fds.set(fd, f);
                    self.view.setUint32(out, fd, true);
                    return ESUCCESS;
                },

                fd_read: (fd, iovs, n, out) => {
                    const f = self.fds.get(fd);
                    if (!f) return fd === 0 ? (self.view.setUint32(out, 0, true), ESUCCESS) : EBADF;
                    let read = 0;
                    for (const [buf, len] of self.#iovecs(iovs, n)) {
                        const take = Math.min(len, f.len - f.pos);
                        if (take <= 0) break;
                        self.u8.set(f.data.subarray(f.pos, f.pos + take), buf);
                        f.pos += take; read += take;
                    }
                    self.view.setUint32(out, read, true);
                    return ESUCCESS;
                },

                fd_write: (fd, iovs, n, out) => {
                    const chunks = self.#iovecs(iovs, n);
                    let written = 0;
                    if (fd === 1 || fd === 2) {
                        let text = "";
                        for (const [buf, len] of chunks) {
                            text += self.decoder.decode(self.u8.subarray(buf, buf + len));
                            written += len;
                        }
                        (fd === 1 ? self.out : self.err)(text);
                    } else {
                        const f = self.fds.get(fd);
                        if (!f) return EBADF;
                        for (const [buf, len] of chunks) {
                            f.write(self.u8.slice(buf, buf + len));
                            written += len;
                        }
                    }
                    self.view.setUint32(out, written, true);
                    return ESUCCESS;
                },

                fd_seek: (fd, offset, whence, out) => {
                    const f = self.fds.get(fd);
                    if (!f) return EBADF;
                    const off = Number(offset);
                    const base = whence === 0 ? 0 : whence === 1 ? f.pos : f.len;
                    const pos = base + off;
                    if (pos < 0) return EINVAL;
                    f.pos = pos;
                    self.view.setBigUint64(out, BigInt(pos), true);
                    return ESUCCESS;
                },

                fd_close: (fd) => {
                    const f = self.fds.get(fd);
                    if (!f) return EBADF;
                    /* stdio is line-buffered by wasi-libc and a PNG is not,
                     * so a written file is only complete here. */
                    self.files.set(f.name, f.bytes().slice());
                    self.fds.delete(fd);
                    return ESUCCESS;
                },

                proc_exit: (code) => { self.exitCode = code; throw new Exit(code); },
            },
        };
    }
}

/* `meter` (meter.js) must be bound before any module code runs. */
async function instantiate(module, wasi, meter) {
    const instance = await WebAssembly.instantiate(
        module, meter ? { ...wasi.imports, ...meter.imports } : wasi.imports);
    wasi.bind(instance);
    meter?.bind(instance.exports);
    return instance;
}

/* One render: a fresh instance, `_start`, and whatever it left in the tree.
 *
 * `module` is a compiled WebAssembly.Module, compiled once by the caller.
 * Returns {code, stdout, stderr, files} - files being the same Map the run
 * saw, so the PNG the module wrote is simply an entry in it.
 *
 * `env` is a list of "NAME=value" strings. The theme is not a command-line
 * argument anywhere in this tree: lumilang_theme_init() reads LUMILANG_THEME,
 * LUMILANG_THEME_SEED, LUMILANG_THEME_DISPLAY and LUMILANG_THEME_PALETTE from the
 * environment, on the panel and in the host harness alike (PLG-30), so a
 * caller that wants a theme has to be able to set one. The Wasi class has
 * always served environ_get; only this wrapper withheld it.
 */
export async function run(module, { args = [], env = [], files = new Map(), meter = null } = {}) {
    let stdout = "", stderr = "";
    const wasi = new Wasi({
        args, env, files,
        stdout: (s) => { stdout += s; },
        stderr: (s) => { stderr += s; },
    });
    const instance = await instantiate(module, wasi, meter);
    let code = 0;
    try {
        instance.exports._start();
    } catch (e) {
        if (e instanceof Exit) code = e.code;
        else throw e;
    }
    /* Anything still open when main returned - wasi-libc flushes and closes
     * on exit, so this is belt and braces. */
    for (const [fd, f] of wasi.fds) wasi.files.set(f.name, f.bytes().slice());
    return { code, stdout, stderr, files: wasi.files };
}

/* Many renders, one instance.
 *
 * `run()` above is what a wasip1 command is: `_start` ends in proc_exit and
 * that instance's memory is spent, so a page drawing at 30fps paid for a
 * whole process - LVGL, the theme, the fonts, the display - thirty times a
 * second. A module that exports `lumilang_frame` (plugin/host/render/host_render.c)
 * is instantiated once here and called per frame instead. A call without
 * `--resume` renders the frame a boot would, and test_resident.js is what
 * says so; with it the tree and the clock carry over (WEB-10).
 *
 * Constructors are `_start`'s job in a command, so a host that never calls it
 * runs them itself - which is why the module exports `__wasm_call_ctors`.
 *
 * `files` is the live filesystem: the caller writes the document and the
 * command line into it between calls, which is the argv a command gets once
 * and this one gets per frame. `call()` returns run()'s own shape. The
 * module's error paths do call exit(), and an instance that has exited
 * cannot be called again - it says so with `dead`, which is a caller's cue
 * to fall back to run().
 */
export async function resident(module, { env = [], files = new Map(), meter = null } = {}) {
    let stdout = "", stderr = "";
    const wasi = new Wasi({
        args: ["render"], env, files,
        stdout: (s) => { stdout += s; },
        stderr: (s) => { stderr += s; },
    });
    const instance = await instantiate(module, wasi, meter);
    if (typeof instance.exports.lumilang_frame !== "function")
        throw new NoFrameExport("this render.wasm has no lumilang_frame export");
    instance.exports.__wasm_call_ctors?.();

    const self = {
        files: wasi.files,
        exports: instance.exports,
        dead: false,
        call(name = "lumilang_frame") {
            if (self.dead) throw new Error("instance has exited");
            stdout = "";
            stderr = "";
            let code = 0;
            try {
                code = instance.exports[name]();
            } catch (e) {
                if (!(e instanceof Exit)) throw e;
                code = e.code;
                self.dead = true;
            }
            for (const [, f] of wasi.fds) wasi.files.set(f.name, f.bytes().slice());
            // `files` is the live tree: take the frame before any await, or the next call replaces it (#818).
            return { code, stdout, stderr, files: wasi.files };
        },
    };
    return self;
}

/* ---------------------------------------------------------------- icons ---
 * A browser host's icon store (lumilang/SPEC.md section 5): what a document's
 * `icons.provider` served, kept for the page's life and lent to the module as
 * the files under host_render.c's `--icons` directory. The module names what
 * it lacked on @@ICON lines, and each name is fetched once. @req UI-85 */
const ICON_NAME = /^[a-z0-9][a-z0-9:_.-]{0,63}$/;   // lumilang.schema.json's icon_name
const ICON_PROVIDER = /^https?:\/\/[^\s]+\/$/;      // lumilangcheck's icons.js
const ICON_BYTES = 12 + 48 * 48;                    // the largest A8 a store takes, header included
const RETRY_MS = 4000, RETRY_MAX_MS = 300000;
const providers = new Map();                        // provider -> its store
const named = new Map();                            // document text -> its provider's store, or null

function iconStore(provider, dir, fetcher) {
    const got = new Map();      // name -> Uint8Array
    const asked = new Map();    // name -> {again: when it may be asked once more, wait}
    /* Whether it arrived. A 4xx, a redirect and a size no icon has stand; a network error is asked again, later. */
    async function load(name, wait) {
        let bytes = null;
        try {
            const r = await fetcher(`${provider}${name}.a8`, { redirect: "error", credentials: "omit" });
            if (r.status >= 500) throw new Error(`HTTP ${r.status}`);
            if (r.ok && !(Number(r.headers?.get("content-length")) > ICON_BYTES)) bytes = new Uint8Array(await r.arrayBuffer());
        } catch {
            asked.set(name, { again: Date.now() + wait, wait });
            return false;
        }
        if (!bytes || bytes.length <= 12 || bytes.length > ICON_BYTES) return false;
        got.set(name, bytes);
        self.rev++;
        return true;
    }
    const self = {
        /* host_render.c's arguments for a document of this provider. */
        args: ["--icons", `/${dir}`],
        /* Grows with each icon that arrives: a tree built before then still shows its placeholder. */
        rev: 0,
        /* Every icon had so far, into an instance's (or a run's) files. */
        lend(files) { for (const [name, bytes] of got) files.set(`${dir}/${name}.a8`, bytes); },
        /* Fetches what `stdout` says the render lacked: null when nothing is asked for, else whether any arrived. */
        want(stdout) {
            if (!stdout.includes("@@ICON ")) return null;
            const jobs = [];
            for (const [, name] of stdout.matchAll(/^@@ICON \{"want":"([^"]*)"\}$/gm)) {
                const was = asked.get(name);
                if (got.has(name) || !ICON_NAME.test(name) || (was && Date.now() < was.again)) continue;
                const wait = was ? Math.min(was.wait * 2, RETRY_MAX_MS) : RETRY_MS;
                asked.set(name, { again: Infinity, wait });
                jobs.push(load(name, wait));
            }
            return jobs.length ? Promise.all(jobs).then((all) => all.some(Boolean)) : null;
        },
    };
    return self;
}

/** The icon store of the provider the document `text` names, or null when it names none.
 * `fetcher` is asked for `<provider><name>.a8`; a provider's first document chooses it. */
export function iconsOf(text, fetcher = (...a) => fetch(...a)) {
    if (!text.includes('"provider"')) return null;
    if (!named.has(text)) {
        let url;
        try { url = JSON.parse(text).icons?.provider; } catch { /* not a document: no icons */ }
        if (typeof url !== "string" || !ICON_PROVIDER.test(url)) url = null;
        if (url && !providers.has(url)) providers.set(url, iconStore(url, `icons/${providers.size}`, fetcher));
        if (named.size >= 64) named.clear();
        named.set(text, url ? providers.get(url) : null);
    }
    return named.get(text);
}

const WEEKDAY = { Sun: 0, Mon: 1, Tue: 2, Wed: 3, Thu: 4, Fri: 5, Sat: 6 };

/** panel_globals.c's g.time.* (lumilang-tools globals.json "time") at `date`, minute cadence: the browser's
 * own clock in `timeZone` (an IANA name, dn/config/time's `tz`), or in the browser's zone when that is
 * unset or unknown. Never seconds: a browser panel feeds them once a minute. @req UI-89 */
export function timeGlobals(date = new Date(), timeZone = "") {
    let p = null;
    if (timeZone) {
        try {
            p = Object.fromEntries(new Intl.DateTimeFormat("en-US", { timeZone, hourCycle: "h23", weekday: "short",
                year: "numeric", month: "numeric", day: "numeric", hour: "numeric", minute: "numeric" })
                .formatToParts(date).map(({ type, value }) => [type, value]));
        } catch { /* a zone this browser does not know: its own */ }
    }
    const [year, month, day, weekday, hour, minute] = p
        ? [+p.year, +p.month, +p.day, WEEKDAY[p.weekday], +p.hour, +p.minute]
        : [date.getFullYear(), date.getMonth() + 1, date.getDate(), date.getDay(), date.getHours(), date.getMinutes()];
    return { "g.time.year": year, "g.time.month": month, "g.time.day": day, "g.time.weekday": weekday,
        "g.time.hour": hour, "g.time.minute": minute, "g.time.valid": 1 };
}
