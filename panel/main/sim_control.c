/*
 * The console UART reader, and the two verbs that push a document in.
 *
 * What is left here after the split is exactly what is a property of the
 * bench rather than of a panel. The verbs themselves — TAP, TREE, SCROLLTO,
 * INFO, MEM and the rest — moved to ctrl_channel.c, which is compiled on every
 * backend; ctrl_channel.h says why at length. This file is the bench's *way
 * in*, plus LUMILANG and FSTATE.
 *
 * LUMILANG and FSTATE stay behind PANEL_SIM, and the reason is not the footprint,
 * although the footprint agrees. A panel already has a way to be given a
 * document, and it is the server: this firmware ships with no UI compiled in,
 * and PANEL_STORE_ORIGIN already exists so a set can be pointed at a store
 * served next to whoever is testing. Those two verbs duplicate the product's
 * own path, which makes them bench convenience. TREE, TAP, SWIPE and SCROLLTO
 * have no other route at all — there is nothing in the product that does what
 * they do — and that distinction holds whatever the byte budget is. It is
 * also, by luck rather than design, where the bytes are: the two SIM_LINE_MAX
 * buffers below exist only for these two verbs and were 12,288 of the old
 * channel's measured 13,353 bytes of .bss. @req LAB-13
 *
 * The reader is also the emulator's half of DEV-10: the verbs above it do not
 * know a UART exists, so this file is one implementation of the link and a
 * composed transport plugin is another, with nothing above ctrl_channel.h
 * changing between them. @req DEV-10
 *
 * QEMU gives the host the display (via QMP screendump) but no way to poke the
 * touch panel — there is no emulated touch controller. So the firmware exposes
 * the line protocol on the console UART: the host writes commands, the
 * firmware drives the same pointer a real CST816S driver would drive, and LVGL
 * cannot tell the difference.
 */
#include "sim_control.h"
#include "ctrl_channel.h"

#include "lumilang.h"

#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sim";

/* The console UART. Commands arrive here; logs go out the same way. */
#define CTRL_UART       UART_NUM_0
#define RX_BUF_SIZE     8192
/* The longest line the control channel can carry, from the target via plugc.
 * A device property, not a plugin's: the reader is core, and a reader too
 * small for a command carrying a payload would discard its tail rather than
 * fail - the silent-truncation class of bug this channel has produced once
 * already. 6144 is the floor, which is what a LumiLang document wants. */
#ifndef SIM_LINE_MAX
#define SIM_LINE_MAX    6144
#endif

static char s_doc[SIM_LINE_MAX];
static char s_state_json[1024];
static volatile bool s_doc_ready;

/* Push a document in and render it, timing the build. The reply names what
 * was built - node count, size classes, and the properties and types it did
 * not understand - which is the report half of DEV-5; it does not name the
 * widgets themselves, which is the half that is not met.
 *
 * `ignored_props` is here because an old firmware does not REFUSE a document
 * written against a newer style vocabulary - it ignores the keys it has never
 * heard of and draws something plausible. A face styled with UI-26's arc keys
 * on an image built before them comes out as a grey default gauge that still
 * looks like a clock, and no picture and no widget tree says so. This counter
 * is the only thing that does, and the host render tier has always printed
 * it; without it here the one tier that actually boots could not ask.
 * @req DEV-2
 * @req DEV-5
 * @req UI-26 */
static void run_lumilang(void)
{
    s_doc_ready = false;
    lumilang_report_t r;
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = lumilang_render(s_doc, s_state_json[0] ? s_state_json : NULL, &r);
    int64_t us = esp_timer_get_time() - t0;

    if (err != ESP_OK) {
        printf("@@LUMILANG {\"ok\":false,\"err\":\"%s\"}\n", esp_err_to_name(err));
        fflush(stdout);
        return;
    }
    printf("@@LUMILANG {\"ok\":true,\"nodes\":%d,\"build_us\":%lld,"
           "\"classes\":\"%s\",\"unknown_types\":%d,\"ignored_props\":%d}\n",
           r.nodes, (long long) us, r.classes, r.unknown_types,
           r.ignored_props);
    fflush(stdout);
}

/* The strong definition of the hook ctrl_channel.c declares weak. Reached only
 * on an image that carries this file, which is an image built for the bench. */
void sim_control_service(void)
{
    if (s_doc_ready) {
        run_lumilang();
    }
}

/* Likewise: the two verbs offered before the plugin registry gets a look. */
bool sim_control_verb(const char *line)
{
    if (strncmp(line, "FSTATE ", 7) == 0) {
        snprintf(s_state_json, sizeof(s_state_json), "%s", line + 7);
        printf("@@OK FSTATE\n");
        return true;
    }
    if (strncmp(line, "LUMILANG ", 6) == 0) {
        snprintf(s_doc, sizeof(s_doc), "%s", line + 6);
        s_doc_ready = true;
        return true;
    }
    return false;
}

/* @req LAB-1 */
static void reader_task(void *arg)
{
    (void) arg;
    static char line[SIM_LINE_MAX];
    size_t len = 0;

    for (;;) {
        uint8_t ch;
        int n = uart_read_bytes(CTRL_UART, &ch, 1, portMAX_DELAY);
        if (n != 1) {
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            if (len < SIM_LINE_MAX) {
                line[len] = '\0';
                ctrl_feed(line);
            }
            len = 0;
        } else if (len < SIM_LINE_MAX - 1) {
            line[len++] = (char) ch;
        } else if (len == SIM_LINE_MAX - 1) {
            /* Dropping the rest in silence would deliver a shorter command
             * than was sent, which for a base64 payload is a shorter payload -
             * the exact failure a payload-carrying verb must not suffer. Say so,
             * and poison the line so it cannot be acted on. */
            printf("@@ERR line over %d characters, discarded\n", SIM_LINE_MAX - 1);
            line[0] = '\0';
            len = SIM_LINE_MAX;   /* swallow the remainder until newline */
        }
    }
}

esp_err_t sim_control_init(void)
{
    /* Attach the driver to the console UART for RX. Log output keeps going
     * through the VFS path, so both directions share the one serial socket. */
    esp_err_t err = uart_driver_install(CTRL_UART, RX_BUF_SIZE, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }

    /* 6 KB is comfortable for the harness verbs, which touch nothing deeper
     * than the widget tree. The network verbs call into lwIP on this stack -
     * getaddrinfo and connect() are not shallow - so a set carrying them gets
     * more. Measured the hard way: 6 KB overflowed on the first TCPOPEN. */
#ifdef PLUG_AGENT_NET
    const uint32_t stack = 10240;
#else
    const uint32_t stack = 6144;
#endif
    if (xTaskCreate(reader_task, "sim_ctrl", stack, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "console reader ready (LUMILANG/FSTATE, and every verb in "
                  "ctrl_channel.c)");
    return ESP_OK;
}
