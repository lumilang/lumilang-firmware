/* What the tests of a camera that sends JPEG share. @req HW-282 */
#ifndef TEST_LUMILANG_REMOTE_CAMERA_H
#define TEST_LUMILANG_REMOTE_CAMERA_H

#include "fakes.h"
#include "hostplug.h"

#define PICTURE "../../../panel/test/fixtures/jpeg/viewer_420_64x48.jpg"   /* from the host's fixture root */

/* One fetch, start to handoff: submitted in a tick, run, taken in the next. */
static void fetch_round(int wait_ms)
{
    hp_advance_ms(wait_ms);
    hp_tick();
    hp_settle(1000);
    hp_tick();
}

/* The camera answers with the picture, under this ETag. */
static void serve(const char *etag)
{
    fake_https_reset();
    fake_https_fixture("/api/lumilang/camera/", PICTURE);
    fake_https_etag(etag);
}

#endif
