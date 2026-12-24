/* @req HW-172 @req DEV-42. Every form board_io_out_parse() takes and refuses.
 * cc -Wall -Wextra -Werror -o test_board_io_out test_board_io_out.c ../board_io_out.c -I../include */
#include "board_io_out.h"

#include <stdio.h>
#include <string.h>

static int failures, checks;

static void expect_ok(const char *text, int count, int boot_unknown_entries)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    int got = board_io_out_parse(text, entries), unknown = 0;
    checks++;
    for (int entry = 0; entry < got && entry < BOARD_IO_OUT_MAX; entry++) {
        unknown += entries[entry].boot_unknown;
    }
    if (got != count || unknown != boot_unknown_entries) {
        failures++;
        printf("FAIL \"%s\": got %d with %d unknown boot words, wanted %d with %d\n", text, got, unknown, count, boot_unknown_entries);
    }
}

static void expect_refused(const char *text)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    int got = board_io_out_parse(text, entries);
    checks++;
    if (got != -1) {
        failures++;
        printf("FAIL \"%s\": got %d, wanted a refusal\n", text ? text : "(null)", got);
    }
}

static void relay_fields(const board_io_out_t *entry)
{
    checks++;
    if (entry->kind != BOARD_IO_OUT_RELAY || entry->pins[0] != 40 || entry->level != 1 || entry->boot != BOARD_IO_OUT_BOOT_RESTORE) {
        failures++;
        printf("FAIL the relay of the HW-172 example\n");
    }
}

static void led_fields(const board_io_out_t *entry)
{
    checks++;
    if (entry->kind != BOARD_IO_OUT_RGB || entry->pin_count != 3 || entry->pins[0] != 4 || entry->pins[1] != 16 || entry->pins[2] != 17
        || entry->level != 0 || entry->boot != BOARD_IO_OUT_BOOT_OFF || entry->boot_unknown) {
        failures++;
        printf("FAIL the LED of the HW-172 example\n");
    }
}

static void fields(void)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    checks++;
    if (board_io_out_parse("relay:40:1:restore,rgb:4:16:17:0", entries) != 2) {
        failures++;
        printf("FAIL the HW-172 example is two entries\n");
    }
    relay_fields(&entries[0]);
    led_fields(&entries[1]);
    checks++;
    if (board_io_out_parse("relay:1:0:on", entries) != 1 || entries[0].boot != BOARD_IO_OUT_BOOT_ON) {
        failures++;
        printf("FAIL boot word on\n");
    }
    checks++;
    if (board_io_out_parse("relay:1:0:later", entries) != 1 || entries[0].boot != BOARD_IO_OUT_BOOT_OFF
        || !entries[0].boot_unknown) {
        failures++;
        printf("FAIL an unknown boot word reads as off and says so\n");
    }
}

/* @req HW-226: a buzzer takes one pin and a level, no boot word, and is named buzzer. */
static void buzzer_fields(void)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    checks++;
    if (board_io_out_parse("rgb:4:16:17:0,buzzer:45:1", entries) != 2 || entries[1].kind != BOARD_IO_OUT_BUZZER || entries[1].pin_count != 1
        || entries[1].pins[0] != 45 || entries[1].level != 1 || entries[1].boot != BOARD_IO_OUT_BOOT_OFF || entries[1].boot_unknown) {
        failures++;
        printf("FAIL the buzzer of rgb:4:16:17:0,buzzer:45:1\n");
    }
    char name[BOARD_IO_OUT_NAME];
    board_io_out_name(entries, 1, name);
    checks++;
    if (strcmp(name, "buzzer")) {
        failures++;
        printf("FAIL a buzzer is named %s, wanted buzzer\n", name);
    }
}

/* @req HW-172: a WS2812 takes one data pin and no level, and counts as the line's one LED. */
static void pixel_fields(void)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    checks++;
    if (board_io_out_parse("relay:40:1,ws2812:26:restore", entries) != 2 || entries[1].kind != BOARD_IO_OUT_PIXEL
        || entries[1].pin_count != 1 || entries[1].pins[0] != 26 || entries[1].level != 1 || entries[1].boot != BOARD_IO_OUT_BOOT_RESTORE) {
        failures++;
        printf("FAIL the WS2812 of relay:40:1,ws2812:26:restore\n");
    }
    char name[BOARD_IO_OUT_NAME];
    board_io_out_name(entries, 1, name);
    checks++;
    if (strcmp(name, "led")) {
        failures++;
        printf("FAIL a WS2812 is named %s, wanted led\n", name);
    }
}

static void names(void)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    char name[BOARD_IO_OUT_NAME];
    checks++;
    board_io_out_parse("relay:1:1,rgb:4:16:17:0,relay:2:1,relay:3:0", entries);
    const char *want[] = {"relay1", "led", "relay2", "relay3"};
    for (int entry = 0; entry < 4; entry++) {
        board_io_out_name(entries, entry, name);
        if (strcmp(name, want[entry])) {
            failures++;
            printf("FAIL name %d is %s, wanted %s\n", entry, name, want[entry]);
        }
    }
}

int main(void)
{
    expect_ok("", 0, 0);
    expect_ok("relay:40:1:restore,rgb:4:16:17:0", 2, 0);
    expect_ok("relay:0:0", 1, 0);
    expect_ok("relay:48:1:off", 1, 0);
    expect_ok("rgb:4:16:17:0:later,relay:40:1:soon", 2, 2);
    expect_ok("relay:1:1,relay:2:1,relay:3:1,relay:4:1", 4, 0);
    expect_ok("relay:1:1:ABC_9xyz", 1, 1);
    expect_ok("buzzer:48:1", 1, 0);
    expect_ok("relay:40:1,buzzer:45:0", 2, 0);
    expect_refused(NULL);
    expect_refused("buzzer:45");                                            /* a buzzer with no level */
    expect_refused("buzzer:45:2");
    expect_refused("buzzer:45:1:off");                                      /* a boot word it does not take */
    expect_refused("buzzer:45:1:on");
    expect_refused("buzzer:49:1");
    expect_refused("buzzer:045:1");
    expect_refused("buzzer:45:1,buzzer:46:1");                              /* two buzzers */
    expect_refused("buzzer:45:1,relay:45:1");                               /* its pin twice */
    expect_refused("BUZZER:45:1");
    expect_ok("ws2812:26", 1, 0);
    expect_ok("ws2812:42:on,relay:40:1", 2, 0);
    expect_ok("ws2812:0:later", 1, 1);
    expect_refused("ws2812");                                               /* a WS2812 with no pin */
    expect_refused("ws2812:");
    expect_refused("ws2812:26:1:on");                                       /* a level it does not take */
    expect_refused("ws2812:49");
    expect_refused("ws2812:026");
    expect_refused("ws2812:26,rgb:4:16:17:0");                              /* two LEDs */
    expect_refused("ws2812:26,ws2812:27");
    expect_refused("ws2812:26,relay:26:1");                                 /* its pin twice */
    expect_refused("WS2812:26");
    expect_refused("relay:1:1,relay:2:1,relay:3:1,relay:4:1,relay:5:1");   /* a fifth entry */
    expect_refused("relay:4:1,rgb:4:16:17:0");                              /* a pin twice across entries */
    expect_refused("rgb:4:4:17:0");                                         /* and within one */
    expect_refused("rgb:4:16:4:0");
    expect_refused("rgb:4:16:17:0,rgb:5:6:7:1");                            /* a second RGB LED: three PWM channels only */
    expect_refused("lamp:4:1");                                             /* an unknown kind */
    expect_refused("Relay:4:1");
    expect_refused("relay:4:5:1");                                          /* wrong pin counts */
    expect_refused("relay:1");
    expect_refused("rgb:4:16:1");
    expect_refused("rgb:4:16:17:18:1");
    expect_refused("relay:4:2");                                            /* a level that is not 0 or 1 */
    expect_refused("relay:4:");
    expect_refused("relay:04:1");                                           /* a leading zero */
    expect_refused("relay:49:1");                                           /* past GPIO 48 */
    expect_refused("relay:-1:1");
    expect_refused("relay:4x:1");
    expect_refused("relay:4:1:re-store");                                   /* a boot word with a symbol */
    expect_refused("relay:4:1:abcdefghi");                                  /* a boot word over 8 */
    expect_refused("relay:4:1:");                                           /* an empty boot word */
    expect_refused("relay:4:1:on:extra");                                   /* a field past the boot word */
    expect_refused("relay::1");                                             /* an empty token between colons */
    expect_refused("relay:4::1");
    expect_refused("relay:4:1,");                                           /* a trailing or doubled comma */
    expect_refused(",relay:4:1");
    expect_refused("relay:4:1,,relay:5:1");
    expect_refused(" relay:4:1");
    expect_refused("relay:4:1 ");
    fields();
    buzzer_fields();
    pixel_fields();
    names();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
