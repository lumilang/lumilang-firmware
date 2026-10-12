/* The icons this image carries in flash, as an icon store lumilang asks by name:
 * a table lookup, zero-copy, nothing held. @req UI-63 @req UI-71 @lumilang-cap mdi */
#include <string.h>
#include "lumilang.h"
#include "lumilang_icons.h"
#include "icons_compiled.h"
#include "lumilang_img_pause.c"
#include "lumilang_img_play.c"
#include "lumilang_img_skip_back.c"
#include "lumilang_img_skip_forward.c"
#include "lumilang_mdi.h"   /* mdigen.py's output, in the build tree */

typedef struct { const char *name; const lv_image_dsc_t *dsc; } icon_row_t;

/* The manifest's `images`; test_lumilang.py holds the two equal. */
static const icon_row_t ICONS[] = {
    { "pause", &lumilang_img_pause },
    { "play", &lumilang_img_play },
    { "skip_back", &lumilang_img_skip_back },
    { "skip_forward", &lumilang_img_skip_forward },
    LUMILANG_MDI_ENTRIES
};

#if LUMILANG_DENSITY
/* The same icons drawn at 2x (mdigen.py), for --density 2 (lumilang.h). */
#include "lumilang_mdi_2x.h"
static const icon_row_t ICONS_2X[] = { LUMILANG_MDI_2X_ENTRIES };
#endif

static const lv_image_dsc_t *row_find(const icon_row_t *rows, size_t n, const char *key, size_t len)
{
    for (size_t k = 0; k < n; k++)
        if (strlen(rows[k].name) == len && !memcmp(rows[k].name, key, len)) return rows[k].dsc;
    return NULL;
}

static const lv_image_dsc_t *compiled_get(const char *key, size_t len, lumilang_icon_t *held)
{
    *held = 0;
    const lv_image_dsc_t *pic = NULL;
#if LUMILANG_DENSITY
    if (lumilang_density() == 2) pic = row_find(ICONS_2X, sizeof ICONS_2X / sizeof ICONS_2X[0], key, len);
#endif
    return pic ? pic : row_find(ICONS, sizeof ICONS / sizeof ICONS[0], key, len);
}

const lumilang_icon_store_t icons_compiled = { .get = compiled_get };
