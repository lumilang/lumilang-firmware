/* @req PLG-186 - the ESP-IDF calls under the panel's local page, on this machine: locks between real threads, the
 * address, and plugin storage in a file ($LAN_STORAGE), so what a browser stored is there after the process is killed. */
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "device_shims.h"
#include "pluginfs_esp.h"
#include "pluginfs_esp_digest.h"
#include "pluginfs_mock.h"

struct host_sem { pthread_mutex_t guard; pthread_cond_t given; unsigned count, most; };

SemaphoreHandle_t lan_lock_create(unsigned most, unsigned first)
{
    SemaphoreHandle_t lock = calloc(1, sizeof *lock);
    if (!lock) return NULL;
    pthread_mutex_init(&lock->guard, NULL);
    pthread_cond_init(&lock->given, NULL);
    lock->count = first;
    lock->most = most;
    return lock;
}

BaseType_t lan_lock_take(SemaphoreHandle_t lock, TickType_t wait)
{
    pthread_mutex_lock(&lock->guard);
    while (!lock->count && wait) pthread_cond_wait(&lock->given, &lock->guard);   /* every caller waits forever or not at all */
    bool taken = lock->count > 0;
    if (taken) lock->count--;
    pthread_mutex_unlock(&lock->guard);
    return taken ? pdTRUE : pdFALSE;
}

BaseType_t lan_lock_give(SemaphoreHandle_t lock)
{
    pthread_mutex_lock(&lock->guard);
    if (lock->count < lock->most) lock->count++;
    pthread_cond_signal(&lock->given);
    pthread_mutex_unlock(&lock->guard);
    return pdTRUE;
}

void lan_lock_delete(SemaphoreHandle_t lock)
{
    free(lock);
}

esp_netif_t *esp_netif_get_default_netif(void) { return (esp_netif_t *) 1; }

esp_err_t esp_netif_get_ip_info(esp_netif_t *interface, esp_netif_ip_info_t *info)
{
    (void) interface;
    memset(info, 0, sizeof *info);
    info->ip.addr = inet_addr("127.0.0.1");
    return ESP_OK;
}

/* --- plugin storage: a file the size of the `storage` partition, mapped */

static uint8_t *s_storage;

static int storage_erase(void *context, uint32_t block, uint32_t block_count)
{
    (void) context;
    memset(s_storage + (size_t) block * PLUGINFS_BLOCK_SIZE, 0xff, (size_t) block_count * PLUGINFS_BLOCK_SIZE);
    return 0;
}

static int storage_write(void *context, uint32_t block, uint32_t byte_offset, const void *data, size_t length)
{
    (void) context;
    uint8_t *flash = s_storage + (size_t) block * PLUGINFS_BLOCK_SIZE + byte_offset;
    for (size_t at = 0; at < length; at++) flash[at] &= ((const uint8_t *) data)[at];   /* NOR: a write clears bits */
    return 0;
}

static int storage_read(void *context, uint32_t block, uint32_t byte_offset, void *data, size_t length)
{
    (void) context;
    memcpy(data, s_storage + (size_t) block * PLUGINFS_BLOCK_SIZE + byte_offset, length);
    return 0;
}

bool pluginfs_esp_backend(pluginfs_backend_t *out, uint32_t *total_blocks_out)
{
    const char *path = getenv("LAN_STORAGE"), *blocks_text = getenv("LAN_STORAGE_BLOCKS");
    uint32_t blocks = blocks_text ? (uint32_t) atoi(blocks_text) : PLUGINFS_MAX_BLOCKS;
    size_t size = (size_t) blocks * PLUGINFS_BLOCK_SIZE;
    int file = path ? open(path, O_RDWR | O_CREAT, 0600) : -1;
    if (file < 0) return false;
    bool blank = lseek(file, 0, SEEK_END) < (off_t) size;
    if (blank && ftruncate(file, (off_t) size)) return close(file), false;
    s_storage = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    close(file);
    if (s_storage == MAP_FAILED) return false;
    if (blank) memset(s_storage, 0xff, size);
    *out = (pluginfs_backend_t) { .ctx = s_storage, .erase = storage_erase, .write = storage_write, .read = storage_read };
    if (total_blocks_out) *total_blocks_out = blocks;
    return true;
}

const uint8_t *pluginfs_esp_map(const pluginfs_backend_t *device, uint32_t start_block, uint32_t length, uint32_t *handle)
{
    (void) device;
    (void) length;
    *handle = 1;
    return s_storage + (size_t) start_block * PLUGINFS_BLOCK_SIZE;
}

void pluginfs_esp_unmap(uint32_t handle) { (void) handle; }

const pluginfs_digest_ops_t *pluginfs_esp_psa_digest_ops(void) { return &pluginfs_mock_digest; }
