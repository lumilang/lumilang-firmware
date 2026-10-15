/* @req HW-96
 * The pin race's pads on the host, shared by the lumip_host harness and the backtest: a parked pin flips once its
 * harness's race_model_samples() have passed since the stores. The sample count is the model's own clock and never
 * reaches the firmware. */
#include "probe.h"

static uint32_t s_group[2];
static bool s_rising;
static int s_samples;

static void race_park(const uint32_t group[2], bool rising, probe_race_stores_t *stores, uint32_t watched[2])
{
    s_group[0] = watched[0] = group[0];
    s_group[1] = watched[1] = group[1];
    s_rising = rising;
    stores->count = 0;
}

static void race_release(const probe_race_stores_t *stores, bool backward)
{
    (void) stores;
    (void) backward;
    s_samples = 0;
}

static uint32_t race_read(int bank)
{
    s_samples += bank == 0;
    uint32_t level = 0;
    for (int bit = 0; bit < 32; bit++) {
        int samples = (s_group[bank] >> bit & 1) ? race_model_samples(bank * 32 + bit, s_rising) : 0;
        bool flipped = samples > 0 && samples <= s_samples;
        level |= (uint32_t) (s_rising ? flipped : !flipped) << bit;
    }
    return level;
}

static void race_finish(void) {}

static void race_done(const uint32_t group[2])
{
    (void) group;
}

const probe_race_hal_t *probe_race_hal(void)
{
    static const probe_race_hal_t HAL = {.park = race_park, .release = race_release, .read = race_read,
                                         .finish = race_finish, .done = race_done};
    return &HAL;
}
