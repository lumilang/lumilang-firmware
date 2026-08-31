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

static void stage(int n, const char *name, const char *doing)
{
    probe_emitf("{\"t\":\"stage\",\"n\":%d,\"of\":7,\"name\":\"%s\",\"doing\":\"%s\"}",
                n, name, doing);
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
    };

    for (int attempt = 0; attempt < 3; attempt++) {
        probe_fill(0x0000);
        probe_mark_corner(0, 0xFFFF);
        int i = probe_ask("panel.corner",
                          "A white square was drawn in the TOP-LEFT corner. "
                          "Which corner is it actually in?",
                          PROBE_UI_BUTTONS, CORNERS, 5, 120000);
        if (i < 0 || i == 4) {
            return false;
        }
        if (i == 0) {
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
static bool fix_touch(const probe_board_t *b)
{
    int w = probe_panel_width(), h = probe_panel_height();
    bool swap = b->swap_xy, mx = b->mirror_x, my = b->mirror_y;

    if (!probe_touch_open(swap, mx, my)) {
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
    if (!probe_touch_open(nswap, nmx, nmy)) {
        return false;
    }

    probe_fill(0x0000);
    probe_mark_corner(1, 0xFFE0);
    probe_emitf("{\"t\":\"note\",\"msg\":\"check: tap the YELLOW square (top-right)\"}");
    int x3, y3;
    if (!probe_touch_wait(&x3, &y3, 60000)) {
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

void probe_flow_run(void)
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
    int sda, scl;
    if (probe_last_i2c_bus(&sda, &scl)) {
        probe_match_boards(sda, scl);
    } else {
        probe_emitf("{\"t\":\"note\",\"msg\":\"nothing to match on yet - identity "
                    "will come from the panel instead\"}");
    }

    stage(4, "panel", "the first step that drives pins, so the only one that asks first");
    probe_option_t opts[PROBE_BOARD_COUNT + 1];
    const probe_board_t *cand[PROBE_BOARD_COUNT];
    size_t n = 0;
    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        if (probe_pins_known(&PROBE_BOARDS[i])) {
            cand[n] = &PROBE_BOARDS[i];
            opts[n].value = PROBE_BOARDS[i].id;
            opts[n].label = PROBE_BOARDS[i].name;
            n++;
        }
    }
    if (n == 0) {
        /* No board file fits, which is the interesting case rather than the
         * end of the road: fall through to working it out from the corpus. */
        probe_emitf("{\"t\":\"note\",\"msg\":\"no board file describes this board, "
                    "so it has to be worked out - handing over to discovery\"}");
        probe_discover();
        return;
    }
    opts[n].value = "skip";
    opts[n].label = "Not now";
    const probe_board_t *b = NULL;
    if (n == 1) {
        b = cand[0];
        probe_emitf("{\"t\":\"note\",\"msg\":\"one candidate has a complete pin map, "
                    "so there is nothing to ask\",\"id\":\"%s\"}", b->id);
    } else {
        int i = probe_ask("panel.board", "Which board is this? Its pins will be driven",
                          n + 1 > 4 ? PROBE_UI_SELECT : PROBE_UI_BUTTONS,
                          opts, n + 1, 180000);
        if (i < 0 || (size_t) i == n) {
            return;
        }
        b = cand[i];
    }
    if (!probe_panel_up(b)) {
        return;
    }

    stage(5, "pixels", "proving pixels land where they were addressed");
    if (!probe_bars()) {
        return;
    }
    static const probe_option_t SEEN[] = {
        {"bars",  "Four coloured bars"},
        {"white", "Solid white"},
        {"dark",  "Nothing at all"},
        {"other", "Something else"},
    };
    int seen = probe_ask("panel.bars", "What is on the panel?",
                         PROBE_UI_BUTTONS, SEEN, 4, 120000);
    if (seen != 0) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"%s\",\"note\":\"%s\"}",
                    seen == 1 ? "no_pixels" : seen == 2 ? "dark" : "unexpected",
                    seen == 1 ? "command writes land and pixel writes do not - "
                                "suspect bus width or WR timing, not the pin map"
                  : seen == 2 ? "check the backlight pin and its polarity first; "
                                "the bus reported no errors"
                              : "pixels are arriving but not as addressed");
        return;
    }

    stage(6, "orientation", "which way up - correcting it here rather than reporting it");
    bool mx = b->mirror_x, my = b->mirror_y;
    fix_orientation(b, &mx, &my);

    stage(7, "touch", "deriving the tap transform instead of asking for it");
    fix_touch(b);

    probe_emitf("{\"t\":\"done\",\"note\":\"bring-up complete. The rotation below "
                "is what this run established - paste it into the board file.\"}");
    probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\",\"rotation\":{\"swap_xy\":%s,"
                "\"mirror_x\":%s,\"mirror_y\":%s}}",
                b->id, b->swap_xy ? "true" : "false",
                mx ? "true" : "false", my ? "true" : "false");
}
/* @req end */
