#pragma once
/*
 * Just enough esp_err.h for a host compiler.
 *
 * The plugin headers this test compiles against declare functions that return
 * esp_err_t, and a host has no IDF. The alternative was to keep the pure
 * functions in a file that includes nothing of the firmware's - which would
 * mean a second copy of the tag reader, and a second copy is how a test starts
 * passing while the firmware fails. So the test supplies the two lines the
 * headers need instead, and the code under test is the code that ships.
 *
 * Nothing here is called: no function this test exercises returns esp_err_t.
 */
typedef int esp_err_t;

#define ESP_OK 0
#define ESP_FAIL -1
