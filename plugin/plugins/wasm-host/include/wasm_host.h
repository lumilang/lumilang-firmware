#pragma once
/*
 * The module host: a plugin whose module is an argument rather than a symbol.
 *
 * calculator-wasm is a shim around five exports with one blob wired into it.
 * Everything in that shim except the blob is the same for any module, so this
 * plugin is that shim with the blob pulled out into a byte provider: it opens
 * whatever bytes it has been given, and it has been given the module the image
 * carries until somebody says otherwise.
 *
 * That "somebody" does not exist yet, and the host is complete without it -
 * the module it carries is the calculator, built from the same source and the
 * same link line calculator-wasm uses, so the host is exercised on every boot
 * against a module whose behaviour is already pinned by twenty checks.
 *
 * What this host lets a module reach is two host functions and nothing else,
 * and that is deliberately not a knob. plugin/plugc.py classes the `wasm`
 * capability as reach `none` on the strength of it ("a wasm plugin is
 * untrusted only if its host plugin asks for something that is"), and reach is
 * derived at compose time from manifests in the tree - so a richer import
 * table here would silently make that classification wrong for bytes nobody
 * composed. The import table below is the security boundary; plugin.json is
 * where it is declared; neither grows because a module wanted more.
 */
/* @req PLG-12 */
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* Run `bytes` instead of the module this image carries; NULL puts that module
 * back.
 *
 * The host takes them at its next view(), not here: it closes whatever is
 * open, adopts the new bytes and clears the "it would not open" latch, all on
 * the task that renders. Doing the swap there rather than in this call is what
 * keeps a caller on another task from freeing an instance the renderer is in
 * the middle of, and it means a module that failed once is retried the moment
 * different bytes arrive, which is exactly when retrying is worth it.
 *
 * Nothing is copied and nothing is owned. cap_wasm_open() does not keep the
 * image (LoadArgs.wasm_binary_freeable), but this host re-opens the same
 * buffer after every stop(), so the caller's bytes have to outlive the
 * override. Whether they load is answered by the @@MODHOST line and the log at
 * the next view, because that is when it is actually asked.
 */
esp_err_t wasm_host_module(const uint8_t *bytes, size_t len);
