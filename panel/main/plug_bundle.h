/* What tells a bundle from other bytes, and the one-file form of a stored Python app made from one (PLG-126): its document with its
 * script joined in, the bytes plugc.py's python_app_bytes() writes. No panel image joins (PLG-130); the Android app's store still does. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lumibundle.h"

#include <string.h>

/* Whether this image opens bundles: CONFIG_PANEL_PLUG_BUNDLE through panel/main/CMakeLists.txt, on in a host build. */
#ifndef PLUG_BUNDLE_OPENS
#define PLUG_BUNDLE_OPENS 1
#endif
#define PLUG_BUNDLE_OFF "this image opens no bundles (PANEL_PLUG_BUNDLE is off)"

/* FMT-14's psram class: the largest entry a panel decodes, and the most the joined app may grow to. */
#define PLUG_BUNDLE_JOINED_MAX (512u * 1024u)

/* True when `bytes` start as a bundle does; anything else is lent as it is stored. */
static inline bool plug_bundle_is(const void *bytes, size_t length)
{
    return bytes != NULL && length >= 4 && !memcmp(bytes, LUMIBUNDLE_MAGIC, 4);
}

/* The bundle's one document with its one script as the last member `script`, NUL-terminated, in a block from
 * `allocate` the caller frees with free(); NULL with the refusal in `why`. @req PLG-126 @req SEC-21 */
char *plug_bundle_join(const uint8_t *bytes, size_t length, const lumibundle_ops_t *operations, void *(*allocate)(size_t),
                       size_t *joined, char *why, size_t why_size);
