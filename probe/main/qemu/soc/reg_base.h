/* @req HW-8
 * PROBE_QEMU=1 builds only, found before ESP-IDF's header of this name: QEMU drops writes to IO_MUX and RTC_IO and reads them as 0, so a
 * pad's drive strength would be lost. Here both register blocks lie in RTC memory, where IDF's own drivers and register code keep them and
 * qemu_drive.py reads them. Never in a shipped image. */
#pragma once
#include_next "soc/reg_base.h"
#include "sdkconfig.h"

#undef DR_REG_IO_MUX_BASE
#define DR_REG_IO_MUX_BASE 0x50001000
#if CONFIG_IDF_TARGET_ESP32
#undef DR_REG_RTCIO_BASE
#define DR_REG_RTCIO_BASE 0x50001400
#endif
