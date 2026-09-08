#pragma once
/* A host-memory stand-in for pluginfs_backend_t, mirroring the role
 * plugin/host/board/host_board.c plays for board.h - the fake behind
 * pluginfs.h's own hardware seam. Real esp_partition_* wiring is future
 * work (see pluginfs.h's file header); this mock is deliberately just
 * realistic enough to exercise pluginfs.c's own logic:
 *
 *   - a block must be erase()'d before write() will touch it (matches NOR
 *     flash's own erase-before-write rule; catches a real class of bug -
 *     see valid_string_field... no, see pluginfs.c's own erase-then-write
 *     ordering - if this file didn't enforce it, a bug that skipped an
 *     erase would go unnoticed on host tests and only surface on real
 *     flash);
 *   - erase() sets the affected bytes to 0xFF, the real NOR erased state;
 *   - a "dead device" fault: after `fail_after` erase()/write() calls
 *     (counting both in one sequence, 1-indexed), that call and every one
 *     after it fails and touches no bytes - simulating a power loss that
 *     kills every subsequent flash operation, not just one. This is what
 *     panel/test/test_pluginfs.c's torn-write sweep uses: run a sequence
 *     under fail_after = 1, 2, 3, ... and check the post-mount invariant at
 *     each point.
 */
#include <stddef.h>
#include <stdint.h>

#include "pluginfs.h"

typedef struct {
    uint8_t *storage;    /* total_blocks * PLUGINFS_BLOCK_SIZE bytes */
    bool    *erased;     /* per-block: has this block been erase()'d since the last write that would invalidate it? */
    uint32_t total_blocks;

    uint32_t op_count;    /* erase()+write() calls so far, 1-indexed as they happen */
    int32_t  fail_after;  /* <=0: never fail. N: the Nth call onward fails and touches nothing */

    uint32_t table_header_writes; /* write() calls at offset 0 into a table page - one per table_commit() */

    pluginfs_backend_t backend; /* populated by pluginfs_mock_backend(); a stable home for it, since pluginfs_t only ever stores a *pointer* to the backend it was mounted with - a caller-local copy that goes out of scope while the mounted pluginfs_t is still in use is a dangling pointer */
} pluginfs_mock_t;

/* Allocates storage, no erase performed - matches an unformatted device.
 * Call pluginfs_mock_reset() (or erase everything by hand) before use if a
 * test wants a clean/erased starting state instead. */
void pluginfs_mock_init(pluginfs_mock_t *m, uint32_t total_blocks);
void pluginfs_mock_free(pluginfs_mock_t *m);

/* Bulk-erases the whole device and clears every counter/fault setting -
 * cheaper than re-init for a test that wants a fresh device many times. */
void pluginfs_mock_reset(pluginfs_mock_t *m);

/* Fills in m->backend (bound to this mock) and returns it by value too, for
 * a call site that only needs it for one immediate, same-scope call. A
 * caller that stores a pluginfs_t and keeps using it after this function
 * returns must address `m->backend`, not a local copy of the return value -
 * pluginfs_mount() only ever stores the pointer it was given. */
pluginfs_backend_t pluginfs_mock_backend(pluginfs_mock_t *m);

/* The digest_ops this test suite hashes with: a small, deterministic,
 * non-cryptographic rolling hash - proves pluginfs.c's own logic without a
 * crypto dependency. Not SHA-256; a real caller wires mbedtls in instead,
 * which the pluginfs_digest_ops_t shape (init/update/final over an opaque
 * state buffer) was chosen to support directly. */
extern const pluginfs_digest_ops_t pluginfs_mock_digest;
