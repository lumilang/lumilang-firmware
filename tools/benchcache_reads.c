/* The files a build or a measured run opens, for tools/benchcache.py's keys: an LD_PRELOAD library that appends one line per
 * open or lookup to the file BENCH_CACHE_TRACE names ("R path" read, "W path" written, "A path" a read or lookup that found
 * nothing, "E path" a lookup that found a file, "D path" a file removed or renamed away, "M path" a directory made, "X path" a program
 * run) and keeps
 * itself in the environment of every program it starts. Built and loaded by benchcache.py. @req MEA-21 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static const char *const CARRIED[] = { "LD_PRELOAD", "BENCH_CACHE_TRACE" };
enum { CARRIED_COUNT = sizeof CARRIED / sizeof *CARRIED };

/* raw syscalls only below: a libc call here could open a file and recurse into the hooks */
static void note(char kind, int directory, const char *path)
{
    const char *trace = getenv("BENCH_CACHE_TRACE");
    if (!trace || !path || !*path)
        return;
    char line[PATH_MAX * 2 + 4];
    size_t length = 0;
    line[length++] = kind;
    line[length++] = ' ';
    if (path[0] != '/') {
        char link[64];
        if (directory == AT_FDCWD) {
            if (syscall(SYS_getcwd, line + length, PATH_MAX) <= 0)
                return;
        } else {
            snprintf(link, sizeof link, "/proc/self/fd/%d", directory);
            long size = syscall(SYS_readlinkat, AT_FDCWD, link, line + length, PATH_MAX - 1);
            if (size <= 0)
                return;
            line[length + size] = 0;
        }
        length += strlen(line + length);
        line[length++] = '/';
    }
    size_t rest = strlen(path);
    if (length + rest + 2 > sizeof line)
        return;
    memcpy(line + length, path, rest);
    length += rest;
    line[length++] = '\n';
    int file = (int)syscall(SYS_openat, AT_FDCWD, trace, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (file < 0)
        return;
    syscall(SYS_write, file, line, length);
    syscall(SYS_close, file);
}

static void note_open(int directory, const char *path, int flags, int result, int error)
{
    if (flags & O_DIRECTORY)
        return;
    int writes = (flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC));
    if (result >= 0)
        note(writes ? 'W' : 'R', directory, path);
    else if (error == ENOENT && !writes)
        note('A', directory, path);
}

static int mode_of(int flags, va_list arguments)
{
    return (flags & (O_CREAT | O_TMPFILE)) ? va_arg(arguments, int) : 0;
}

/* The next definition of hook NAME: libc's own. */
#define REAL(name, parameters)                                                              \
    static int (*real) parameters;                                                          \
    if (!real)                                                                              \
        real = (int (*) parameters)dlsym(RTLD_NEXT, #name)

/* The open's result, noted, with the errno it set. */
static int opened(int directory, const char *path, int flags, int result)
{
    int error = errno;
    note_open(directory, path, flags, result, error);
    errno = error;
    return result;
}

#define OPENER(name, parameters, arguments, directory)                                      \
    int name parameters                                                                     \
    {                                                                                       \
        REAL(name, parameters);                                                             \
        va_list rest;                                                                       \
        va_start(rest, flags);                                                              \
        int mode = mode_of(flags, rest);                                                    \
        va_end(rest);                                                                       \
        return opened(directory, path, flags, real arguments);                              \
    }
/* _FORTIFY_SOURCE's checked opens take no mode. */
#define CHECKED_OPENER(name, parameters, arguments, directory)                              \
    int name parameters                                                                     \
    {                                                                                       \
        REAL(name, parameters);                                                             \
        return opened(directory, path, flags, real arguments);                              \
    }
#define FILE_OPEN(name)                                                                     \
    FILE *name(const char *path, const char *mode)                                          \
    {                                                                                       \
        static FILE *(*real)(const char *, const char *);                                   \
        if (!real)                                                                          \
            real = (FILE * (*)(const char *, const char *)) dlsym(RTLD_NEXT, #name);        \
        FILE *result = real(path, mode);                                                    \
        int error = errno;                                                                  \
        int writes = strpbrk(mode, "wa+") != NULL;                                          \
        note_open(AT_FDCWD, path, writes ? O_WRONLY : O_RDONLY, result ? 0 : -1, error);    \
        errno = error;                                                                      \
        return result;                                                                      \
    }

/* A directory found is no input (its files are, when opened); MODE 0: the call does not say what it found. */
static void note_lookup(int directory, const char *path, int result, int error, unsigned int mode)
{
    if (result == 0 && !S_ISDIR(mode))
        note('E', directory, path);
    else if (result != 0 && error == ENOENT)
        note('A', directory, path);
}

#define LOOKUP(name, parameters, arguments, directory, path, mode)                          \
    int name parameters                                                                     \
    {                                                                                       \
        REAL(name, parameters);                                                             \
        int result = real arguments;                                                        \
        int error = errno;                                                                  \
        note_lookup(directory, path, result, error, result == 0 ? (unsigned int)(mode) : 0u); \
        errno = error;                                                                      \
        return result;                                                                      \
    }

LOOKUP(stat, (const char *path, struct stat *buffer), (path, buffer), AT_FDCWD, path, buffer->st_mode)
LOOKUP(stat64, (const char *path, struct stat64 *buffer), (path, buffer), AT_FDCWD, path, buffer->st_mode)
LOOKUP(lstat, (const char *path, struct stat *buffer), (path, buffer), AT_FDCWD, path, buffer->st_mode)
LOOKUP(lstat64, (const char *path, struct stat64 *buffer), (path, buffer), AT_FDCWD, path, buffer->st_mode)
LOOKUP(fstatat, (int directory, const char *path, struct stat *buffer, int flags), (directory, path, buffer, flags), directory, path,
       buffer->st_mode)
LOOKUP(fstatat64, (int directory, const char *path, struct stat64 *buffer, int flags), (directory, path, buffer, flags), directory,
       path, buffer->st_mode)
LOOKUP(statx, (int directory, const char *path, int flags, unsigned int mask, struct statx *buffer),
       (directory, path, flags, mask, buffer), directory, path, buffer->stx_mode)
LOOKUP(access, (const char *path, int mode), (path, mode), AT_FDCWD, path, 0)
LOOKUP(faccessat, (int directory, const char *path, int mode, int flags), (directory, path, mode, flags), directory, path, 0)

#define REMOVE(name, parameters, arguments, directory, path)                                \
    int name parameters                                                                     \
    {                                                                                       \
        REAL(name, parameters);                                                             \
        note('D', directory, path);                                                         \
        return real arguments;                                                              \
    }

REMOVE(unlink, (const char *path), (path), AT_FDCWD, path)
REMOVE(unlinkat, (int directory, const char *path, int flags), (directory, path, flags), directory, path)
REMOVE(rmdir, (const char *path), (path), AT_FDCWD, path)

/* Whatever a run finds or misses inside a directory it made is its own output. */
int mkdir(const char *path, mode_t mode)   // namecheck: ok libc's own symbol, interposed
{
    static int (*real)(const char *, mode_t);
    if (!real)
        real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "mkdir");
    int result = real(path, mode);
    int error = errno;
    if (result == 0)
        note('M', AT_FDCWD, path);
    errno = error;
    return result;
}

int mkdirat(int directory, const char *path, mode_t mode)   // namecheck: ok libc's own symbol, interposed
{
    static int (*real)(int, const char *, mode_t);
    if (!real)
        real = (int (*)(int, const char *, mode_t))dlsym(RTLD_NEXT, "mkdirat");
    int result = real(directory, path, mode);
    int error = errno;
    if (result == 0)
        note('M', directory, path);
    errno = error;
    return result;
}

/* A rename makes its target the way a write does: an output. */
int renameat2(int from_directory, const char *from, int to_directory, const char *to, unsigned int flags)   // namecheck: ok libc's own symbol, interposed
{
    static int (*real)(int, const char *, int, const char *, unsigned int);
    if (!real)
        real = (int (*)(int, const char *, int, const char *, unsigned int))dlsym(RTLD_NEXT, "renameat2");
    note('D', from_directory, from);
    note('W', to_directory, to);
    return real(from_directory, from, to_directory, to, flags);
}

int renameat(int from_directory, const char *from, int to_directory, const char *to)   // namecheck: ok libc's own symbol, interposed
{
    static int (*real)(int, const char *, int, const char *);
    if (!real)
        real = (int (*)(int, const char *, int, const char *))dlsym(RTLD_NEXT, "renameat");
    note('D', from_directory, from);
    note('W', to_directory, to);
    return real(from_directory, from, to_directory, to);
}

int rename(const char *from, const char *to)   // namecheck: ok libc's own symbol, interposed
{
    static int (*real)(const char *, const char *);
    if (!real)
        real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    note('D', AT_FDCWD, from);
    note('W', AT_FDCWD, to);
    return real(from, to);
}

OPENER(open, (const char *path, int flags, ...), (path, flags, mode), AT_FDCWD)
OPENER(open64, (const char *path, int flags, ...), (path, flags, mode), AT_FDCWD)
OPENER(openat, (int directory, const char *path, int flags, ...), (directory, path, flags, mode), directory)
OPENER(openat64, (int directory, const char *path, int flags, ...), (directory, path, flags, mode), directory)
CHECKED_OPENER(__open_2, (const char *path, int flags), (path, flags), AT_FDCWD)
CHECKED_OPENER(__open64_2, (const char *path, int flags), (path, flags), AT_FDCWD)
CHECKED_OPENER(__openat_2, (int directory, const char *path, int flags), (directory, path, flags), directory)
CHECKED_OPENER(__openat64_2, (int directory, const char *path, int flags), (directory, path, flags), directory)
FILE_OPEN(fopen)
FILE_OPEN(fopen64)

/* An environment that still carries the trace: a program that hands its child a clean one would otherwise go unseen. */
static char **carried(char *const environment[])
{
    size_t count = 0;
    while (environment && environment[count])
        count++;
    char **out = malloc((count + CARRIED_COUNT + 1) * sizeof *out);
    if (!out)
        return (char **)environment;
    size_t kept = 0;
    for (size_t index = 0; index < count; index++) {
        int replaced = 0;
        for (int name = 0; name < CARRIED_COUNT; name++) {
            size_t size = strlen(CARRIED[name]);
            replaced |= !strncmp(environment[index], CARRIED[name], size) && environment[index][size] == '=';
        }
        if (!replaced)
            out[kept++] = environment[index];
    }
    for (int name = 0; name < CARRIED_COUNT; name++) {
        const char *value = getenv(CARRIED[name]);
        if (!value)
            continue;
        char *pair = malloc(strlen(CARRIED[name]) + strlen(value) + 2);
        if (!pair)
            continue;
        sprintf(pair, "%s=%s", CARRIED[name], value);
        out[kept++] = pair;
    }
    out[kept] = NULL;
    return out;
}

/* A search along PATH tries every directory: the programs it did not find there count as looked for. */
static void note_program(const char *path)
{
    if (syscall(SYS_faccessat, AT_FDCWD, path, X_OK, 0) == 0)
        note('X', AT_FDCWD, path);
    else if (errno == ENOENT)
        note('A', AT_FDCWD, path);
}

int execve(const char *path, char *const arguments[], char *const environment[])   // namecheck: ok libc's own symbol, interposed
{
    static int (*real)(const char *, char *const[], char *const[]);
    if (!real)
        real = (int (*)(const char *, char *const[], char *const[]))dlsym(RTLD_NEXT, "execve");
    note_program(path);
    return real(path, arguments, carried(environment));
}

int execvpe(const char *file, char *const arguments[], char *const environment[])   // namecheck: ok libc's own symbol, interposed
{
    static int (*real)(const char *, char *const[], char *const[]);
    if (!real)
        real = (int (*)(const char *, char *const[], char *const[]))dlsym(RTLD_NEXT, "execvpe");
    return real(file, arguments, carried(environment));
}

typedef int spawner_t(pid_t *, const char *, const posix_spawn_file_actions_t *, const posix_spawnattr_t *, char *const[], char *const[]);

int posix_spawn(pid_t *process, const char *path, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attributes,   // namecheck: ok libc's own symbol, interposed
                char *const arguments[], char *const environment[])
{
    static spawner_t *real;
    if (!real)
        real = (spawner_t *)dlsym(RTLD_NEXT, "posix_spawn");
    note_program(path);
    return real(process, path, actions, attributes, arguments, carried(environment));
}

int posix_spawnp(pid_t *process, const char *file, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attributes,   // namecheck: ok libc's own symbol, interposed
                 char *const arguments[], char *const environment[])
{
    static spawner_t *real;
    if (!real)
        real = (spawner_t *)dlsym(RTLD_NEXT, "posix_spawnp");
    return real(process, file, actions, attributes, arguments, carried(environment));
}
