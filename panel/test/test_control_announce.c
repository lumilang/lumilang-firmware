/*
 * ctrl_caps() as ctrl_channel.c defines it, cut out by test_control_announce.py into cut_announce.inc: prints the announce
 * for the LumiLang list in argv[1] on a board lending the ports in argv[2] ("i", "u", "iu" or ""); built with
 * -DWITH_BLE, for an image that carries cap_ble too; -DWITH_PYTHON, for one that carries the session worker.
 * @req DEV-18 @req HW-58 @req PLG-109 @req PLG-124
 *
 *     python3 panel/test/test_control_announce.py
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ESP_LOGW(tag, ...) (fprintf(stderr, "W %s: ", tag), fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))
static const char *TAG __attribute__((unused)) = "ctrl";
static const char *s_lumilang, *s_ports;

static const char *lumilang_capabilities(void) { return s_lumilang; }

#include "cut_announce.inc"

int panel_ports_count(char kind) { return strchr(s_ports, kind) != NULL; }
const char *cap_i2c_error_name(int32_t code) { (void) code; return "i2c"; }
const char *cap_uart_error_name(int32_t code) { (void) code; return "uart"; }
#ifdef WITH_BLE
const char *cap_ble_error_name(int32_t code) { (void) code; return "ble"; }
#endif
#ifdef WITH_PYTHON
const char cap_python_announced[] = ",\"python-net\",\"python-1.1\"";
#else
const char cap_python_announced[] = ",\"python-1.1\"";
#endif

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    s_lumilang = argv[1];
    s_ports = argv[2];
    puts(ctrl_caps());
    return 0;
}
