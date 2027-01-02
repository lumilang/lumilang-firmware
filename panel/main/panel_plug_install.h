#pragma once
/*
 * @req PLG-107
 *
 * Install a store app: fetch its one file over HTTPS, check the store's byte
 * count and sha256, and write it to PluginFS under the writer lock and the
 * begin admission the broker push uses. Portable logic behind injected ports,
 * so a host `cc` drives it against a mock block device (test_plug_install.py);
 * the board's ports are at the end of panel_plug_install.c.
 *
 * No broker, no approval step: the trust is the kind policy below plus the
 * sha256, which gives integrity and not authenticity.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "pluginfs.h"

/* Internal RAM a fetch needs beside python heap and LVGL; derivation in requirements/PLG-107.md. */
#define PLUG_INSTALL_FLOOR_BYTES 32768u

typedef struct {
    const char *id;
    const char *kind;
    const char *url;
    const char *version;       /* NULL or empty: "1", as a push without one */
    const char *caps;          /* comma-separated capability names, or NULL */
    uint8_t     sha256[32];
    uint32_t    bytes;
    bool        local;         /* an upload on the LAN (PLG-186): kinds document and python, no url, no sha256 to match */
} plug_install_request_t;

typedef bool (*plug_install_sink_t)(const void *data, size_t size, void *sink_context);

typedef struct {
    pluginfs_t *fs;
    void       *context;
    const char *announced;     /* the panel's announced capabilities, as ctrl_caps() lists them */
    void     (*lock)(void *context);
    void     (*unlock)(void *context);
    /* Called under the lock with the session open (true) and when it closes (false): a push must not touch it meanwhile. */
    void     (*hold)(void *context, bool held);
    uint32_t (*free_internal)(void *context);
    /* 0 on success; the sink may stop the transfer by returning false, which is not a failure of the fetch. */
    int      (*fetch)(void *context, const char *url, plug_install_sink_t sink, void *sink_context);
} plug_install_ports_t;

/* The capability the one allowed kind needs on a panel; an image that does not announce it lists no store app. */
#define PLUG_INSTALL_KIND_CAP "python"

/* Whether an app of `kind` may install from the store; the one place that says which. `sig_ok` is
 * whether a verified signature covers the row: signature checking is a later change, callers pass false. */
bool plug_install_kind_ok(const char *kind, bool sig_ok);
/* The kinds a local upload may store: a document, and a Python app. @req PLG-186 */
bool plug_install_local_kind_ok(const char *kind);

/* The plugin id rule (A-Z a-z 0-9 . _ - within PluginFS's id length). */
bool plug_install_id_ok(const char *id);

/* Whether `name` is in `announced` (ctrl_caps()'s quoted list); shared with the broker push's begin header. One with a
 * version, `python-1.1`, is there when the panel's has the same major and no lower minor. @req PLG-209 */
bool plug_install_cap_announced(const char *announced, const char *name);
/* What ends the refusal of a name that is not: of a version, what to do about it. @req PLG-209 */
static inline const char *plug_install_missing_hint(const char *missing) { return strchr(missing, '.') ? ": update the panel" : ""; }

/* Runs one install. True when the app is in PluginFS; otherwise false with the
 * sentence in `reason`, and no entry for the id is left behind. */
bool plug_install_run(const plug_install_ports_t *ports, const plug_install_request_t *request,
                      char *reason, size_t reason_size);

/* The install in flight (id and bytes written of those declared), for the plugins capability's progress; false when none. */
bool panel_plug_install_progress(char *id, size_t id_size, uint32_t *written, uint32_t *total);

/* Board only: mount plugin storage and hand the install call to the `plugins` capability, when the image has both. */
void panel_plug_install_start(void);
