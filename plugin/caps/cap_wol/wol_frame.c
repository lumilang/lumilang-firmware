/*
 * The magic packet. Fixed by the NIC vendors, not by anyone here, which is
 * why the test for it (plugin/test/test_wol_frame.c) is short: there is one
 * right answer and it is in every NIC's data sheet.
 */
/* @req PLG-19 */
#include "wol_frame.h"

#include <string.h>

size_t wol_frame(const uint8_t mac[6], uint8_t out[WOL_FRAME_LEN])
{
    memset(out, 0xFF, 6);
    for (int i = 0; i < 16; i++) {
        memcpy(out + 6 + i * 6, mac, 6);
    }
    return WOL_FRAME_LEN;
}
