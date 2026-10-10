/* @req HW-34
 * `fingerprint [silicon|pins|decay|i2c|all|collect [order=down]]`: one record v1 line (probe/FINGERPRINT.md §1).
 * silicon is step 1 alone; pins adds the inventory; decay (the quick sweep, ~0.3 s) and i2c add theirs on top of
 * pins. collect is for the library: pins, the full sweep (~7 s) and the quick one on the same boot, one record
 * holding both, the raw scan as fpscan lines. The slow sections stay in every later record of the session, so a
 * page following the stop rule (pins, then decay, then i2c) always holds the whole record. */
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"

#include "bfp_esp.h"
#include "board_profiles.h"
#include "probe.h"

typedef enum { LUMIP_SILICON, LUMIP_PINS, LUMIP_DECAY, LUMIP_I2C, LUMIP_ALL, LUMIP_COLLECT } lumip_level_t;

/* The session's decay and i2c sections; heap, made on first use. */
static bfp_record_t *s_session;

typedef struct {
    bfp_decay_obs_t obs[BFP_GPIO_LIMIT];
    int n;
} decay_acc_t;

static void on_decay_pin(void *ctx, const bfp_decay_obs_t *o)
{
    decay_acc_t *a = ctx;
    if (a->n < BFP_GPIO_LIMIT) {
        a->obs[a->n++] = *o;
    }
}

/* One sweep's classes into the record, judged against this run's own medians. The quick sweep leaves out the pins the
 * inventory found held: their class follows from the pin class. */
static bool sweep_classes(bfp_record_t *r, bool quick, bool down, int sid, int *temp)
{
    decay_acc_t *a = calloc(1, sizeof(*a));
    const char **state = calloc(49, sizeof(*state));
    if (!a || !state) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"fingerprint: no memory for the decay sweep\"}");
        free(a);
        free(state);
        return false;
    }
    for (int g = 0; g < 49 && g < BFP_GPIO_LIMIT; g++) {
        char c = r->pins[g].cls;
        bool skip = !c || c == 'R' || c == 'B' || (quick && (c == 'H' || c == 'L'));
        state[g] = skip ? NULL : probe_pin_word(c);
    }
    probe_decay_opts_t o = {.only_gpio = -1, .descending = down, .on_pin = on_decay_pin, .ctx = a,
                            .quick = quick, .sid = sid, .temp_dc = temp};
    probe_pins_decay_sweep(state, &o);
    bool ok = bfp_decay_classes(r, a->obs, a->n, quick);
    if (!ok) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: fewer than %d pins measured, no %s decay\"}",
                    BFP_DECAY_MIN_PINS, quick ? "quick" : "full");
    }
    free(a);
    free(state);
    return ok;
}

static int s_sid;   /* one per collect on this boot: the fpscan lines and the record that names them */

/* Step 3. decay is the quick sweep, for matching; collect adds the full one first, then the quick one beside it, so
 * the two see the same boot and the same die temperature. */
static void collect_decay(bfp_record_t *r, bool full, bool down)
{
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: no decay while a panel is "
                    "driven - run: panel off\"}");
        return;
    }
    int sid = full ? ++s_sid : 0, t_full = BFP_TEMP_NONE, t_quick = BFP_TEMP_NONE;
    bool have_full = full && sweep_classes(r, false, down, sid, &t_full);
    bool have_quick = sweep_classes(r, true, down, sid, &t_quick);
    if (have_full) {
        r->temp_dc = t_full;
    }
    if (have_quick) {
        *(have_full ? &r->temp_dc_quick : &r->temp_dc) = t_quick;
    }
    r->scan = full && (have_full || have_quick) ? sid : 0;
}

/* An I2C device's ID register (§1.4), where a part we know answered. */
static void read_id(int sda, int scl, uint8_t addr, char out[8])
{
    static const struct { uint8_t addr, reg[2], reg_n, n; bool text; } ID[] = {
        {0x5D, {0x81, 0x40}, 2, 4, true},    /* GT911 product id "911" */
        {0x14, {0x81, 0x40}, 2, 4, true},
        {0x38, {0xA8}, 1, 1, false},         /* FT6x36 vendor id */
        {0x15, {0xA7}, 1, 1, false},         /* CST816 chip id */
    };
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(ID) / sizeof(ID[0]); i++) {
        if (ID[i].addr != addr) {
            continue;
        }
        i2c_master_bus_config_t bc = {.i2c_port = -1, .sda_io_num = sda, .scl_io_num = scl,
                                      .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                      .flags.enable_internal_pullup = true};
        i2c_master_bus_handle_t bus;
        if (i2c_new_master_bus(&bc, &bus) != ESP_OK) {
            return;
        }
        i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr,
                                  .scl_speed_hz = 100000};
        i2c_master_dev_handle_t dev;
        uint8_t b[4] = {0};
        if (i2c_master_bus_add_device(bus, &dc, &dev) == ESP_OK) {
            if (i2c_master_transmit_receive(dev, ID[i].reg, ID[i].reg_n, b, ID[i].n, 100) == ESP_OK) {
                if (ID[i].text) {
                    int k = 0;
                    for (; k < 4 && b[k] >= 0x20 && b[k] < 0x7f && b[k] != '"' && b[k] != '\\'; k++) {
                        out[k] = (char) b[k];
                    }
                    out[k] = '\0';
                } else {
                    snprintf(out, 8, "%02x", b[0]);
                }
            }
            i2c_master_bus_rm_device(dev);
        }
        i2c_del_master_bus(bus);
        probe_release_one(scl);
        probe_release_one(sda);
        return;
    }
}

typedef struct {
    int sda, scl;
} pair_t;

static bool usable_pair(const bfp_record_t *r, int sda, int scl)
{
    if (sda < 0 || scl < 0 || sda == scl || sda >= BFP_GPIO_LIMIT || scl >= BFP_GPIO_LIMIT) {
        return false;
    }
    char a = r->pins[sda].cls, b = r->pins[scl].cls;   /* the idle gate: free or held high */
    return (a == 'F' || a == 'H') && (b == 'F' || b == 'H');
}

/* The touch buses the board files name, then the corpus's for this chip, once each. */
static int candidate_pairs(const bfp_record_t *r, pair_t *out, int max)
{
    const char *chip = bfp_chip_name(r->chip);
    int n = 0;
    for (size_t i = 0; i < PROBE_BOARD_COUNT + PROBE_REF_COUNT && n < max; i++) {
        bool file = i < PROBE_BOARD_COUNT;
        const probe_ref_board_t *f = file ? NULL : &PROBE_REF[i - PROBE_BOARD_COUNT];
        if (f && (!chip || strcmp(f->mcu, chip))) {
            continue;
        }
        pair_t p = file ? (pair_t) {PROBE_BOARDS[i].touch[0], PROBE_BOARDS[i].touch[1]} : (pair_t) {f->sda, f->scl};
        bool dup = false;
        for (int k = 0; k < n; k++) {
            dup |= out[k].sda == p.sda && out[k].scl == p.scl;
        }
        if (!dup && usable_pair(r, p.sda, p.scl)) {
            out[n++] = p;
        }
    }
    return n;
}

/* One pair: its entry with ID registers read where a known part answered; false if unusable. */
static bool scan_pair(bfp_record_t *r, pair_t p, bool *answered)
{
    uint8_t addr[BFP_I2C_ADDRS];
    char id[BFP_I2C_ADDRS][8];
    int got = probe_scan_i2c_pins_collect(p.sda, p.scl, addr, BFP_I2C_ADDRS);
    if (got < 0) {
        return false;
    }
    got = got > BFP_I2C_ADDRS ? BFP_I2C_ADDRS : got;
    for (int i = 0; i < got; i++) {
        read_id(p.sda, p.scl, addr[i], id[i]);
    }
    *answered = got > 0;
    return got == 0 || bfp_add_i2c(r, p.sda, p.scl, addr, (const char (*)[8]) id, got, false);
}

/* Step 4, gated (§1.4): pairs that answered go in first, empty ones fill the room left. */
static void collect_i2c(bfp_record_t *r)
{
    if (probe_panel_is_up() || probe_safe_mode()) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: no I2C scan while a panel is "
                    "driven or in safe mode\"}");
        return;
    }
    pair_t pair[PROBE_BOARD_COUNT + PROBE_REF_COUNT], empty[PROBE_BOARD_COUNT + PROBE_REF_COUNT];
    int n = candidate_pairs(r, pair, PROBE_BOARD_COUNT + PROBE_REF_COUNT), n_empty = 0, dropped = 0;
    r->have_i2c = true;
    for (int k = 0; k < n; k++) {
        bool answered = false;
        if (!scan_pair(r, pair[k], &answered)) {
            dropped += answered;
        } else if (!answered) {
            empty[n_empty++] = pair[k];
        }
    }
    for (int k = 0; k < n_empty; k++) {
        dropped += !bfp_add_i2c(r, empty[k].sda, empty[k].scl, NULL, NULL, 0, false);
    }
    if (dropped) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: %d scanned I2C pairs left out, "
                    "the record holds %d\"}", dropped, BFP_I2C_MAX);
    }
}

static bool level_of(const char *what, lumip_level_t *out)
{
    static const char *const NAME[] = {"silicon", "pins", "decay", "i2c", "all", "collect"};
    if (!what || !*what) {
        *out = LUMIP_PINS;
        return true;
    }
    for (int i = 0; i <= LUMIP_COLLECT; i++) {
        size_t n = strlen(NAME[i]);
        if (!strncmp(what, NAME[i], n) && (!what[n] || (i == LUMIP_COLLECT && what[n] == ' '))) {
            *out = (lumip_level_t) i;
            return true;
        }
    }
    return false;
}

/* The decay group of a record, as one: the sections, their mode, temperatures and scan id travel together. */
static void copy_decay(bfp_record_t *to, const bfp_record_t *from)
{
    memcpy(to->decay, from->decay, sizeof(to->decay));
    memcpy(to->decay_quick, from->decay_quick, sizeof(to->decay_quick));
    to->have_decay = from->have_decay;
    to->have_decay_quick = from->have_decay_quick;
    to->decay_is_quick = from->decay_is_quick;
    to->temp_dc = from->temp_dc;
    to->temp_dc_quick = from->temp_dc_quick;
    to->scan = from->scan;
}

/* This session's decay and i2c: collected now when asked for, else carried from earlier. */
static void session_sections(bfp_record_t *r, lumip_level_t lv, bool down)
{
    if (lv == LUMIP_DECAY || lv == LUMIP_ALL || lv == LUMIP_COLLECT) {
        collect_decay(r, lv == LUMIP_COLLECT, down);
    }
    if (r->have_decay) {
        copy_decay(s_session, r);
    } else {   /* not asked for, or refused (a panel is driven): the session's own, if any */
        copy_decay(r, s_session);
    }
    if (lv == LUMIP_I2C || lv == LUMIP_ALL) {
        collect_i2c(r);
    }
    if (r->have_i2c) {
        memcpy(s_session->i2c, r->i2c, sizeof(r->i2c));
        s_session->n_i2c = r->n_i2c;
        s_session->have_i2c = true;
    } else {
        memcpy(r->i2c, s_session->i2c, sizeof(r->i2c));
        r->n_i2c = s_session->n_i2c;
        r->have_i2c = s_session->have_i2c;
    }
}

/* The line, within the budget: empty I2C pairs are shed last-first, and say so. */
static void emit_record(bfp_record_t *r, char *line)
{
    int len = bfp_format(r, line, BFP_RECORD_MAX + 1), cut = 0;
    while (len < 0 && r->n_i2c > 0) {
        r->n_i2c--;
        cut++;
        len = bfp_format(r, line, BFP_RECORD_MAX + 1);
    }
    if (len < 0 && r->have_decay_quick) {   /* the quick classes repeat the full ones' pins: the cheapest to shed */
        r->have_decay_quick = false;
        len = bfp_format(r, line, BFP_RECORD_MAX + 1);
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: decay_quick left out to fit %d bytes\"}", BFP_RECORD_MAX);
    }
    if (len < 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"fingerprint: no record - over %d bytes, or the "
                    "chip or flash size unread\"}", BFP_RECORD_MAX);
        return;
    }
    if (cut) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fingerprint: %d I2C pairs left out to fit %d "
                    "bytes\"}", cut, BFP_RECORD_MAX);
    }
    probe_emit_line(line);
}

void probe_fingerprint(const char *what)
{
    lumip_level_t lv;
    if (!level_of(what, &lv)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: fingerprint [silicon|pins|decay|i2c|all|collect [order=down]]\"}");
        return;
    }
    bfp_record_t *r = malloc(sizeof(*r));
    char *line = malloc(BFP_RECORD_MAX + 1);
    if (!s_session) {
        s_session = calloc(1, sizeof(*s_session));
    }
    if (r && line && s_session) {
        bfp_esp_silicon(r, "probe");
        r->con_u0 = probe_console_uart0_input_seen();
        r->con_usj = probe_console_usj_input_seen();
        if (lv >= LUMIP_PINS) {
            bfp_collect_pins(r, probe_pin_hal(), 0, probe_panel_is_up());
            session_sections(r, lv, what && strstr(what, "order=down"));
        }
        emit_record(r, line);
    } else {
        probe_emitf("{\"t\":\"err\",\"msg\":\"fingerprint: no memory for the record\"}");
    }
    free(line);
    free(r);
}
