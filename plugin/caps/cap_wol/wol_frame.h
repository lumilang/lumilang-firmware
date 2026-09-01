#pragma once
/*
 * The magic packet, as bytes. Internal to cap_wol: the capability's
 * surface is cap_wol_wake in include/cap_wol.h, this is the half of it
 * that plugin/test/test_wol_frame.c can hold up to the light on a host.
 */
#include <stddef.h>
#include <stdint.h>

/* 6 bytes of 0xFF, then the MAC sixteen times: what every NIC that wakes
 * on LAN scans for, anywhere in a frame. */
#define WOL_FRAME_LEN (6 + 16 * 6)

/* Fill `out` with the magic packet for `mac`. Returns WOL_FRAME_LEN. */
size_t wol_frame(const uint8_t mac[6], uint8_t out[WOL_FRAME_LEN]);
