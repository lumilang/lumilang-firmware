#pragma once
/* The temperature and humidity the board file declares, sampled every 60 s and held for ctrl_env() (up/env).
 * A board whose file declares no sensor starts nothing: no timer, no bus, no pin. @req DEV-32 @req HW-47 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The sensor is read on I2C_NUM_1, which the one-port c3 lacks: there the whole module is two stubs, 0 bytes. */
#ifdef ESP_PLATFORM
#include "soc/soc_caps.h"
#define PANEL_ENV (SOC_I2C_NUM > 1)
#else
#define PANEL_ENV 1
#endif

#if !PANEL_ENV
static inline bool panel_env_json(char *out, size_t n) { (void) out; (void) n; return false; }
static inline void panel_env_start(const char *board) { (void) board; }
#else
#include "board_env.h"

/* What a driver needs of the board; the ESP glue and the host test each supply one. */
typedef struct {
    bool (*write)(const uint8_t *b, size_t n);
    bool (*read)(uint8_t *b, size_t n);
    void (*power)(bool on);
} panel_env_io_t;

/* Takes the row and starts a sample cycle at idle. */
void panel_env_begin(const panel_env_io_t *io);

/* One step of the cycle; the delay in ms before the next, which is 60000 once a sample is done. */
uint32_t panel_env_step(void);

/* The last good reading in hundredths (-5000..15000 C, 0..10000 %RH); false until one, and after two misses in a row. */
bool panel_env_get(int16_t *t_c100, uint16_t *rh_c100);

/* {"temp_c":22.41,"rh":41.20} for the last reading; false when there is none or it does not fit. */
bool panel_env_json(char *out, size_t n);

/* The board's row, or NULL when its file declares no sensor. */
const board_env_t *panel_env_row(const char *board);

/* Boot, ESP only: starts sampling when the board file declares a sensor. */
void panel_env_start(const char *board);
#endif
