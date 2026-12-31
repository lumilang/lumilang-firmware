/* @req PLG-44 — see include/pluginfs_esp_digest.h.
 *
 * This pinned IDF's psa_hash_operation_t does not fit
 * PLUGINFS_DIGEST_STATE_LEN (128 bytes, pluginfs.h) - confirmed by a real
 * esp32c3 _Static_assert failure before this indirection existed; see
 * PLG-44. The state buffer below
 * stores only the heap pointer digest_init() allocates.
 */
#include "pluginfs_esp_digest.h"

#include <stdlib.h>
#include <string.h>

#include "psa/crypto.h"

static psa_hash_operation_t *state_op(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]) {
    psa_hash_operation_t *op;
    memcpy(&op, state, sizeof(op));
    return op;
}

static void digest_init(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]) {
    psa_hash_operation_t *op = calloc(1, sizeof(*op));
    if (op == NULL) {
        memset(state, 0, PLUGINFS_DIGEST_STATE_LEN);
        return;
    }
    *op = psa_hash_operation_init();
    psa_hash_setup(op, PSA_ALG_SHA_256);
    memcpy(state, &op, sizeof(op));
}

static void digest_update(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], const void *data, size_t len) {
    psa_hash_operation_t *op = state_op(state);
    if (op != NULL) {
        psa_hash_update(op, (const uint8_t *) data, len);
    }
}

/* Shared by digest_final()/digest_abort() - both release the calloc'd
 * operation whether or not a digest was ever produced from it, and zero
 * state afterward so a freed pointer never sits there for a later reader to
 * dereference. Tolerates op == NULL (the digest_init() out-of-memory case). */
static void release_op(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]) {
    psa_hash_operation_t *op = state_op(state);
    if (op != NULL) {
        psa_hash_abort(op);
        free(op);
    }
    memset(state, 0, PLUGINFS_DIGEST_STATE_LEN);
}

static bool digest_final(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], uint8_t out[PLUGINFS_SHA256_LEN]) {
    /* PSA carries a failed setup or update in the operation itself: finishing it then fails too. */
    psa_hash_operation_t *op = state_op(state);
    size_t out_len = 0;
    bool finished = op != NULL && psa_hash_finish(op, out, PLUGINFS_SHA256_LEN, &out_len) == PSA_SUCCESS;
    release_op(state);
    return finished;
}

static void digest_abort(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]) {
    release_op(state);
}

static const pluginfs_digest_ops_t k_ops = {
    .init = digest_init, .update = digest_update, .final = digest_final, .abort = digest_abort,
};

const pluginfs_digest_ops_t *pluginfs_esp_psa_digest_ops(void) { return &k_ops; }
