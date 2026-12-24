#pragma once
/*
 * What a panel says about its power: the retained `up/power` report, the `sleeping` status and when the battery
 * is due. Pure logic, no IDF: the publisher is passed in (cap_mqtt_publish has this shape).
 * @req DEV-38 @req PWR-4 @req PWR-7 @req PWR-8 @req PWR-9
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "power_state.h"

/* Whether this image reads a charger (a PMIC, a charger chip or its status pin): `chg`, `ext` and `fault` on up/power. @req PWR-12 @req PWR-13 @req PWR-14 */
#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "sdkconfig.h"
#define POWER_CHARGER CONFIG_PANEL_POWER_CHARGER
#else
#define POWER_CHARGER 1
#endif

/* @req PWR-14. What the charging and external facts say together; NONE: neither is known. */
typedef enum {
    POWER_CHARGE_NONE, POWER_CHARGE_BATTERY, POWER_CHARGE_CHARGING, POWER_CHARGE_FULL,
    POWER_CHARGE_IDLE,       /* not charging, and nothing says whether external power is in */
    POWER_CHARGE_EXTERNAL,   /* external power is in, and nothing says what the charger does */
    POWER_CHARGE_FAULT,
    POWER_CHARGE_COUNT
} power_charge_t;

/* Each fact 1 holds, 0 does not, -1 unknown. */
power_charge_t power_charge_state(int charging, int external, int fault);
/* g.batt.state (0 unknown, 1 on battery, 2 charging, 3 full on external power, 4 external power, charge unknown); `otherwise`
 * with nothing known. */
uint8_t power_charge_glass_state(power_charge_t charge, uint8_t otherwise);

#define POWER_REPORT_JSON_MAX 896
#define POWER_DRAWS_MAX 4         /* the first draws of a wake are reported; the rest are counted */
#define POWER_LEASE_NAMES_MAX 64
#define POWER_BATTERY_HYSTERESIS 3

typedef bool (*power_publish_function)(const char *leaf, const char *bytes, size_t length, int qos, bool retain);

typedef struct {
    uint32_t wifi_ms;
    uint32_t broker_ms;
    uint32_t render_ms;
    uint32_t total_ms;
    uint32_t radio_ms;   /* from the wake's start; 0 where not seen: the station started, */
    uint32_t association_ms;   /* associated (the 4-way handshake included, inferred from the event order), */
    uint32_t acknowledged_ms;     /* and the DHCP server acknowledged (the address check runs from here to `wifi`) */
} power_timings_t;

/* One frame LVGL offered the controller: `kind` NONE is a frame the glass already showed, dropped unsent. */
typedef struct {
    uint32_t hash;
    uint32_t at_ms;         /* from the wake's start */
    uint32_t duration_ms;   /* send to settled; 0 for a dropped frame */
    power_refresh_t kind;
} power_draw_t;

/* The first POWER_DRAWS_MAX draws of a wake, and how many there were. The LVGL task begins one, the esp_timer task ends it. */
typedef struct {
    power_draw_t entries[POWER_DRAWS_MAX];
    uint32_t total;
    volatile int open;   /* the entry still being sent, or -1 */
} power_draws_t;

void power_draws_begin(power_draws_t *draws, uint32_t hash, uint32_t at_ms, power_refresh_t kind);
/* The frame in flight settled. */
void power_draws_end(power_draws_t *draws, uint32_t now_ms);

typedef struct {
    power_mode_t mode;
    power_wake_t wake;
    uint32_t interval_seconds;
    uint32_t sequence;
    uint32_t config_revision;
    uint32_t revision_seen;
    bool update_refused;   /* the cell was below the rest floor: no update check or download this wake */
    uint64_t document_hash, state_hash;   /* what the glass was built from; 0 until one is known */
    uint8_t failures;
    power_timings_t timings;
    bool has_battery;
    uint16_t battery_millivolts;
    uint8_t battery_percent;
    int8_t charging;   /* 1, 0, or -1 where nothing reads it: then absent, as `external`; both only with POWER_CHARGER */
    int8_t external;   /* power on the board's input, from any charger part */
    int8_t fault;      /* the charger reports one; -1 also for a charger that cannot tell */
    bool has_current;   /* the pack's current is known: `ma` (PWR-8) */
    int32_t battery_milliamperes;   /* charging positive */
    uint32_t boot_ms;   /* the timer's reading when the wake began: the part of the boot after the second-stage bootloader; 0 is absent */
    const power_draws_t *draws;   /* NULL or empty is absent */
    const char *lease;    /* power_lease_names() text of the leases held past 60 s; NULL or empty is absent */
    const char *wake_source;    /* the declared source that woke the panel; NULL is absent */
    const char *wake_allowed;   /* the sources the next sleep arms, comma-separated; NULL is absent, "" none */
} power_report_t;

/* The leases in `leases` by name, joined with '+'; false (and empty) when they do not fit `size`. */
bool power_lease_names(uint32_t leases, char *out, size_t size);

/* False when it does not fit `size`; nothing is half written then. Never carries a credential. */
bool power_report_json(const power_report_t *report, char *out, size_t size);
/* Retained, QoS 1, on `power`. */
bool power_report_publish(const power_report_t *report, power_publish_function publish);
/* Retained `sleeping` on `status`, sent before the clean disconnect that suppresses the last will. */
bool power_status_sleeping(power_publish_function publish);

typedef enum { POWER_BAND_OK, POWER_BAND_LOW, POWER_BAND_CRITICAL } power_band_t;

/* The band a reading is in; entering is at the threshold, leaving needs POWER_BATTERY_HYSTERESIS points more. */
power_band_t power_battery_band(power_band_t previous, uint8_t percent, uint8_t low_percent, uint8_t critical_percent);
/* One call per check-in, battery sampled or not: true on every `every`th, and at once when the band changed. Counts in
 * the record, so a static screen still reports. */
bool power_battery_report_due(power_record_t *record, uint32_t every, power_band_t band);

#define POWER_AWAKE_SPACING_MS 10000     /* never two reports closer than this */
#define POWER_AWAKE_AGREEMENT_MS 10000   /* a new sign of the current holds this long before it is news */
#define POWER_AWAKE_PERIOD_MS 60000      /* a drift waits this long */
#define POWER_AWAKE_CURRENT_PERCENT 20   /* a drift in `ma` this large, of the last one sent, */
#define POWER_AWAKE_CURRENT_FLOOR_MILLIAMPERES 10   /* and at least this: near zero, 20 % is a count of noise */

/* What a panel that stays awake last put on up/power, and a sign of the current still waiting out its agreement. */
typedef struct {
    bool sent;
    bool has_battery;
    uint8_t percent;
    uint8_t band;
    int8_t sign;
    int8_t pending_sign;
    uint8_t charge;   /* power_charge_t */
    int32_t milliamperes;
    uint32_t sent_ms;
    uint32_t pending_since_ms;
} power_awake_t;

/* Whether `reading` (in `band`) is news against what `awake` last sent, at `now_ms`: the first one; the reading
 * appearing or lost, the band, a charger's fact, or the current's sign after its agreement, each at once; a drift of `ma` or `pct` once
 * a period. Never within POWER_AWAKE_SPACING_MS of the last. */
bool power_awake_due(power_awake_t *awake, const power_report_t *reading, power_band_t band, uint32_t now_ms);
/* `reading` went out at `now_ms`. */
void power_awake_sent(power_awake_t *awake, const power_report_t *reading, power_band_t band, uint32_t now_ms);
