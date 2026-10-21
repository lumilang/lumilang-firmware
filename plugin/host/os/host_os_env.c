/* @req PLG-30
 *
 * See host_os_env.h. This file is a move, not a new decision: the board
 * description below was host_os.c's `store_board()` and is unchanged except
 * for its name and its explicit widths.
 */
#include <stdio.h>

#include "nvs_flash.h"
#include "lvgl.h"

#include "host_os_env.h"
#include "panel.h"
#include "platform.h"
#include "screen_confirm.h"

void host_os_store_board(int32_t w, int32_t h, const char *id)
{
    fake_nvs_put_str("panelcfg", "id", id);
    fake_nvs_put_str("panelcfg", "ctrl", "ILI9488");
    fake_nvs_put_i32("panelcfg", "bus", (int32_t) PANEL_BUS_I80);
    fake_nvs_put_i32("panelcfg", "w", w);
    fake_nvs_put_i32("panelcfg", "h", h);
    fake_nvs_put_i32("panelcfg", "dw", 16);
    static const int32_t sig[7] = {18, 48, 45, -1, -1, 46, -1};
    for (int32_t i = 0; i < 7; i++) {
        char k[8];
        snprintf(k, sizeof(k), "s%d", (int) i);
        fake_nvs_put_i32("panelcfg", k, sig[i]);
    }
    static const int32_t data[16] = {47, 21, 14, 13, 12, 11, 10, 9,
                                     3, 8, 16, 15, 7, 6, 5, 4};
    for (int32_t i = 0; i < 16; i++) {
        char k[8];
        snprintf(k, sizeof(k), "d%d", (int) i);
        fake_nvs_put_i32("panelcfg", k, data[i]);
    }
    fake_nvs_put_u8("panelcfg", "swap_xy", 1);
    fake_nvs_put_u8("panelcfg", "mirror_y", 1);
    fake_nvs_put_u8("panelcfg", "bgr", 1);
    fake_nvs_put_i32("panelcfg", "tsda", 38);
    fake_nvs_put_i32("panelcfg", "tscl", 39);
    nvs_flash_init();   /* app_main's panel_nvs_start() comes later; the digest below is written now */
    screen_confirm_bench_kept();   /* @req HW-73: the bench's own board, no install to test */
}

int32_t host_os_lv_used_pct(void)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    return (int32_t) m.used_pct;
}
