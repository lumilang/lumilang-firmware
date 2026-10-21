#pragma once
/* @req DEV-46. How full the default NVS partition is, for the health line. */
#include <stddef.h>

#define NVS_USAGE_TOP 5

typedef struct {
    size_t used, free, total, namespaces;   /* entries, as nvs_get_stats counts them */
    struct {
        char name[16];   /* NVS_NS_NAME_MAX_SIZE */
        size_t entries;
    } top[NVS_USAGE_TOP];   /* most used entries first; entries 0 ends the list */
} nvs_usage_t;

/* The partition's counts now, ranked again only when they moved; NULL when NVS is not up. One task only. */
const nvs_usage_t *nvs_usage_read(void);
