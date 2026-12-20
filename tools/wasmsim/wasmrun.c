/* Run one wasm32-wasip1 module under WAMR's classic interpreter.
 *
 * The WAMR mounted in every lab ($WAMR_HOST) is the firmware's cap_wasm build:
 * libc-builtin, no libc-wasi, so it cannot run a module linked against
 * wasi-libc. This answers the fifteen WASI imports such a module makes.
 *
 * Not a sandbox: a preopen opens the real filesystem with only ".." refused,
 * because the module is our own renderer reading our own fixtures. For
 * anything else use WAMR built with WASM_ENABLE_LIBC_WASI=1 and delete this. */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "wasm_export.h"

/* ------------------------------------------------------------ WASI errno */
#define W_ESUCCESS 0
#define W_EBADF    8
#define W_EINVAL   28
#define W_EIO      29
#define W_ENOENT   44
#define W_ENOTDIR  54
#define W_EPERM    63

#define PREOPEN_FD 3

static int  g_argc;
static char **g_argv;
static int  g_exit = 0;
static bool g_exited = false;

/* The one preopened directory: "/". A path the module opens arrives relative
 * to it, so the host path is that path with a slash in front. */
static const char *PREOPEN_NAME = "/";

static void *app(wasm_exec_env_t e, uint32_t off, uint32_t len)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(e);
    if (!wasm_runtime_validate_app_addr(inst, off, len)) return NULL;
    return wasm_runtime_addr_app_to_native(inst, off);
}

static void put32(void *p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* ------------------------------------------------------------ args, environ

   argv is the command line after "--". environ is filtered rather than
   passed whole: lumilang/engine/theme/lumilang_theme.c picks the theme out of four
   LUMILANG_* variables (that is how harness.py's theme_env() says which theme a
   render is of), and a render on this side has to be able to say the same
   thing. Nothing else in the module reads the environment. */

static bool wanted_env(const char *e)
{
    return strncmp(e, "LUMILANG_", sizeof "LUMILANG_" - 1) == 0;
}

static int env_count(void)
{
    extern char **environ;
    int n = 0;
    for (char **e = environ; *e; e++) if (wanted_env(*e)) n++;
    return n;
}

static int32_t wasi_args_sizes_get(wasm_exec_env_t e, uint32_t pn, uint32_t pb)
{
    void *n = app(e, pn, 4), *b = app(e, pb, 4);
    if (!n || !b) return W_EINVAL;
    uint32_t bytes = 0;
    for (int i = 0; i < g_argc; i++) bytes += (uint32_t) strlen(g_argv[i]) + 1;
    put32(n, (uint32_t) g_argc);
    put32(b, bytes);
    return W_ESUCCESS;
}

static int32_t strings_out(wasm_exec_env_t e, uint32_t pptrs, uint32_t pbuf,
                           char **v, int n)
{
    uint32_t bytes = 0;
    for (int i = 0; i < n; i++) bytes += (uint32_t) strlen(v[i]) + 1;
    uint8_t *ptrs = app(e, pptrs, (uint32_t) n * 4);
    uint8_t *buf = app(e, pbuf, bytes ? bytes : 1);
    if ((n && !ptrs) || (bytes && !buf)) return W_EINVAL;
    uint32_t off = pbuf;
    for (int i = 0; i < n; i++) {
        size_t l = strlen(v[i]) + 1;
        memcpy(buf, v[i], l);
        put32(ptrs + i * 4, off);
        buf += l;
        off += (uint32_t) l;
    }
    return W_ESUCCESS;
}

static int32_t wasi_args_get(wasm_exec_env_t e, uint32_t p, uint32_t b)
{
    return strings_out(e, p, b, g_argv, g_argc);
}

static int32_t wasi_environ_sizes_get(wasm_exec_env_t e, uint32_t pn, uint32_t pb)
{
    extern char **environ;
    void *n = app(e, pn, 4), *b = app(e, pb, 4);
    if (!n || !b) return W_EINVAL;
    uint32_t bytes = 0;
    for (char **v = environ; *v; v++) if (wanted_env(*v)) bytes += (uint32_t) strlen(*v) + 1;
    put32(n, (uint32_t) env_count());
    put32(b, bytes);
    return W_ESUCCESS;
}

static int32_t wasi_environ_get(wasm_exec_env_t e, uint32_t p, uint32_t b)
{
    extern char **environ;
    char *keep[64];
    int n = 0;
    for (char **v = environ; *v && n < 64; v++) if (wanted_env(*v)) keep[n++] = *v;
    return strings_out(e, p, b, keep, n);
}

/* ------------------------------------------------------------------ clock */

static int32_t wasi_clock_time_get(wasm_exec_env_t e, int32_t id, int64_t prec,
                                   uint32_t pt)
{
    void *t = app(e, pt, 8);
    if (!t) return W_EINVAL;
    struct timespec ts;
    clock_gettime(id == 0 ? CLOCK_REALTIME : CLOCK_MONOTONIC, &ts);
    int64_t ns = (int64_t) ts.tv_sec * 1000000000 + ts.tv_nsec;
    memcpy(t, &ns, 8);
    return W_ESUCCESS;
}

/* -------------------------------------------------------------------- fds */

static int32_t errno_to_wasi(int e)
{
    switch (e) {
    case 0:       return W_ESUCCESS;
    case ENOENT:  return W_ENOENT;
    case EBADF:   return W_EBADF;
    case EINVAL:  return W_EINVAL;
    case ENOTDIR: return W_ENOTDIR;
    case EACCES:  return W_EPERM;
    default:      return W_EIO;
    }
}

static int32_t wasi_fd_write(wasm_exec_env_t e, int32_t fd, uint32_t piov,
                             uint32_t niov, uint32_t pn)
{
    uint8_t *iov = app(e, piov, niov * 8);
    void *n = app(e, pn, 4);
    if (!iov || !n) return W_EINVAL;
    uint32_t total = 0;
    for (uint32_t i = 0; i < niov; i++) {
        uint32_t off = get32(iov + i * 8), len = get32(iov + i * 8 + 4);
        if (!len) continue;
        void *p = app(e, off, len);
        if (!p) return W_EINVAL;
        ssize_t w = write(fd, p, len);
        if (w < 0) return errno_to_wasi(errno);
        total += (uint32_t) w;
        if ((uint32_t) w < len) break;
    }
    put32(n, total);
    return W_ESUCCESS;
}

static int32_t wasi_fd_read(wasm_exec_env_t e, int32_t fd, uint32_t piov,
                            uint32_t niov, uint32_t pn)
{
    uint8_t *iov = app(e, piov, niov * 8);
    void *n = app(e, pn, 4);
    if (!iov || !n) return W_EINVAL;
    uint32_t total = 0;
    for (uint32_t i = 0; i < niov; i++) {
        uint32_t off = get32(iov + i * 8), len = get32(iov + i * 8 + 4);
        if (!len) continue;
        void *p = app(e, off, len);
        if (!p) return W_EINVAL;
        ssize_t r = read(fd, p, len);
        if (r < 0) return errno_to_wasi(errno);
        total += (uint32_t) r;
        if ((uint32_t) r < len) break;
    }
    put32(n, total);
    return W_ESUCCESS;
}

static int32_t wasi_fd_seek(wasm_exec_env_t e, int32_t fd, int64_t off,
                            int32_t whence, uint32_t pnew)
{
    void *p = app(e, pnew, 8);
    if (!p) return W_EINVAL;
    /* WASI: 0 SET, 1 CUR, 2 END. POSIX orders them SET CUR END too, but not
     * with the same numbers on every libc, so map rather than cast. */
    int w = whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END;
    off_t r = lseek(fd, (off_t) off, w);
    if (r < 0) return errno_to_wasi(errno);
    int64_t v = (int64_t) r;
    memcpy(p, &v, 8);
    return W_ESUCCESS;
}

static int32_t wasi_fd_close(wasm_exec_env_t e, int32_t fd)
{
    if (fd <= PREOPEN_FD) return W_ESUCCESS;
    return close(fd) < 0 ? errno_to_wasi(errno) : W_ESUCCESS;
}

/* fdstat is 24 bytes: filetype u8, pad, flags u16, pad(4), two u64 rights.
 * wasi-libc reads the filetype to decide whether a descriptor can seek, so a
 * regular file has to say so or fseek/ftell - which is how host_render.c's
 * slurp() measures a document - silently does nothing. */
static int32_t wasi_fd_fdstat_get(wasm_exec_env_t e, int32_t fd, uint32_t p)
{
    uint8_t *s = app(e, p, 24);
    if (!s) return W_EINVAL;
    memset(s, 0, 24);
    struct stat st;
    uint8_t type = 4;                       /* regular file */
    if (fd == PREOPEN_FD) {
        type = 3;                           /* directory */
    } else if (fstat(fd, &st) == 0) {
        if (S_ISDIR(st.st_mode)) type = 3;
        else if (S_ISCHR(st.st_mode)) type = 2;
        else if (S_ISFIFO(st.st_mode)) type = 6;
    }
    s[0] = type;
    memset(s + 8, 0xff, 16);                /* every right */
    return W_ESUCCESS;
}

static int32_t wasi_fd_fdstat_set_flags(wasm_exec_env_t e, int32_t fd, int32_t f)
{
    return W_ESUCCESS;
}

/* prestat is tag u8 + pad(3) + u32 name length. Exactly one is answered; any
 * other fd ends the walk, which is how wasi-libc learns there is one. */
static int32_t wasi_fd_prestat_get(wasm_exec_env_t e, int32_t fd, uint32_t p)
{
    if (fd != PREOPEN_FD) return W_EBADF;
    uint8_t *s = app(e, p, 8);
    if (!s) return W_EINVAL;
    memset(s, 0, 8);
    s[0] = 0;                               /* preopentype: dir */
    put32(s + 4, (uint32_t) strlen(PREOPEN_NAME));
    return W_ESUCCESS;
}

static int32_t wasi_fd_prestat_dir_name(wasm_exec_env_t e, int32_t fd,
                                        uint32_t p, uint32_t len)
{
    if (fd != PREOPEN_FD) return W_EBADF;
    size_t l = strlen(PREOPEN_NAME);
    if (len < l) return W_EINVAL;
    void *d = app(e, p, len);
    if (!d) return W_EINVAL;
    memcpy(d, PREOPEN_NAME, l);
    return W_ESUCCESS;
}

static int32_t wasi_path_open(wasm_exec_env_t e, int32_t dirfd, int32_t flags,
                              uint32_t ppath, uint32_t plen, int32_t oflags,
                              int64_t rights, int64_t inheriting,
                              int32_t fdflags, uint32_t pfd)
{
    if (dirfd != PREOPEN_FD) return W_EBADF;
    char *path = app(e, ppath, plen);
    void *out = app(e, pfd, 4);
    if (!path || !out) return W_EINVAL;
    char buf[4096];
    if (plen + 2 > sizeof(buf)) return W_EINVAL;
    snprintf(buf, sizeof(buf), "/%.*s", (int) plen, path);
    if (strstr(buf, "/../") || !strcmp(buf + strlen(buf) - 3, "/..")) return W_EPERM;
    /* WASI oflags: 1 CREAT, 2 DIRECTORY, 4 EXCL, 8 TRUNC. The write side is
     * carried in `rights`: RIGHT_FD_WRITE is bit 6. */
    int of = 0;
    bool w = (rights & (1LL << 6)) != 0, r = (rights & (1LL << 1)) != 0;
    of = w ? (r ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (oflags & 1) of |= O_CREAT;
    if (oflags & 4) of |= O_EXCL;
    if (oflags & 8) of |= O_TRUNC;
    if (oflags & 2) of = O_RDONLY | O_DIRECTORY;
    int fd = open(buf, of, 0644);
    if (fd < 0) return errno_to_wasi(errno);
    put32(out, (uint32_t) fd);
    return W_ESUCCESS;
}

static void wasi_proc_exit(wasm_exec_env_t e, int32_t code)
{
    g_exit = code;
    g_exited = true;
    wasm_runtime_set_exception(wasm_runtime_get_module_inst(e), "wasi proc exit");
}

#define N(name, fn, sig) { #name, (void *) fn, sig, NULL }
static NativeSymbol WASI[] = {
    N(args_get,             wasi_args_get,            "(ii)i"),
    N(args_sizes_get,       wasi_args_sizes_get,      "(ii)i"),
    N(environ_get,          wasi_environ_get,         "(ii)i"),
    N(environ_sizes_get,    wasi_environ_sizes_get,   "(ii)i"),
    N(clock_time_get,       wasi_clock_time_get,      "(iIi)i"),
    N(fd_close,             wasi_fd_close,            "(i)i"),
    N(fd_fdstat_get,        wasi_fd_fdstat_get,       "(ii)i"),
    N(fd_fdstat_set_flags,  wasi_fd_fdstat_set_flags, "(ii)i"),
    N(fd_prestat_get,       wasi_fd_prestat_get,      "(ii)i"),
    N(fd_prestat_dir_name,  wasi_fd_prestat_dir_name, "(iii)i"),
    N(fd_read,              wasi_fd_read,             "(iiii)i"),
    N(fd_seek,              wasi_fd_seek,             "(iIii)i"),
    N(fd_write,             wasi_fd_write,            "(iiii)i"),
    N(path_open,            wasi_path_open,           "(iiiiiIIii)i"),
    N(proc_exit,            wasi_proc_exit,           "(i)"),
};

/* --------------------------------------------------------------------- */

/* The index of the module in argv: the options end at "--" or the first word that is none of them. */
static int parse_options(int argc, char **argv, uint32_t *stack_kb, uint32_t *heap_kb)
{
    int argument = 1;
    for (; argument < argc; argument++) {
        bool has_value = argument + 1 < argc;
        if (!strcmp(argv[argument], "--stack-kb") && has_value) *stack_kb = (uint32_t) atoi(argv[++argument]);
        else if (!strcmp(argv[argument], "--heap-kb") && has_value) *heap_kb = (uint32_t) atoi(argv[++argument]);
        else if (!strcmp(argv[argument], "--dir") && has_value) argument++;   /* accepted, ignored: one preopen is "/" */
        else if (!strcmp(argv[argument], "--")) { argument++; break; }
        else break;
    }
    return argument;
}

/* The file's bytes, malloc'd, or NULL with the reason already printed. */
static uint8_t *read_module(const char *path, long *length)
{
    FILE *file = fopen(path, "rb");
    if (!file) { perror(path); return NULL; }
    fseek(file, 0, SEEK_END);
    *length = ftell(file);
    rewind(file);
    uint8_t *bytes = malloc((size_t) *length);
    if (!bytes || fread(bytes, 1, (size_t) *length, file) != (size_t) *length) {
        fprintf(stderr, "cannot read %s\n", path);
        fclose(file);
        return NULL;
    }
    fclose(file);
    return bytes;
}

static bool start_runtime(void)
{
    RuntimeInitArgs init;
    memset(&init, 0, sizeof(init));
    init.mem_alloc_type = Alloc_With_Allocator;
    init.mem_alloc_option.allocator.malloc_func = (void *) malloc;
    init.mem_alloc_option.allocator.realloc_func = (void *) realloc;
    init.mem_alloc_option.allocator.free_func = (void *) free;
    init.native_module_name = "wasi_snapshot_preview1";
    init.native_symbols = WASI;
    init.n_native_symbols = sizeof(WASI) / sizeof(WASI[0]);
    if (wasm_runtime_full_init(&init)) return true;
    fprintf(stderr, "wamr: runtime init failed\n");
    return false;
}

/* The module's exit code: 2 when it cannot be started, 70 on a trap. */
static int run_module(uint8_t *bytes, long length, uint32_t stack_kb, uint32_t heap_kb)
{
    char err[256] = {0};
    wasm_module_t module = wasm_runtime_load(bytes, (uint32_t) length, err, sizeof(err));
    if (!module) { fprintf(stderr, "wamr: load: %s\n", err); return 2; }
    wasm_module_inst_t inst = wasm_runtime_instantiate(
        module, stack_kb * 1024, heap_kb * 1024, err, sizeof(err));
    if (!inst) { fprintf(stderr, "wamr: instantiate: %s\n", err); return 2; }

    wasm_exec_env_t env = wasm_runtime_create_exec_env(inst, stack_kb * 1024);
    wasm_function_inst_t start = wasm_runtime_lookup_function(inst, "_start");
    if (!start) { fprintf(stderr, "wamr: no _start export\n"); return 2; }

    bool ok = wasm_runtime_call_wasm(env, start, 0, NULL);
    if (!ok && !g_exited) {
        fprintf(stderr, "wamr: trap: %s\n", wasm_runtime_get_exception(inst));
        g_exit = 70;
    }
    fflush(stdout);
    wasm_runtime_destroy_exec_env(env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
    wasm_runtime_destroy();
    return g_exit;
}

int main(int argc, char **argv)
{
    uint32_t stack_kb = 512, heap_kb = 0;
    int module_index = parse_options(argc, argv, &stack_kb, &heap_kb);
    if (module_index >= argc) {
        fprintf(stderr, "usage: wasmrun [--stack-kb N] [--] MODULE.wasm [args...]\n");
        return 2;
    }
    g_argc = argc - module_index;
    g_argv = argv + module_index;

    long length = 0;
    uint8_t *bytes = read_module(argv[module_index], &length);
    if (!bytes || !start_runtime()) return 2;
    return run_module(bytes, length, stack_kb, heap_kb);
}
