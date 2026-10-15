/* @req HW-96
 * The pin race: one internal pull reversed on a group of pins together, and only the order in which they flip kept.
 * Portable over probe_race_hal() (pinchar.c on the chip, a load model on the host), so the host runs this loop. */
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "probe.h"

#define RACE_POLLS 2048

typedef struct {
    probe_race_stores_t stores;
    uint32_t flipped[BFP_GPIO_LIMIT][2];   /* per sample that saw a flip, in order: the bank masks that flipped */
} race_work_t;

/* Returns how many samples saw a flip; each pin flips at most once. Hazard: inlined, it would run from flash. */
static IRAM_ATTR NOINLINE_ATTR int race_once(const probe_race_hal_t *hal, race_work_t *work, const uint32_t watched[2],
                                             bool rising, bool backward)
{
    uint32_t (*read)(int bank) = hal->read;
    uint32_t left[2] = {watched[0], watched[1]};
    int samples = 0;
    hal->release(&work->stores, backward);
    /* A fixed budget, never reported: no per-pin time is kept, only the order of the samples that saw a flip. */
    for (int poll = 0; poll < RACE_POLLS && (left[0] | left[1]); poll++) {
        uint32_t moved[2];
        for (int bank = 0; bank < 2; bank++) {
            uint32_t level = read(bank);
            moved[bank] = left[bank] & (rising ? level : ~level);
            left[bank] &= ~moved[bank];
        }
        if (moved[0] | moved[1]) {
            work->flipped[samples][0] = moved[0];
            work->flipped[samples][1] = moved[1];
            samples++;
        }
    }
    hal->finish();
    return samples;
}

static uint8_t rank_of(const race_work_t *work, int samples, int gpio)
{
    for (int sample = 0; sample < samples; sample++) {
        if (work->flipped[sample][gpio / 32] & (1u << (gpio % 32))) {
            return (uint8_t) (sample + 1);
        }
    }
    return 0;
}

void probe_pins_race(uint64_t candidates, board_fingerprint_race_t *out)
{
    const probe_race_hal_t *hal = probe_race_hal();
    uint32_t group[2] = {0, 0};
    memset(out, 0, sizeof(*out));
    for (int gpio = 0; gpio < PROBE_SWEPT_GPIOS; gpio++) {
        if ((candidates >> gpio) & 1 && !probe_pin_is_dangerous(gpio)) {
            out->gpio[out->count++] = (int8_t) gpio;
            group[gpio / 32] |= 1u << (gpio % 32);
        }
    }
    race_work_t *work = out->count ? calloc(1, sizeof(*work)) : NULL;
    if (!work) {
        out->count = 0;
        return;
    }
    for (int repeat = 0; repeat < BOARD_FINGERPRINT_RACE_REPEATS; repeat++) {
        for (int direction = BOARD_FINGERPRINT_RISE; direction <= BOARD_FINGERPRINT_FALL; direction++) {
            bool rising = direction == BOARD_FINGERPRINT_RISE;
            uint32_t watched[2];
            hal->park(group, rising, &work->stores, watched);
            int samples = race_once(hal, work, watched, rising, repeat % 2);
            for (int pin = 0; pin < out->count; pin++) {
                out->rank[direction][repeat][pin] = rank_of(work, samples, out->gpio[pin]);
            }
        }
    }
    hal->done(group);
    free(work);
}
