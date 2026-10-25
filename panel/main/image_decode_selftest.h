#pragma once
/* @req HW-185
 *
 * A boot-time debug check, built only with PANEL_JPEG_SELFTEST=1: decodes an embedded 40x24 JPEG through
 * image_decode_jpeg(), compares four flat-colour samples, and logs the size, the time and the internal RAM the decode
 * dipped. Every other build gets an inline no-op, so it adds no byte.
 */
#ifdef PANEL_JPEG_SELFTEST
void image_decode_selftest_run(void);
#else
static inline void image_decode_selftest_run(void) {}
#endif
