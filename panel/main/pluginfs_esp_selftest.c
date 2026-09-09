/* @req PLG-44 — see pluginfs_esp_selftest.h. */
#include "pluginfs_esp_selftest.h"

#if defined(ESP_PLATFORM) && defined(PLUGINFS_ESP_SELFTEST)

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "psa/crypto.h"

#include "pluginfs.h"
#include "pluginfs_esp.h"
#include "pluginfs_esp_digest.h"

static const char *TAG = "pfs_selftest";

#define NVS_NS  "pfs_selftest"
#define NVS_KEY "phase"

static void sha256_whole(const void *data, size_t len, uint8_t out[PLUGINFS_SHA256_LEN]) {
    size_t out_len = 0;
    psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *) data, len, out, PLUGINFS_SHA256_LEN, &out_len);
}

static uint8_t nvs_get_phase(void) {
    nvs_handle_t h;
    uint8_t phase = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY, &phase);
        nvs_close(h);
    }
    return phase;
}

static void nvs_set_phase(uint8_t phase) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY, phase);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* Phase 0a: format + mount a fresh partition. */
static bool phase0_format_and_mount(const pluginfs_backend_t *dev, uint32_t total_blocks, pluginfs_t *fs) {
    if (pluginfs_format(dev, total_blocks) != PLUGINFS_OK) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL format");
        return false;
    }
    if (pluginfs_mount(fs, dev, total_blocks, PLUGINFS_RESERVE_PCT_DEFAULT,
                        pluginfs_esp_psa_digest_ops()) != PLUGINFS_OK) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL mount(after format)");
        return false;
    }
    ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: format+mount PASS (%u blocks)", (unsigned) total_blocks);
    return true;
}

/* Phase 0b: a real install, written across three write_chunk() calls into
 * the real storage partition - the chunked-write API a real HTTP-fed caller
 * uses (pluginfs.h's file header), not a single whole-buffer write. */
static bool phase0_install(pluginfs_t *fs, const char *payload, size_t len) {
    uint8_t expected[PLUGINFS_SHA256_LEN];
    sha256_whole(payload, len, expected);

    pluginfs_write_handle_t *wh = NULL;
    pluginfs_err_t rc = pluginfs_write_begin(fs, "selftest", "selftest.bin",
                                              (uint32_t) len, "1", expected,
                                              NULL, NULL, &wh);
    if (rc != PLUGINFS_OK) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL write_begin rc=%d", (int) rc);
        return false;
    }

    bool ok = true;
    size_t off = 0, thirds[3];
    thirds[0] = len / 3;
    thirds[1] = len / 3;
    thirds[2] = len - thirds[0] - thirds[1];
    for (int i = 0; i < 3 && ok; i++) {
        rc = pluginfs_write_chunk(fs, wh, payload + off, (uint32_t) thirds[i]);
        if (rc != PLUGINFS_OK) {
            ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL write_chunk[%d] rc=%d", i, (int) rc);
            /* Release the session (fs->busy) on this failure path - without
             * this, fs->busy is stuck true and phase0_leave_torn_write()'s
             * own write_begin() fails with PLUGINFS_ERR_BUSY, so "torntest"
             * is never actually created and run_phase1() finds it trivially
             * absent - a false PASS for the torn-write-reclaim invariant
             * this self-test exists to prove. */
            pluginfs_write_abort(fs, wh);
            ok = false;
        }
        off += thirds[i];
    }
    if (ok) {
        rc = pluginfs_write_end(fs, wh);
        if (rc != PLUGINFS_OK) {
            ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL write_end rc=%d", (int) rc);
            ok = false;
        }
    }
    return ok;
}

/* Phase 0c: read the just-installed payload back and compare it byte for
 * byte - the chunked write's own round trip, independent of digest
 * checking. `readback`/`readback_size` is a caller-owned scratch buffer
 * (sized off the same `payload` literal), since run_phase0() is the only
 * place that knows the compile-time payload size. */
static bool phase0_check_readback(const pluginfs_t *fs, const char *payload, size_t len,
                                   char *readback, size_t readback_size) {
    memset(readback, 0, readback_size);
    pluginfs_err_t rc = pluginfs_read(fs, "selftest", readback, (uint32_t) len);
    if (rc != PLUGINFS_OK || memcmp(readback, payload, len) != 0) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL read/compare rc=%d", (int) rc);
        return false;
    }
    ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: install+read+compare PASS (%u bytes, 3 chunks)",
             (unsigned) len);
    return true;
}

/* Phase 0d: the stored sha256 digest check (pluginfs.h's data-integrity
 * check), separate from phase0_check_readback()'s plain byte compare. */
static bool phase0_check_digest(pluginfs_t *fs) {
    pluginfs_err_t rc = pluginfs_verify(fs, "selftest");
    if (rc != PLUGINFS_OK) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL verify rc=%d", (int) rc);
        return false;
    }
    ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: verify PASS");
    return true;
}

/* Phase 0e: partition-boundary falsifier - a direct, intentional
 * out-of-bounds call straight at the backend (pluginfs.c itself never goes
 * out-of-bounds, so this bypasses it on purpose). */
static bool phase0_oob_falsifier(const pluginfs_backend_t *dev, uint32_t total_blocks) {
    uint8_t one = 0;
    int oob_write = dev->write(dev->ctx, total_blocks, 0, &one, 1);
    int oob_read  = dev->read(dev->ctx, total_blocks, 0, &one, 1);
    int oob_erase = dev->erase(dev->ctx, total_blocks, 1);
    if (oob_write == 0 || oob_read == 0 || oob_erase == 0) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL an out-of-bounds call "
                      "silently succeeded (write=%d read=%d erase=%d)",
                 oob_write, oob_read, oob_erase);
        return false;
    }
    ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: out-of-bounds write/read/erase "
                  "all rejected PASS");
    return true;
}

/* Phase 0f: leave a genuinely dirty, torn write session on real flash -
 * never calls write_end()/write_abort(). run_phase1() checks it is gone. */
static bool phase0_leave_torn_write(pluginfs_t *fs) {
    pluginfs_write_handle_t *wh2 = NULL;
    pluginfs_err_t rc = pluginfs_write_begin(fs, "torntest", "torn.bin", 4096, "1",
                                              NULL, NULL, NULL, &wh2);
    if (rc != PLUGINFS_OK) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL torn write_begin rc=%d", (int) rc);
        return false;
    }
    static const char half[] = "half a chunk, then the reboot";
    rc = pluginfs_write_chunk(fs, wh2, half, sizeof(half) - 1);
    if (rc != PLUGINFS_OK) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL torn write_chunk rc=%d", (int) rc);
        return false;
    }
    ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: torn write left dirty on real "
                  "flash, restarting to prove reclaim across a real reboot");
    return true;
}

/* Phase 0: format, mount, a real install (chunked write, read back, verify),
 * the out-of-bounds falsifier straight against the backend, then a
 * deliberately torn write session left open on real flash. */
static bool run_phase0(const pluginfs_backend_t *dev, uint32_t total_blocks) {
    pluginfs_t fs;
    if (!phase0_format_and_mount(dev, total_blocks, &fs)) {
        return false;
    }

    static const char payload[] =
        "PluginFS real-hardware round trip, written across three "
        "write_chunk() calls into the real storage partition.";
    const size_t len = sizeof(payload) - 1;

    bool ok = phase0_install(&fs, payload, len);
    if (ok) {
        char readback[sizeof(payload)];
        ok = phase0_check_readback(&fs, payload, len, readback, sizeof(readback));
    }
    if (ok) {
        ok = phase0_check_digest(&fs);
    }

    /* The next two run unconditionally, regardless of ok so far - both are
     * independent falsifiers against real flash, not steps in the install
     * pipeline above. */
    if (!phase0_oob_falsifier(dev, total_blocks)) {
        ok = false;
    }
    if (!phase0_leave_torn_write(&fs)) {
        ok = false;
    }
    return ok;
}

/* Phase 1: runs after esp_restart(). A fresh mount against the same, now
 * genuinely partially-written, real flash - not a re-init of anything in
 * RAM. */
static bool run_phase1(const pluginfs_backend_t *dev, uint32_t total_blocks) {
    pluginfs_t fs;
    if (pluginfs_mount(&fs, dev, total_blocks, PLUGINFS_RESERVE_PCT_DEFAULT,
                        pluginfs_esp_psa_digest_ops()) != PLUGINFS_OK) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL mount(after reboot)");
        return false;
    }

    bool ok = true;
    if (pluginfs_find(&fs, "selftest") == NULL) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL phase-0 install did not survive the reboot");
        ok = false;
    } else {
        ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: phase-0 install survived the reboot PASS");
    }

    if (pluginfs_find(&fs, "torntest") != NULL) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL the torn write was NOT reclaimed after a real reboot");
        ok = false;
    } else {
        ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: torn write reclaimed after a real reboot PASS");
    }
    return ok;
}

void pluginfs_esp_selftest_run(void) {
    pluginfs_backend_t dev;
    uint32_t total_blocks = 0;
    if (!pluginfs_esp_backend(&dev, &total_blocks)) {
        ESP_LOGE(TAG, "PLUGINFS_ESP_SELFTEST: FAIL no `storage` partition "
                      "(or its size is not a whole number of blocks)");
        return;
    }

    if (nvs_get_phase() == 0) {
        ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: phase 0 (format/install/verify/oob/leave-a-torn-write)");
        bool ok = run_phase0(&dev, total_blocks);
        ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: phase 0 %s", ok ? "PASS" : "FAIL");
        nvs_set_phase(1);
        esp_restart(); /* does not return */
    } else {
        ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: phase 1 (mount after a real reboot, check reclaim)");
        bool ok = run_phase1(&dev, total_blocks);
        nvs_set_phase(0); /* leave it rerunnable from a clean state */
        ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: phase 1 %s", ok ? "PASS" : "FAIL");
        ESP_LOGI(TAG, "PLUGINFS_ESP_SELFTEST: ALL DONE %s", ok ? "PASS" : "FAIL");
    }
}

#else /* not compiled in - the ESP_PLATFORM && PLUGINFS_ESP_SELFTEST build only */

void pluginfs_esp_selftest_run(void) { }

#endif
