/* @req PLG-47
 *
 * See plug_requires.h for what this is and, more importantly, why it is
 * its own file rather than folded into panel_plug_mqtt.c: this is the part
 * a host test can call directly.
 */
#include "plug_requires.h"

#include <string.h>

bool plug_requires_satisfied(const pluginfs_t *fs, plug_requires_in_image_fn in_image,
                              const char *dep, const char *primary_id,
                              const char set_ids[][PLUGINFS_PLUGIN_ID_LEN], int n_set)
{
    if (!strcmp(dep, primary_id)) {
        return true;
    }
    for (int i = 0; i < n_set; i++) {
        if (!strcmp(dep, set_ids[i])) {
            return true;
        }
    }
    if (in_image != NULL && in_image(dep)) {
        return true;                            /* this image's own linked set */
    }
    return fs != NULL && pluginfs_find(fs, dep) != NULL; /* already installed on this device */
}

int plug_requires_first_unsatisfied(const pluginfs_t *fs, plug_requires_in_image_fn in_image,
                                     const char reqs[][PLUGINFS_PLUGIN_ID_LEN], int n_req,
                                     const char *primary_id,
                                     const char set_ids[][PLUGINFS_PLUGIN_ID_LEN], int n_set)
{
    for (int i = 0; i < n_req; i++) {
        if (!plug_requires_satisfied(fs, in_image, reqs[i], primary_id, set_ids, n_set)) {
            return i;
        }
    }
    return -1;
}
