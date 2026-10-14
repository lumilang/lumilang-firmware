/*
 * Guided bring-up: a funnel, not a menu.
 *
 * Each stage narrows what the board could be, and the order is chosen so that
 * every stage is cheap and safe given what the ones before it established.
 * Silicon first because it costs nothing and drives no pin; then the buses
 * that can be found by looking rather than driving; then the board's identity,
 * narrowed against everything on file; and only then the panel, which is the
 * one step that drives pins on a hypothesis.
 *
 * Within a stage the rule is the same each time: measure first, ask only what
 * measurement cannot decide, then verify before moving on. A question is a
 * cost - it is a person's attention - so the questions here are the ones with
 * no instrument on the other side of them.
 *
 * And a wrong answer is a thing to fix in the session. A flipped screen is not
 * a defect report; it is four possibilities, one question, and a redraw.
 */
/* @req HW-4 begin */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_profiles.h"
#include "probe.h"

/* Every way out of a run says so and says which kind it was - the flashing
 * page waits for {"t":"done"} and has no other way to tell "refused/ran out
 * of candidates" apart from "still in progress". ok:false is not an error
 * (HW-5 refusals come through here and are answers); it means "this run
 * established no configuration", the fact a host needs to stop waiting. */
static void probe_flow_abandoned(const char *why)
{
    probe_emitf("{\"t\":\"done\",\"ok\":false,\"note\":\"%s\"}", why);
    probe_run_state_set(0);
}

static void stage(int n, const char *name, const char *doing)
{
    probe_stage_note(n);
    probe_emitf("{\"t\":\"stage\",\"n\":%d,\"of\":7,\"run\":%d,\"name\":\"%s\","
                "\"doing\":\"%s\",\"stack_free\":%u}", n, probe_run_no(), name,
                doing, (unsigned) probe_stack_headroom());
}

/* ---- 6: which way up ---------------------------------------------------- */

/*
 * Only mirrors can be wrong by this point: a wrong swap_xy puts every column
 * address past the end of the controller's window, so the panel would have
 * stayed blank and stage 5 would already have said so.
 *
 * A square in one corner resolves all four mirror combinations in a single
 * question, which a centred mark or a yes/no could not.
 */
static bool fix_orientation(const probe_board_t *b, bool *mx, bool *my)
{
    static const probe_option_t CORNERS[] = {
        {"tl", "Top-left"},
        {"tr", "Top-right"},
        {"bl", "Bottom-left"},
        {"br", "Bottom-right"},
        {"none", "I cannot see it"},
        /* Last, so every index above it is unchanged, and offered only while
         * the lamp is unknown. This stage draws on the glass and asks what is
         * there, which is a question nobody can answer on a dark panel - so
         * the standing option belongs here as much as anywhere. */
        {"backlight", "The BACKLIGHT just came on - the screen lit up"},
    };

    for (int attempt = 0; attempt < 4; attempt++) {
        /* Recomputed each time round: once the lamp is known the standing
         * option is no longer an honest one to offer, and an option that can
         * no longer do anything is worse than no option. */
        const size_t ncorners = probe_backlight_settled() ? 5 : 6;
        probe_fill(0x0000);
        probe_mark_corner(0, 0xFFFF);
        int i = probe_ask("panel.corner",
                          "A white square was drawn in the TOP-LEFT corner. "
                          "Which corner is it actually in?",
                          PROBE_UI_BUTTONS, CORNERS, ncorners, 120000);
        if (i == 5) {
            /* Volunteered, and this stage is driving the map that is up - so
             * the pins to suspect are that map's, which is the field the retry
             * already holds. */
            /* The retry puts the panel back before it returns, so the honest
             * thing is to draw the square again and ask again - the previous
             * answer was about a screen with no lamp behind it. */
            (void) probe_backlight_retry("the operator reported the backlight "
                                         "coming on during the orientation "
                                         "check", -1);
            continue;
        }
        if (i == 4 && !probe_backlight_known()) {
            /* Not volunteered - inferred. "I cannot see it" on a panel nothing
             * is lighting is a statement about the lamp, not about which way
             * up the glass is, and carrying a failed backlight verdict all the
             * way to the end of the run is what this is for. Same mechanism as
             * the volunteered answer, a different trigger. */
            if (probe_backlight_retry("the orientation check reports nothing "
                                      "visible and the backlight search had "
                                      "already failed, so that answer is about "
                                      "the lamp", -1)) {
                continue;       /* the panel is back and lit - ask again */
            }
        }
        if (i < 0 || i == 4) {
            return false;
        }
        if (i == 0) {
            /* The corner is only half of "correct": a square squashed onto
             * fewer real lines than it was drawn for - the wrong frame
             * geometry, not a mirror fault - still lands in the right corner
             * and reads as a smear or a line rather than a square. Measured:
             * a run that called orientation correct over exactly that shape,
             * because nothing here had ever asked about the shape itself. */
            static const probe_option_t SHAPE[] = {
                {"square", "Yes - a clean, evenly-sized square"},
                {"smear",  "No - it is smeared, a line, or the wrong shape"},
            };
            int shape = probe_ask("panel.shape",
                                  "Look at the square itself, not just which "
                                  "corner it is in. Is it a clean, "
                                  "evenly-sized square?",
                                  PROBE_UI_BUTTONS, SHAPE, 2, 120000);
            if (shape != 0) {
                /* A fact about the timing established earlier in the run,
                 * not about which way up the glass is - so not this stage's
                 * mirror flip to make. What is this stage's job is not
                 * calling orientation "correct" over it. */
                probe_emitf("{\"t\":\"note\",\"msg\":\"the square landed "
                            "in the right corner but was not confirmed as a "
                            "clean square - the frame geometry, not the "
                            "orientation, may still be wrong\"}");
                return false;
            }
            probe_emitf("{\"t\":\"verdict\",\"orientation\":\"correct\","
                        "\"mirror_x\":%s,\"mirror_y\":%s}",
                        *mx ? "true" : "false", *my ? "true" : "false");
            return true;
        }
        /* Whichever corner it landed in names the mirror that put it there. */
        if (i == 1 || i == 3) {
            *mx = !*mx;
        }
        if (i == 2 || i == 3) {
            *my = !*my;
        }
        probe_set_rotation(b->swap_xy, *mx, *my);
        probe_emitf("{\"t\":\"note\",\"msg\":\"corrected and redrawing\","
                    "\"mirror_x\":%s,\"mirror_y\":%s}",
                    *mx ? "true" : "false", *my ? "true" : "false");
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"orientation did not settle after three "
                "corrections - the panel may not be addressed as its native "
                "geometry\"}");
    return false;
}

/* ---- 7: where the taps land -------------------------------------------- */

/*
 * Derived, not asked. Two taps on two known corners give two correspondences,
 * and the sign and magnitude of the movement between them names the swap and
 * both mirrors - so the operator answers no questions about axes at all, which
 * is just as well, because "is Y mirrored" is not a thing anyone can see.
 */
static bool fix_touch(const probe_board_t *b, int sda, int scl)
{
    int w = probe_panel_width(), h = probe_panel_height();
    bool swap = b->swap_xy, mx = b->mirror_x, my = b->mirror_y;

    if (!probe_touch_open(sda, scl, swap, mx, my)) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no touch controller on this board's "
                    "bus - skipping\"}");
        return false;
    }

    int x1, y1, x2, y2;
    probe_fill(0x0000);
    probe_mark_corner(0, 0x07E0);
    probe_emitf("{\"t\":\"note\",\"msg\":\"tap the GREEN square (top-left)\"}");
    if (!probe_touch_wait(&x1, &y1, 60000)) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no tap seen - the controller "
                    "answered on I2C but reported no touches\"}");
        return false;
    }
    probe_emitf("{\"t\":\"tap\",\"target\":\"top-left\",\"x\":%d,\"y\":%d}", x1, y1);

    probe_fill(0x0000);
    probe_mark_corner(3, 0x001F);
    probe_emitf("{\"t\":\"note\",\"msg\":\"now tap the BLUE square (bottom-right)\"}");
    if (!probe_touch_wait(&x2, &y2, 60000)) {
        return false;
    }
    probe_emitf("{\"t\":\"tap\",\"target\":\"bottom-right\",\"x\":%d,\"y\":%d}", x2, y2);

    int dx = x2 - x1, dy = y2 - y1;
    bool nswap = swap, nmx = mx, nmy = my;

    /* Going top-left to bottom-right must move further along the panel's long
     * axis. If the reported movement is mostly along the other one, the axes
     * are swapped relative to the display. */
    if ((w > h) != (abs(dx) > abs(dy))) {
        nswap = !nswap;
        int t = dx; dx = dy; dy = t;
    }
    if (dx < 0) {
        nmx = !nmx;
    }
    if (dy < 0) {
        nmy = !nmy;
    }

    if (nswap == swap && nmx == mx && nmy == my) {
        probe_emitf("{\"t\":\"verdict\",\"touch\":\"correct\",\"note\":\"taps move "
                    "the same way the display does\"}");
        return true;
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"taps disagree with the display - "
                "re-opening touch with the transform the taps imply\","
                "\"swap_xy\":%s,\"mirror_x\":%s,\"mirror_y\":%s}",
                nswap ? "true" : "false", nmx ? "true" : "false",
                nmy ? "true" : "false");
    if (!probe_touch_open(sda, scl, nswap, nmx, nmy)) {
        return false;
    }

    probe_fill(0x0000);
    probe_mark_corner(1, 0xFFE0);
    probe_emitf("{\"t\":\"note\",\"msg\":\"check: tap the YELLOW square (top-right)\"}");
    int x3, y3;
    if (!probe_touch_wait(&x3, &y3, 60000)) {
        return false;
    }
    /* A mirror against the wrong maximum underflows and reappears as a huge
     * unsigned value - 65415 rather than -121 - which no range check written
     * in terms of the panel would catch. */
    if (x3 > w || y3 > h) {
        probe_emitf("{\"t\":\"verdict\",\"touch\":\"out-of-range\",\"x\":%d,"
                    "\"y\":%d,\"note\":\"a coordinate outside the panel means the "
                    "transform is being applied against the wrong maxima, not "
                    "that the tap was wrong\"}", x3, y3);
        return false;
    }
    bool ok = (x3 > w / 2) && (y3 < h / 2);
    probe_emitf("{\"t\":\"verdict\",\"touch\":\"%s\",\"x\":%d,\"y\":%d,"
                "\"swap_xy\":%s,\"mirror_x\":%s,\"mirror_y\":%s}",
                ok ? "corrected" : "still-wrong", x3, y3,
                nswap ? "true" : "false", nmx ? "true" : "false",
                nmy ? "true" : "false");
    return ok;
}

/* ---- the funnel --------------------------------------------------------- */

/* Stages 1 to 3: everything that can be established by measuring and looking
 * up, and nothing that drives a pin or asks a question.
 *
 * Kept as its own function because it is the part that is safe to print to
 * nobody. The boot report is exactly this, and so is the opening of every
 * guided run - the same lines, in the same order, whether a page is listening
 * or not. Running it twice costs an I2C sweep and a pin sweep and drives
 * nothing, which is a smaller price than a transcript that starts in the
 * middle. */
static void flow_report(void)
{
    stage(1, "silicon", "what the chip says about itself - costs nothing, drives nothing");
    probe_report_board();
    probe_report_efuse();

    stage(2, "wiring", "which pins are already spoken for, and which buses are idling");
    int hits = probe_scan_i2c();
    if (hits == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no I2C answered. A resistive panel "
                    "on SPI looks exactly like this, so it is not evidence of "
                    "nothing being there.\"}");
    }

    stage(3, "identity", "narrowing against every board on file");
    /* Matching on the touch bus alone misses a board with resistive touch
     * (e.g. the 2.4" board: XPT2046 on SPI, no I2C part anywhere) - it needs
     * a device to have answered. So the measured pin inventory is always
     * matched too, deliberately with weaker conclusions - see
     * probe_match_boards_by_pins() - rather than skip a board that never had
     * an I2C answer to match on. */
    int sda, scl;
    if (probe_last_i2c_bus(&sda, &scl)) {
        probe_match_boards(sda, scl);
    } else {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no I2C device answered, so there is "
                    "no touch bus to match on - which is what a board with "
                    "resistive touch looks like, not a board with nothing on "
                    "it. Matching on the measured pins instead.\"}");
    }
    probe_match_boards_by_pins();
}

/* What boot runs: stops where the next step would be a question, because at
 * boot there is nobody to ask - the flashing page doesn't have the port yet,
 * and a run blocked on an unseen question is what "run didn't work" was.
 * @req HW-3 */
void probe_boot_report(void)
{
    flow_report();
    probe_emitf("{\"t\":\"note\",\"msg\":\"that is everything this board can "
                "establish without driving a pin or asking a question. The rest "
                "of the bring-up does both, so it waits to be asked for: send "
                "run. The flashing page sends it for you.\"}");
    probe_state_report();
}

/* @req HW-4. The map as this run established it, which is what the config
 * lines and NVS carry: the lamp the search measured, pin and level, rather
 * than the map's guess with active-high assumed (probe_panel_up_candidate
 * zeroes backlight_active_low), and an i80 bus whose halves the rescue
 * exchanged written in the order that drew. */
static const probe_board_t *as_established(const probe_board_t *b)
{
    static probe_board_t e;
    e = *b;
    int pin = -1, level = 1;
    if (probe_backlight_verdict(&pin, &level)) {
        int slot = probe_backlight_slot(b);
        if (e.sig[slot] != pin || e.backlight_active_low != !level) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight stored is "
                        "the one this run measured - GPIO %d, active %s - not "
                        "the map's GPIO %d, active %s\"}", pin,
                        level ? "high" : "low", e.sig[slot],
                        e.backlight_active_low ? "low" : "high");
        }
        e.sig[slot] = pin;
        e.backlight_active_low = !level;
    }
    if (b->bus == BUS_I80 && b->data_width == 16 && probe_panel_halves_swapped()) {
        for (int i = 0; i < 16; i++) {
            e.data[i] = b->data[i ^ 8];
        }
    }
    return &e;
}

/* @req HW-83. The held rail and the map's power enable, which the page writes as pwr=. */
static void emit_power_config(void)
{
    char power[20];
    if (probe_power_enables(power, sizeof power) && power[0]) {
        probe_emitf("{\"t\":\"config\",\"power\":\"%s\"}", power);
    }
}

static void emit_panel_config(const probe_board_t *b, bool mx, bool my)
{
    /* Everything probe_handoff_write() stores is here too: the page keeps a
     * copy for a board that is later erased, and a field missing from it is
     * one that copy silently loses - backlight polarity turns a working panel
     * dark.
     * @req WEB-3 */
    int gx, gy;
    probe_refine_gap(&gx, &gy);
    probe_emitf("{\"t\":\"config\",\"panel\":{\"swap_xy\":%s,\"mirror_x\":%s,"
                "\"mirror_y\":%s,\"bgr\":%s,\"swap_bytes\":%s,"
                "\"bl_low\":%s,\"invert\":false,\"gap_x\":%d,\"gap_y\":%d,"
                "\"diagonal_mm\":%d}}",
                b->swap_xy ? "true" : "false", mx ? "true" : "false",
                my ? "true" : "false", probe_panel_bgr() ? "true" : "false",
                probe_panel_swap_bytes() ? "true" : "false",
                b->backlight_active_low ? "true" : "false", gx, gy,
                probe_file_for(b)->diagonal_mm);
    emit_power_config();   /* @req HW-83 */
}

/* The touch this run found: an I2C bus, an XPT2046 on SPI (HW-87), or none. */
static void emit_touch_config(void)
{
    int sda, scl;
    const probe_xpt2046_t *resistive = probe_xpt2046_result();
    if (probe_last_i2c_bus(&sda, &scl)) {
        probe_emitf("{\"t\":\"config\",\"touch\":{\"sda\":%d,\"scl\":%d,"
                    "\"controller\":\"%s\"}}",
                    sda, scl, probe_last_i2c_chip());
    } else if (resistive->found) {   /* @req HW-87 */
        char calibration[80] = "null";
        if (resistive->fitted) {
            snprintf(calibration, sizeof calibration, "{\"x0\":%d,\"x1\":%d,\"y0\":%d,\"y1\":%d,\"swap\":%d}",
                     resistive->fit.x0, resistive->fit.x1, resistive->fit.y0, resistive->fit.y1, resistive->fit.swap);
        }
        probe_emitf("{\"t\":\"config\",\"touch\":{\"controller\":\"XPT2046\",\"bus\":\"spi\",\"cs\":%d,"
                    "\"miso\":%d,\"int\":%d,\"calibration\":%s}}",
                    resistive->chip_select, resistive->data_in, resistive->interrupt, calibration);
    } else {
        probe_emitf("{\"t\":\"config\",\"touch\":null}");
    }
}

/* Stages 4 and 5: a map that draws, its colour and geometry, and the second
 * pass when the lamp turned out to be the last thing found. NULL having
 * said why the run ends with nothing to hand on. */
static const probe_board_t *flow_panel(void)
{
    stage(4, "panel", "the first step that drives pins - working out which map "
                      "fits, rather than being told");
    /* Deliberately not "which of our boards is this?". A probe that is told
     * the answer is not probing, and the boards on file are in the same
     * candidate pool as the 152 harvested ones - better evidence, not
     * privileged evidence. */
    if (!probe_discover() || !probe_panel_board()) {
        probe_flow_abandoned("the panel stage ended without a pin map that "
                             "drew, so there is no configuration to hand on");
        return NULL;
    }
    const probe_board_t *b = probe_panel_board();

    stage(5, "colour", "pixels are landing, so every remaining fault is on a "
                       "short list - testing them rather than reporting one");
    /* Once, and only once. If the colour test finds a uniformly white panel
     * and the lamp was the last thing discovered, then what was established
     * in stage 4 was that the backlight works - not that the pin map does.
     * Every map tried before the lamp came on was judged on a dark screen, so
     * the honest thing is to go back and try them again now there is
     * something to see. A second white after that is a real answer about the
     * bus, and is reported rather than looped on. */
    if (probe_refine()) {
        stage(4, "panel", "the lamp turned out to be the last thing that "
                          "changed, so the pin maps were never really judged - "
                          "going back over them with the panel lit");
        if (!probe_discover() || !probe_panel_board()) {
            probe_flow_abandoned("the second pass over the pin maps ended "
                                 "without one that drew");
            return NULL;
        }
        b = probe_panel_board();
        stage(5, "colour", "second pass, this time on a lit panel");
        probe_refine();
    }
    /* A correction's rebuild can fail and leave nothing up. Orientation and
     * touch draw on the panel, and a configuration nobody saw come back is
     * not one to hand on. */
    if (!probe_panel_board()) {
        probe_flow_abandoned("the panel did not come back up after a "
                             "correction, so there is no configuration this "
                             "run saw working to hand on");
        return NULL;
    }
    return b;
}

void probe_flow_run(void)
{
    probe_run_state_set(1);
    flow_report();

    const probe_board_t *b = flow_panel();
    if (!b) {
        return;
    }

    stage(6, "orientation", "which way up - correcting it here rather than reporting it");
    int sda, scl;
    bool mx = b->mirror_x, my = b->mirror_y;
    fix_orientation(b, &mx, &my);

    stage(7, "touch", "deriving the tap transform instead of asking for it");
    if (probe_last_i2c_bus(&sda, &scl)) {
        fix_touch(b, sda, scl);
    } else {
        /* @req HW-87: resistive touch has no I2C part; the panel's own SPI bus is where it usually sits. */
        const xpt2046_frame_t frame = {b->width, b->height, b->swap_xy, mx, my};
        probe_xpt2046_fallback(&frame);
    }

    /* Everything this run established, in one place - not scattered across
     * the log as each stage finished (a pin map here, a colour order two
     * hundred lines later, a rotation at the end) for someone to go
     * collecting. Once, in the order a board file is written in. */
    probe_emitf("{\"t\":\"done\",\"ok\":true,\"run\":%d,\"note\":\"bring-up "
                "complete - the full configuration follows\"}", probe_run_no());
    b = as_established(b);
    probe_run_state_set(0);

    const char *bus = (b->bus == BUS_SPI) ? "spi"
                    : (b->bus == BUS_I80) ? "i80" : "rgb";
    probe_emitf("{\"t\":\"config\",\"id\":\"%s\",\"controller\":\"%s\","
                "\"bus\":\"%s\",\"width\":%d,\"height\":%d}",
                b->id, b->controller, bus, b->width, b->height);

    if (b->bus == BUS_SPI) {
        probe_emitf("{\"t\":\"config\",\"pins\":{\"sck\":%d,\"mosi\":%d,"
                    "\"miso\":%d,\"cs\":%d,\"dc\":%d,\"rst\":%d,"
                    "\"backlight\":%d,\"busy\":%d}}",
                    b->sig[0], b->sig[1], b->sig[2], b->sig[3],
                    b->sig[4], b->sig[5], b->sig[6], b->sig[7]);
    } else {
        char d[128] = "";
        for (int i = 0; i < b->data_width && strlen(d) < sizeof(d) - 8; i++) {
            char one[8];
            snprintf(one, sizeof(one), "%s%d", i ? "," : "", b->data[i]);
            strlcat(d, one, sizeof(d));
        }
        /* The signal slots are packed per bus and the roles are not the same
         * ones. An rgb map's five are DE, vsync, hsync, pclk and the backlight;
         * printing them under an i80 map's names put the backlight two slots
         * off its real pin and called the pixel clock "cs". Every field was
         * present and every one of them was a different pin's number, which is
         * the worst shape a handover can take - the receiver cannot tell. */
        if (b->bus == BUS_RGB) {
            int ip[3];
            probe_panel_init_spi(ip);            /* -1s when none was sent */
            probe_emitf("{\"t\":\"config\",\"pins\":{\"de\":%d,"
                        "\"vsync\":%d,\"hsync\":%d,\"pclk\":%d,"
                        "\"backlight\":%d,\"data_width\":%d,\"data\":[%s],"
                        "\"init_spi\":[%d,%d,%d]}}",
                        b->sig[0], b->sig[1], b->sig[2], b->sig[3],
                        b->sig[4], b->data_width, d, ip[0], ip[1], ip[2]);
            /* And the timing, which on this bus is not a detail of the driver -
             * it IS the driver. Nothing on the far end holds the geometry
             * between boots, so a panel that comes up on a
             * generated default where this run needed a corrected one shows
             * precisely the fault the correction removed. @req WEB-3 */
            pl_rgb_timing_t t;
            if (probe_panel_rgb_used(&t)) {
                probe_emitf("{\"t\":\"config\",\"rgb\":{\"pclk_hz\":%d,"
                            "\"hpw\":%d,\"hbp\":%d,\"hfp\":%d,\"vpw\":%d,"
                            "\"vbp\":%d,\"vfp\":%d,\"hsync_idle_low\":%s,"
                            "\"vsync_idle_low\":%s,\"de_idle_high\":%s,"
                            "\"pclk_neg\":%s}}",
                            t.pclk_hz, t.hsync_pulse_width, t.hsync_back_porch,
                            t.hsync_front_porch, t.vsync_pulse_width,
                            t.vsync_back_porch, t.vsync_front_porch,
                            t.hsync_idle_low ? "true" : "false",
                            t.vsync_idle_low ? "true" : "false",
                            t.de_idle_high ? "true" : "false",
                            t.pclk_active_neg ? "true" : "false");
            }
        } else {
            probe_emitf("{\"t\":\"config\",\"pins\":{\"wr\":%d,\"rd\":%d,"
                        "\"dc\":%d,\"cs\":%d,\"rst\":%d,\"backlight\":%d,"
                        "\"data_width\":%d,\"data\":[%s]}}",
                        b->sig[0], b->sig[1], b->sig[2], b->sig[3],
                        b->sig[4], b->sig[5], b->data_width, d);
        }
    }

    emit_panel_config(b, mx, my);

    int tsda = -1, tscl = -1;
    probe_last_i2c_bus(&tsda, &tscl);
    emit_touch_config();

    probe_emitf("{\"t\":\"note\",\"msg\":\"the config lines above are the whole "
                "result of this run - pin map, panel settings and touch. Every "
                "value in them was established on this board, not read from a "
                "list.\"}");

    /* And the same thing where software can pick it up. Retyping sixteen data
     * pins by hand is a transfer with a known failure rate. */
    if (probe_handoff_write(b, probe_panel_bgr(), probe_panel_swap_bytes(),
                            false, mx, my, tsda, tscl)) {
        /* @req WEB-3. The page flashes the panel without touching NVS
         * (Update firmware), so this copy is what the panel boots on. */
        probe_emitf("{\"t\":\"handoff\",\"stored\":true,\"ns\":\"panelcfg\","
                    "\"note\":\"saved to this board's NVS, in the keys the "
                    "panel application reads. Flash the panel with Update "
                    "firmware (it writes no NVS) and it boots configured.\"}");
        probe_xpt2046_handoff();   /* @req HW-87: after the write above, which erases panelcfg */
    }
}
/* @req end */
