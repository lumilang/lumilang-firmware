/*
 * A clock.
 *
 * This plugin exists to be evidence rather than to be useful. It was added
 * after the architecture was written and the measurements taken, and adding it
 * changed nothing outside its own directory: no core file, no CMake list, no
 * registry, no #ifdef. plugin/DESIGN.md names the files a new plugin touches,
 * and this is the plugin that was used to check that the list is honest.
 *
 * It requires no capabilities at all, which is also the point: a set built
 * from this alone carries no lwip, no mbedTLS and no HTTP client, and the size
 * table shows it.
 *
 * It does not tell the time. There is no SNTP here because a time source is a
 * capability nothing in this tree publishes yet, and inventing one to make a
 * demo look finished is how a proof of concept turns into a product nobody
 * asked for.
 */
#include "plug.h"

extern const char clock_view_start[] asm("_binary_clock_lumi_json_start");

static const char *view(void)
{
    return clock_view_start;
}

const plug_api_t clock_face_api = {
    .view = view,
};
