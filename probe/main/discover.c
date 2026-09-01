/*
 * Working out a board that is in no board file.
 *
 * The arithmetic is why this needs a corpus at all. Choosing an ordered
 * 16-pin data bus from the ~30 usable GPIOs on an S3 is about 3e21
 * possibilities, and adding WR/RD/DC takes it past 6e24 - not slow, but
 * impossible. The 152 pin maps harvested from other projects turn that into a
 * list you can walk in a couple of minutes.
 *
 * Measurement then orders that list. It does not decide it: a panel's data
 * inputs are high-impedance, so a wired data pin does not have to look
 * different from a floating one. On the boards measured so far it does - real
 * data lines came back loaded rather than free - so loading is treated as
 * evidence for a candidate and never as proof, and a pin the chip reserves is
 * the one thing that rules a candidate out outright.
 *
 * The panel is the judge. Everything above only decides what order to ask it
 * in.
 */
/* @req HW-4 begin */
#include <string.h>

#include <string.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_chip_info.h"
#if CONFIG_IDF_TARGET_ESP32
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#endif
#include "board_profiles.h"
#include "logic.h"
#include "probe.h"

#define TRY_LIMIT 6
#define MAX_BL    24

/* Never drive more than this many pins at once.
 *
 * Per pin the limit is comfortable - the weakest drive strength is about
 * 5 mA and the absolute maximum is 40 - but the constraint that bites is
 * cumulative, across a whole power domain, and it is the one nobody checks
 * because each individual pin looks fine. Thirteen at once was unbounded.
 *
 * In practice most candidates measure free, meaning high impedance and
 * approximately no current at all. This cap is not derived from that: it is
 * a bound for the case where the measurement was wrong, which is the only
 * case that matters here. */
#define DRIVE_MAX 8

/* How many pins the current phase may hold at once, and what to call it in
 * the log. The ordinary search drives DRIVE_MAX at the weakest strength; the
 * last-resort pass drives pins that measure as if they were grounded, so it
 * drives PL_BL_LAST_RESORT_GROUP of them and says which phase it is in. The
 * `why` string is what lets a recorded run be checked for that afterwards. */
static int s_drive_cap = DRIVE_MAX;
static const char *s_drive_why = "backlight test";

/* ---- stage: find the backlight ----------------------------------------- */

/*
 * The backlight is the right first test and the numbers say so. It is one
 * pin, so it is safe; it is observable independently of pixels, so a glow
 * proves it even when the data bus is wrong; and across the corpus it sits on
 * 29 distinct pins, so knowing which one cuts 159 candidate wirings to a
 * median of 3.
 *
 * One pin at a time would cost 9.4 questions on average and 29 at worst.
 * Splitting the set in half each time costs about five, because "did anything
 * glow" answers for a whole group at once - the one place here where a
 * question can be made to carry more than one bit.
 */
/* Blink the group while the question is on screen, rather than holding a
 * level and asking whether it changed.
 *
 * "Is it lit?" makes the operator hold a baseline in their head while reading
 * a question, and the baseline changes between the two - which is how a run
 * answered "no" to the group that contained the right pin, because by the
 * time the question arrived the panel was dark again and there was no option
 * that said so. "Is it blinking?" needs no memory and is true at every
 * instant it is true. */
static struct { int pins[MAX_BL]; int n, level; volatile bool run; } s_blink;
static TaskHandle_t s_blink_task;

/* The rest state, asked once per run. -1 until it has been. */
static int s_baseline = -1;

static void drive_group(const int *pins, int n, int level);
static void release_group(const int *pins, int n);
static void announce(const char *what, const int *pins, int n, int level);

static void blink_task(void *arg)
{
    (void) arg;
    bool on = false;
    while (s_blink.run) {
        on = !on;
        if (on) {
            drive_group(s_blink.pins, s_blink.n, s_blink.level);
        } else {
            release_group(s_blink.pins, s_blink.n);
        }
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    release_group(s_blink.pins, s_blink.n);
    s_blink_task = NULL;
    vTaskDelete(NULL);
}

static void blink_start(const int *pins, int n, int level)
{
    if (probe_safe_mode()) {
        return;
    }
    if (s_blink_task) {
        return;
    }
    for (int i = 0; i < n && i < MAX_BL; i++) {
        s_blink.pins[i] = pins[i];
    }
    s_blink.n = (n > MAX_BL) ? MAX_BL : n;
    s_blink.level = level;
    s_blink.run = true;
    /* Once, here - not on every edge. The blink toggles two and a half times
     * a second, and announcing each one buried the question under a scrolling
     * log while it was being read. */
    announce(s_drive_why, pins, n, level);
    xTaskCreate(blink_task, "probe_blink", 2560, NULL, 3, &s_blink_task);
}

static void blink_stop(void)
{
    s_blink.run = false;
    probe_emitf("{\"t\":\"released\"}");
    for (int i = 0; i < 40 && s_blink_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* Announce what is about to be driven, as data rather than prose, so a
 * viewer can show it and a log can be read back. */
static void announce(const char *what, const int *pins, int n, int level)
{
    char list[96] = "";
    for (int i = 0; i < n && strlen(list) < sizeof(list) - 8; i++) {
        char one[8];
        snprintf(one, sizeof(one), "%s%d", i ? "," : "", pins[i]);
        strlcat(list, one, sizeof(list));
    }
    probe_emitf("{\"t\":\"driving\",\"pins\":[%s],\"level\":%d,\"why\":\"%s\"}",
                list, level, what);
}

static void drive_group(const int *pins, int n, int level)
{
    /* The one place every blind drive passes through. A board that keeps
     * resetting is a board something here is shorting, and the way to stop
     * that is to stop. */
    if (probe_safe_mode()) {
        return;
    }
    if (n > s_drive_cap) {
        n = s_drive_cap;                    /* never exceed the cap */
    }
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0 || probe_pin_is_dangerous(pins[i])) {
            continue;
        }
        gpio_set_level(pins[i], level);          /* latch before enabling */
        gpio_config_t out = {.pin_bit_mask = 1ULL << pins[i],
                             .mode = GPIO_MODE_OUTPUT};
        gpio_config(&out);
        /* Weakest drive while exploring. If a measurement was wrong and this
         * pin is driven by something else, ~5 mA of contention is survivable
         * where the 40 mA default may not be. It is still enough to switch a
         * MOSFET gate or an enable line, which is all a backlight needs. */
        gpio_set_drive_capability(pins[i], GPIO_DRIVE_CAP_0);
        gpio_set_level(pins[i], level);
    }
}

static void release_group(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0 || probe_pin_is_dangerous(pins[i])) {
            continue;
        }
        gpio_config_t in = {.pin_bit_mask = 1ULL << pins[i],
                            .mode = GPIO_MODE_INPUT};
        gpio_config(&in);
    }
}

/*
 * Returns the backlight pin, or -1 if it could not be established.
 *
 * Two things have to be worked out before the search means anything, and
 * getting either wrong makes every answer noise.
 *
 * The rest state. If the panel is already lit - the pin floats high, or is
 * pulled up, or a previous bring-up left it driven - then "did it light up?"
 * answers yes whichever group was driven, and the search converges on
 * whatever happened to be in the first half. So ask what it is doing before
 * touching anything, and when it is already lit, look for it going dark.
 *
 * The polarity. Driving a pin high only finds an active-high backlight; an
 * active-low board stays put and gets written off. We do not know which this
 * is, so we find out - one probe against the whole candidate set settles it,
 * which costs a question once rather than a question per split.
 */
static int find_backlight(const int *pins, int n, bool *rest_lit, int *level_out)
{
    static const probe_option_t LIT[] = {
        {"lit",  "Glowing - the screen is lit up, even if it shows nothing"},
        {"dark", "Not glowing - the screen is completely dark"},
        {"tell", "I cannot tell"},
        {"stop", "Stop"},
    };
    /* "Lit or dark" reads as a question about the picture. It is a question
     * about the lamp behind it, and a blank white glow is the answer that
     * matters most - so ask about the glow and say that content is not it.
     *
     * Asked once per run, not once per pass. The search now runs up to three
     * times - a board-file lookup, the ordinary field, then the last-resort
     * pins - and asking the same question about the same rest state three
     * times spends attention on something that has not changed. */
    if (s_baseline < 0) {
        s_baseline = probe_ask("bl.baseline",
                               "Nothing is being driven yet. Ignore whether there "
                               "is a picture and look only at the backlight: is "
                               "the screen glowing at all?",
                               PROBE_UI_BUTTONS, LIT, 3, 120000);
    }
    int base = s_baseline;
    if (base < 0 || base >= 2) {
        return -1;                          /* cannot tell, or stopped */
    }
    *rest_lit = (base == 0);

    /* Positive, negative, no-change - three outcomes, not two. Merging the
     * last two loses a real distinction: a group that leaves the panel
     * steadily lit contains the pin and something is holding it on, which is
     * a different fact from a group that changes nothing at all. */
    /* Every option says when it happened, because the answer that broke a
     * real run did not. "It blinked, but it is dark now" was read as "I saw it
     * blink at some point earlier", which is true of the previous test and not
     * of this one - and a yes about the wrong group sends the search into the
     * half that cannot contain the pin. So each option is anchored to this
     * test, and the one that means "earlier" is now spelled out. */
    /* Three answers and two controls. An earlier version had seven, each
     * carefully worded to capture a distinction the search could use - when
     * it blinked, whether it stayed on, whether the light was the panel at
     * all. Every one of those distinctions was real. None of them survived
     * contact with somebody looking at a screen and wanting to say what they
     * saw, and a question nobody can answer quickly is answered wrongly.
     *
     * What the search actually needs is one bit: is the pin in this group or
     * not. Permanently white is a yes - the pin controls the panel and
     * something holds it on when we let go - and it is kept apart because it
     * is a different thing to see, not because the search needs it. */
    static const probe_option_t CHANGED[] = {
        {"blink", "Blinking"},
        {"none",  "Not blinking"},
        {"on",    "Permanently white"},
        {"again", "Show me again"},
        {"stop",  "Stop"},
    };
    /* The LED trap, moved out of the options and into the question. A run
     * was lost to GPIO2 - the onboard LED on most classic ESP32 modules -
     * because "something blinked" was true and there was no way to say it was
     * not the screen. Naming it here costs one clause and no extra button. */
    const char *q = "Watch the SCREEN - not any LED on the board. Is it "
                    "blinking?";

    /* Polarity, in chunks no larger than the current cap. Chunking is forced
     * by the cap rather than chosen, but it costs nothing: a chunk that
     * responds has also localised the pin to that chunk, which is the first
     * step of the search done for free. */
    int level = -1, found_lo = 0, found_hi = n;
    for (int try_level = 1; try_level >= 0 && level < 0; try_level--) {
        for (int base = 0; base < n && level < 0; base += s_drive_cap) {
            int len = (n - base > s_drive_cap) ? s_drive_cap : n - base;
            for (;;) {
                blink_start(&pins[base], len, try_level);
                int a = probe_ask("bl.polarity", q, PROBE_UI_BUTTONS, CHANGED, 5, 120000);
                blink_stop();
                if (a == 3) {
                    continue;               /* show it again, same group */
                }
                if (a == 4 || a < 0) {
                    return -1;
                }
                if (a == 0 || a == 2) {     /* blinking, or held on */
                    found_lo = base;
                    found_hi = base + len;
                /* Steady-on still means these pins control it - the release
                 * is being overridden by a pull-up, which is a fact worth
                 * keeping rather than a reason to look elsewhere. */
                if (a == 2) {
                    probe_emitf("{\"t\":\"note\",\"msg\":\"permanently white rather than "
                                "blinking - the pin is in this group and "
                                "something holds it lit when we let go, which "
                                "is usually an external pull-up\"}");
                }
                    level = try_level;
                }
                break;
            }
        }
    }
    if (level < 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"neither polarity changed anything on "
                    "any candidate pin, so the backlight is not on one of them - "
                    "it may be always on, or behind an IO expander\"}");
        return -1;
    }
    *level_out = level;
    if (n == 1) {
        /* Nothing left to narrow. The polarity question drove this one pin and
         * the answer was about it, so asking again would be asking the same
         * question twice - which is how a lookup turns back into a search. */
        probe_emitf("{\"t\":\"note\",\"msg\":\"one candidate, and it answered - "
                    "so that answer is the whole result and there is nothing "
                    "left to narrow\"}");
        drive_group(&pins[0], 1, *rest_lit ? !level : level);
        return pins[0];
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight responds to being driven "
                "%s, so it is active %s. Narrowing to which pin.\"}",
                level ? "high" : "low", level ? "high" : "low");

    /* Search the chunk that answered. A positive answer stashes the half it
     * excluded, so one wrong "it blinked" no longer puts the real pin out of
     * reach - the search comes back for that half instead of concluding. */
    pl_bisect_t bs;
    pl_bisect_begin(&bs, found_lo, found_hi);
    for (;;) {
        int lo, hi;
        if (!pl_bisect_ask(&bs, &lo, &hi)) {
            /* Chunk exhausted. If the field is wider than the chunk, the
             * answer that picked this chunk is the one now in doubt, so try
             * what is left rather than reporting no backlight. */
            if (pl_bisect_result(&bs) >= 0 || (found_lo == 0 && found_hi == n)) {
                break;
            }
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing in that group held "
                        "up on its own, so the answer that chose it was "
                        "probably about something else - trying the pins it "
                        "excluded rather than giving up\"}");
            int rest_lo = (found_lo > 0) ? 0 : found_hi;
            int rest_hi = (found_lo > 0) ? found_lo : n;
            pl_bisect_begin(&bs, rest_lo, rest_hi);
            found_lo = rest_lo;
            found_hi = rest_hi;
            continue;
        }
        int a;
        do {
            blink_start(&pins[lo], hi - lo, level);
            a = probe_ask(hi - lo == 1 ? "bl.confirm" : "bl.glow", q,
                          PROBE_UI_BUTTONS, CHANGED, 5, 120000);
            blink_stop();
        } while (a == 3);                   /* "show me again" */
        if (a == 4 || a < 0) {
            return -1;
        }
        /* Blinking, having blinked, or steady on all mean the pin is here. */
        pl_bisect_say(&bs, a == 0 || a == 2);
    }
    int idx = pl_bisect_result(&bs);
    if (idx < 0) {
        return -1;
    }
    int lo = idx;
    /* Leave it on, because everything after this has to be visible. */
    drive_group(&pins[lo], 1, *rest_lit ? !level : level);
    return pins[lo];
}

static bool measured_loaded(const char *state)
{
    if (!strcmp(state, "active")) {
        return true;                        /* driven, so certainly connected */
    }
    /* Anything that is not following our internal pull is connected to
     * something. Which is what a pin wired to a panel looks like. */
    return strcmp(state, "free") != 0 && strcmp(state, "reserved") != 0
        && strcmp(state, "unusable") != 0;
}

/* Set when the backlight turned out to be the last thing discovered, which
 * makes every answer given before it an answer about a dark screen. The
 * colour stage needs to know: a white panel means something different when
 * the lamp has only just come on. */
static bool s_bl_late = false;

bool probe_backlight_found_late(void)
{
    return s_bl_late;
}

/* ---- what the run knows about the lamp, and how it takes it back -------- */

/*
 * The backlight search can fail and the backlight can still be found, because
 * the operator goes on looking at the panel for the rest of the run. Two
 * things happen after a failed search that are evidence about it:
 *
 *   - the panel lights up during a trial. The operator can say so, and the
 *     trial names the pins it was driving, so that answer localises the lamp
 *     immediately rather than starting a new blind search;
 *   - the operator reports a blank or dark screen at a later stage. That is
 *     not a fact about the pin map when nothing is lighting the glass, and
 *     the honest response is to go back to the lamp rather than carry a
 *     failed verdict to the end of the run.
 *
 * Both feed one mechanism. It runs at most once per run - the bound is a
 * counter, not a subtlety - and it only ever reconsiders pins this run has a
 * specific reason to suspect.
 */
static int  s_bl_last[MAX_BL];              /* excluded as reading grounded */
static int  s_bl_nlast;
static int  s_bl_trial[MAX_BL];             /* pins the last trial drove */
static int  s_bl_ntrial;
static bool s_bl_known;                     /* a verdict exists */
static int  s_bl_pin = -1;
static int  s_bl_level = 1;                 /* the level that lights it */
static bool s_bl_retried;                   /* the loop, bounded */

bool probe_backlight_known(void)
{
    return s_bl_known;
}

bool probe_backlight_verdict(int *pin, int *level)
{
    if (!s_bl_known) {
        return false;
    }
    if (pin) {
        *pin = s_bl_pin;
    }
    if (level) {
        *level = s_bl_level;
    }
    return true;
}

/* One place that records a verdict, because there are four that reach one -
 * the search, the retry, the map's own pin confirmed by the operator, and the
 * rescue ladder - and three of them used to set the flag without setting the
 * level, which left every later holder guessing at the polarity. */
void probe_backlight_set_verdict(int pin, int level, bool late)
{
    s_bl_known = true;
    s_bl_pin = pin;
    s_bl_level = level ? 1 : 0;
    if (late) {
        s_bl_late = true;
    }
}

/* Add a pin to whichever tier its measurement puts it in.
 *
 * A pin appears in exactly one tier, and the first classification wins - the
 * corpus frequency table is walked before the candidate maps, so a pin the
 * corpus knows keeps the rank the corpus gave it. */
static void bl_add(int pins[][MAX_BL], int *n, int p,
                   const char *state, int mv, int mv_up)
{
    pl_bl_tier_t tier = pl_backlight_tier(state, mv, mv_up);
    if (tier == PL_BL_NEVER) {
        return;
    }
    for (int t = 1; t <= PL_BL_FREE; t++) {
        for (int i = 0; i < n[t]; i++) {
            if (pins[t][i] == p) {
                return;                     /* already placed */
            }
        }
    }
    if (n[tier] < MAX_BL) {
        pins[tier][n[tier]++] = p;
    }
}

/* Insertion sort by how often the corpus has used each pin as a backlight. */
static void bl_rank(int *pins, int n)
{
    for (int i = 1; i < n; i++) {
        int v = pins[i], rank_v = 99;
        for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT; f++) {
            if (!strcmp(PROBE_PIN_FREQ[f].role, "backlight")
                && PROBE_PIN_FREQ[f].pin == v) {
                rank_v = (int) f;
                break;
            }
        }
        int j = i - 1;
        while (j >= 0) {
            int rank_j = 99;
            for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT; f++) {
                if (!strcmp(PROBE_PIN_FREQ[f].role, "backlight")
                    && PROBE_PIN_FREQ[f].pin == pins[j]) {
                    rank_j = (int) f;
                    break;
                }
            }
            if (rank_j <= rank_v) {
                break;
            }
            pins[j + 1] = pins[j];
            j--;
        }
        pins[j + 1] = v;
    }
}

/* The pins the pull-up cannot lift, driven in twos, with consent. */
static int search_pinned(const int *pins, int n, bool *rest_lit, int *level)
{
    static const probe_option_t GO[] = {
        {"go",   "Try them"},
        {"skip", "Skip - finish without a backlight"},
    };
    probe_emitf("{\"t\":\"note\",\"msg\":\"everything safer has been tried, which "
                "leaves the %d pin(s) an internal pull-up cannot lift at "
                "all\",\"tier\":\"driven\"}", n);
    /* The reasoning goes in a note, not in the question. A question is
     * escaped through a 160-byte buffer on its way out, so a long one is cut
     * in half silently - which is the same class of defect as the unescaped
     * quote in PROBING.md section 9, and just as invisible. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"these pins cannot be lifted by an "
                "internal pull-up, which means either something is driving them "
                "low or they carry a pull-down stiffer than about 2k - and no "
                "measurement separates those two. A backlight enable at rest "
                "looks exactly like this, and on this project's 7-inch board it "
                "is exactly this. Driving one that really is driven puts two "
                "outputs in contention, so they go %d at a time at the weakest "
                "drive strength.\"}", PL_BL_LAST_RESORT_GROUP);
    if (probe_ask("bl.pinned",
                  "Everything safer has been tried. The pins left could be a "
                  "backlight at rest, or could be driven low. Try them, two at "
                  "a time?",
                  PROBE_UI_BUTTONS, GO, 2, 120000) != 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"declined - finishing without a "
                    "backlight verdict\"}");
        return -1;
    }
    int saved_cap = s_drive_cap;
    const char *saved_why = s_drive_why;
    s_drive_cap = PL_BL_LAST_RESORT_GROUP;
    s_drive_why = "backlight test - pinned tier";
    int got = find_backlight(pins, n, rest_lit, level);
    s_drive_cap = saved_cap;
    s_drive_why = saved_why;
    if (got >= 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"GPIO %d cannot be lifted by a "
                    "pull-up and lights the panel, so it is an enable at rest "
                    "behind a stiff pull-down rather than a driven line. That "
                    "reading is not evidence against a backlight pin, and is no "
                    "longer treated as though it were.\",\"pin\":%d}", got, got);
    }
    return got;
}

/* What is being driven right now, kept so that "the backlight just came on"
 * has somewhere to look.
 *
 * The map's own backlight pin goes first: it is the single most likely answer,
 * and if holding it alone keeps the panel lit the search is over in one
 * question - which is the whole point of the control. It is the pin the trial
 * already reported as {"t":"roles",...,"backlight":N}, so the operator's
 * answer names it with no further search. The rest of the map follows, because
 * the lamp could be on any pin the trial happened to drive, and halving within
 * just those is a handful of questions rather than a new blind search.
 *
 * Called from probe_panel_up, so every path that raises a panel records it -
 * the discovery trials, the rescue ladder's rebuilds, and the `panel` command
 * alike. It used to be called only from the trial loop, which meant a lamp
 * that appeared during a rescue step had nothing specific to look at. */
void probe_backlight_note_driven(const probe_board_t *b)
{
    s_bl_ntrial = 0;
    int bp = b->sig[pl_backlight_slot((pl_bus_t) b->bus)];
    if (bp >= 0 && bp <= 48 && !probe_pin_is_dangerous(bp)) {
        s_bl_trial[s_bl_ntrial++] = bp;
    }
    for (int k = 0; k < 7 && s_bl_ntrial < MAX_BL; k++) {
        int p = b->sig[k];
        if (p < 0 || p > 48 || probe_pin_is_dangerous(p)) continue;
        bool dup = false;
        for (int j = 0; j < s_bl_ntrial; j++) dup |= (s_bl_trial[j] == p);
        if (!dup) s_bl_trial[s_bl_ntrial++] = p;
    }
    for (int k = 0; k < b->data_width && s_bl_ntrial < MAX_BL; k++) {
        int p = b->data[k];
        if (p < 0 || p > 48 || probe_pin_is_dangerous(p)) continue;
        bool dup = false;
        for (int j = 0; j < s_bl_ntrial; j++) dup |= (s_bl_trial[j] == p);
        if (!dup) s_bl_trial[s_bl_ntrial++] = p;
    }
}

/*
 * Go back to the lamp, with what the run has learned since it gave up.
 *
 * `reason` says what triggered it, and goes in the log. `hint` is a pin the
 * caller has specific reason to suspect - the backlight named by the map that
 * was being driven when the light appeared - or -1.
 *
 * Returns true when a backlight was found, in which case everything judged on
 * a dark screen before now is worth judging again.
 */
bool probe_backlight_retry(const char *reason, int hint)
{
    if (s_bl_known) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight is already known to "
                    "be on GPIO %d, so there is nothing to go back for\","
                    "\"pin\":%d}", s_bl_pin, s_bl_pin);
        return false;
    }
    if (s_bl_retried) {
        /* Once. A second pass over the same pins asks the same questions and
         * gets the same answers, and a loop that cannot end is worse than a
         * run that ends without a backlight. */
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight search has already "
                    "been re-run once this session, so it is not run again - "
                    "the pins it would reconsider are the same ones\"}");
        return false;
    }

    /* The field: the hint first, then whatever the trials drove as a
     * backlight, then the pins the search set aside as reading grounded.
     * Nothing else - a retry that reconsiders everything is the search that
     * already failed. */
    int field[MAX_BL], n = 0;
    if (hint >= 0 && hint <= 48 && !probe_pin_is_dangerous(hint)) {
        field[n++] = hint;
    }
    for (int i = 0; i < s_bl_ntrial && n < MAX_BL; i++) {
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (field[k] == s_bl_trial[i]);
        if (!dup) field[n++] = s_bl_trial[i];
    }
    for (int i = 0; i < s_bl_nlast && n < MAX_BL; i++) {
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (field[k] == s_bl_last[i]);
        if (!dup) field[n++] = s_bl_last[i];
    }
    if (n == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"nothing new to suspect - the "
                    "backlight search had no pins it set aside and no trial has "
                    "named one, so going back over it would ask the same "
                    "questions again\"}");
        return false;
    }

    s_bl_retried = true;
    /* Whatever is driving the panel has to let go first. This is called from
     * stages that run with a map up, and driving a pin the panel driver is
     * also driving is two outputs on one pin - a short, not a glitch. Doing
     * it here rather than in each caller is the point: the guard belongs
     * where the driving happens.
     *
     * And the same argument says who puts it back. Six stages can now trigger
     * this - four of them mid-question, with a picture on the glass - and a
     * caller that has to remember to reapply the panel is a caller that will
     * forget. So the panel is restored below, on both outcomes. */
    bool was_up = probe_panel_is_up();
    probe_panel_down();
    char list[128] = "";
    for (int i = 0; i < n && strlen(list) < sizeof(list) - 8; i++) {
        char one[8];
        snprintf(one, sizeof(one), "%s%d", i ? "," : "", field[i]);
        strlcat(list, one, sizeof(list));
    }
    probe_emitf("{\"t\":\"stage\",\"name\":\"backlight\",\"doing\":\"going back to "
                "the backlight with what the run has learned since\"}");
    /* Two lines. The reason is operator-supplied prose up to about 140
     * characters and the pin list up to 128, and both plus the explanation on
     * one line came within a few dozen bytes of the emit buffer - which is not
     * a margin, it is a coincidence. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"%s. That is new evidence about the "
                "lamp.\",\"reason\":\"%s\"}", reason, reason);
    probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight search runs again over "
                "just the pins this run now suspects: %s. These are the only "
                "pins about to be driven.\"}", list);

    /* Two at a time: the field is mostly pins the first pass set aside for
     * measuring like ground, and the reason it set them aside still stands. */
    int saved_cap = s_drive_cap;
    const char *saved_why = s_drive_why;
    s_drive_cap = PL_BL_LAST_RESORT_GROUP;
    s_drive_why = "backlight test - pinned tier";
    bool rest_lit = false;
    int level = 1;
    int got = find_backlight(field, n, &rest_lit, &level);
    s_drive_cap = saved_cap;
    s_drive_why = saved_why;

    if (got < 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"none of the suspected pins lit the "
                    "panel either. The lamp may be behind an IO expander or on "
                    "the panel's own supply, neither of which this probe can "
                    "reach - and that is now a measured statement rather than a "
                    "gap.\"}");
        if (was_up) {
            probe_panel_reapply();
        }
        return false;
    }
    probe_emitf("{\"t\":\"verdict\",\"backlight\":%d,\"active\":\"%s\","
                "\"rest_state\":\"%s\",\"note\":\"found on the second pass, from "
                "evidence the first pass did not have. Everything judged before "
                "this was judged on a dark screen.\"}",
                got, level ? "high" : "low", rest_lit ? "lit" : "dark");
    probe_backlight_set_verdict(got, level, true);
    if (was_up) {
        /* The stage that called this had a map up and a question on screen.
         * Put it back, lit this time, so the caller can ask again rather than
         * finding itself holding a panel that is no longer there. */
        probe_panel_reapply();
    }
    return true;
}


/* ---- what a matched board file settles, and what it refuses ------------ */
/* @req HW-5 */

/*
 * Stage 3 matches the live touch bus against the board files and reports each
 * hit with `pins_known`. Until now nothing downstream used that: the file went
 * into the same ranking as 154 harvested maps and could be, and was, outranked
 * by them.
 *
 * That is how the 7" run ended. The board matched a file that says bus rgb,
 * 800x480, backlight GPIO2 - every fact the run was trying to establish, read
 * off a schematic by a person. The run then ranked six SPI maps, drove all
 * six, and declared a 240x240 SPI panel.
 *
 * A board file is not a better guess. It is a fact needing one confirmation.
 *
 * That file is inert now, and deliberately: a probe handed the answer cannot
 * demonstrate that it could have found it, so the two Elecrow files are
 * commented out and the same wirings have to be earned from the published
 * corpus, which carries both. This code is unchanged by that - it is about
 * what to do WHEN a file matches, and dlc35010r still does. It is written
 * down here rather than deleted because the rule it states is the one that
 * will matter again the moment a file comes back.
 */

/* Does this file actually state a pin map? The same test probe_match_boards
 * reports as `pins_known`, so the refusal below and the match line above can
 * never disagree about what the file claims. */
static bool file_states_pins(const probe_board_t *b)
{
    return b->sig[0] != PIN_UNKNOWN;
}

/* The board file this run has matched, if exactly one did.
 *
 * Exactly one on purpose: two files on the same touch bus disagree about
 * something, and a contradiction between two facts is not a fact. With three
 * board files it cannot happen today; the check is here because the rule the
 * caller applies - "refuse anything that contradicts this" - is only sound for
 * a single unambiguous match. */
static const probe_board_t *matched_board_file(int sda, int scl, int *count)
{
    const probe_board_t *first = NULL;
    int n = 0;
    if (sda >= 0) {
        for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
            const probe_board_t *fb = &PROBE_BOARDS[i];
            if (fb->touch[0] != sda || fb->touch[1] != scl) {
                continue;
            }
            if (!first) {
                first = fb;
            }
            n++;
        }
    }
    if (count) {
        *count = n;
    }
    return (n == 1) ? first : NULL;
}

/* The board file's own configuration, so a refusal is still an answer. */
static void report_board_file(const probe_board_t *b)
{
    probe_emitf("{\"t\":\"config\",\"source\":\"board file\",\"id\":\"%s\","
                "\"controller\":\"%s\",\"bus\":\"%s\",\"width\":%d,"
                "\"height\":%d,\"backlight\":%d}",
                b->id, b->controller, pl_bus_name((pl_bus_t) b->bus),
                b->width, b->height,
                b->sig[pl_backlight_slot((pl_bus_t) b->bus)]);
}

/* The last gate before the run states its answer.
 *
 * Everything ranked has already been filtered against the matched file, so
 * this should never fire - which is exactly why it is here. A verdict is what
 * the whole run is for, and one that contradicts a schematic on file is worse
 * than no verdict at all: it is confidently wrong and nothing downstream can
 * tell. Cheap to check, and it fails loudly rather than silently. */
static bool verdict_agrees(const probe_candidate_t *c, const probe_board_t *mb)
{
    if (!mb) {
        return true;
    }
    pl_agree_t a = pl_candidate_agrees((pl_bus_t) c->bus, c->width, c->height,
                                       (pl_bus_t) mb->bus, mb->width, mb->height);
    if (a == PL_AGREE_OK) {
        return true;
    }
    probe_emitf("{\"t\":\"withheld\",\"id\":\"%s\",\"against\":\"%s\","
                "\"disagrees_on\":\"%s\",\"msg\":\"this map would have been "
                "reported as the board, and it contradicts the board file this "
                "run matched - %s %dx%d against %s %dx%d. A verdict that "
                "disagrees with a schematic on file is not a finding.\"}",
                c->id, mb->id, a == PL_AGREE_BUS ? "bus" : "panel size",
                pl_bus_name((pl_bus_t) c->bus), c->width, c->height,
                pl_bus_name((pl_bus_t) mb->bus), mb->width, mb->height);
    return false;
}


/* ---- rgb: attempting a bus instead of refusing it ----------------------
 * @req HW-5
 *
 * What makes this attemptable at all is that an rgb panel has no controller.
 * There is nothing to initialise and nothing to get wrong about an init table:
 * the S3's LCD_CAM peripheral clocks sixteen colour lines, three syncs and a
 * pixel clock out of a frame buffer, forever, and the panel is a shift
 * register that either receives that or does not.
 *
 * So the failure hierarchy is sharp, and it is the design:
 *
 *     pclk on the wrong pin   nothing at all
 *     DE on the wrong pin     usually nothing
 *     sync polarity           a picture, rolling
 *     porches                 a picture, shifted or wrapped
 *     active size             a picture, torn or slanted
 *     clock rate              a picture, flickering
 *     data order              a picture, wrong colours
 *
 * Everything below the top two is *visible*, which means the operator can
 * describe it and pl_rgb_correct can act on the description. Everything at the
 * top two is silent, which is why "nothing" is the one answer here worth
 * spending a second attempt on - and why that attempt moves the pixel clock.
 *
 * The measured case this is designed against: two boards in one family differ
 * in exactly one pin, pclk 42 against pclk 0, with DE, both syncs, the
 * backlight and all sixteen colour lines identical and in the same order. Rank
 * either of them first and the other is a black screen. That is not a search
 * over 3e21 possibilities, it is a choice between three or four pins that the
 * corpus has ever used for a pixel clock.
 */
typedef enum {
    RGBT_DREW,      /* stripes, in the right colours - the map is the board */
    RGBT_CLOSE,     /* pixels landed and something else is wrong - still a map */
    RGBT_NOTHING,   /* nothing, after every pixel clock worth trying */
    RGBT_STOP,      /* the operator stopped */
    RGBT_REFUSED,   /* not driven, and the reason was named */
    RGBT_LAMP,      /* the answer was about the backlight, not about this map */
} rgb_try_t;

/* Consent for the rgb path, asked once a run. Reset by probe_discover. */
static bool s_rgb_asked, s_rgb_allowed;

/* Every pin one rgb map drives, in the order they are reported. */
static int rgb_pins(const probe_candidate_t *c, int *out)
{
    int n = 0;
    for (int k = 0; k < 4; k++) {           /* de, vsync, hsync, pclk */
        if (c->sig[k] >= 0) {
            out[n++] = c->sig[k];
        }
    }
    for (int k = 0; k < c->data_width; k++) {
        if (c->data[k] >= 0) {
            out[n++] = c->data[k];
        }
    }
    return n;
}

static rgb_try_t try_rgb(const probe_candidate_t *c,
                         const char *const *state, pl_chip_t chip,
                         unsigned pkgver, unsigned long long spoken_for,
                         bool *lamp_known, bool *bl_late)
{
    pl_rgb_timing_t t;
    pl_rgb_timing_src_t src = pl_rgb_timing(c->width, c->height, &t);
    if (src == PL_RGB_TIMING_NONE) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"this rgb map states "
                    "no panel resolution. On a bus with no controller the "
                    "resolution is not a detail of the driver, it IS the driver "
                    "- so there is nothing to send and this map is skipped\"}",
                    c->id);
        return RGBT_REFUSED;
    }

    /* Every pin this map wants, checked one at a time before any of them
     * moves. The scorer has already refused pins the chip reserves and pins an
     * answer or a scan claimed; what it does not check, because it is only
     * ever evidence for spi and i80, is a pin measurement caught something
     * *driving*. Putting a pixel clock onto a live output is a short at
     * megahertz rather than a test, and this is the one bus where twenty of
     * them go out at once. */
    int pins[21];
    int npins = rgb_pins(c, pins);
    char cautions[192] = "";
    for (int i = 0; i < npins; i++) {
        int p = pins[i];
        if (probe_pin_is_dangerous(p) || pl_pin_reserved(chip, pkgver, p)) {
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"GPIO %d is "
                        "reserved by this chip and this map needs it - not "
                        "driven\",\"pin\":%d}", c->id, p, p);
            return RGBT_REFUSED;
        }
        if ((spoken_for >> p) & 1ULL) {
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"GPIO %d is "
                        "already accounted for by something this run "
                        "identified - not driven\",\"pin\":%d}", c->id, p, p);
            return RGBT_REFUSED;
        }
        /* Two measured words mean "something is driving this": `active`, a
         * pin that changed level while a pull was held, and `unstable`, a pin
         * whose two readings came back inverted - which nothing passive can
         * do. Both are refused, and only on this bus: loading is evidence on
         * spi and i80 and PROBING.md section 4 is emphatic that it ranks
         * rather than decides. It decides here because the consequence is
         * different - twenty outputs against one, at a clock. */
        if (state[p] && (!strcmp(state[p], "active")
                         || !strcmp(state[p], "unstable"))) {
            probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                        "\"pin\":%d,\"state\":\"%s\",\"msg\":\"GPIO %d "
                        "measured as %s, which means something else is driving "
                        "it. Two outputs on one pin is a short rather than a "
                        "glitch, and this map wants that pin\"}",
                        c->id, p, state[p], p, state[p]);
            return RGBT_REFUSED;
        }
        const char *care = probe_pin_caution(p);
        if (care && strlen(cautions) < sizeof(cautions) - 24) {
            char one[24];
            snprintf(one, sizeof(one), "%s%d", cautions[0] ? "," : "", p);
            strlcat(cautions, one, sizeof(cautions));
        }
    }

    /* The pixel clock, and its alternatives. Declared first, always - the
     * corpus is evidence and this map is the specific claim being tested. */
    static int freq_pins[24];
    int n_freq = 0;
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT && n_freq < 24; f++) {
        if (strcmp(PROBE_PIN_FREQ[f].role, "pclk") == 0) {
            freq_pins[n_freq++] = PROBE_PIN_FREQ[f].pin;
        }
    }
    int alt[PL_RGB_PCLK_TRIES];
    int n_alt = pl_rgb_pclk_alternatives(c->sig, c->data, c->data_width, chip,
                                         pkgver, state, spoken_for, freq_pins,
                                         NULL, n_freq, alt, PL_RGB_PCLK_TRIES);

    /* What is about to happen, as data, before the question that authorises
     * it. GPIO0 turns up here often and legitimately - it is a real pixel
     * clock on real boards - and driving a strap on a running chip is safe;
     * what is not safe is trusting it as an input, and nothing here does. */
    probe_emitf("{\"t\":\"rgb_plan\",\"id\":\"%s\",\"pins\":%d,\"pclk\":%d,"
                "\"de\":%d,\"vsync\":%d,\"hsync\":%d,\"size\":\"%dx%d\","
                "\"timing\":\"%s\",\"pclk_hz\":%d,\"fb_bytes\":%d,"
                "\"alternatives\":%d,\"straps\":[%s]}",
                c->id, npins, c->sig[3], c->sig[0], c->sig[1], c->sig[2],
                t.h_res, t.v_res,
                src == PL_RGB_TIMING_TABLE ? "a shipped configuration for this "
                                             "resolution"
                                           : "computed from the resolution",
                t.pclk_hz, t.h_res * t.v_res * 2, n_alt, cautions);

    if (!s_rgb_asked) {
        static const probe_option_t RGBGO[] = {
            {"go",   "Yes - drive the RGB pins"},
            {"stop", "No - skip the RGB maps"},
        };
        s_rgb_asked = true;
        /* A separate consent from discover.go, because it is a materially
         * bigger commitment than anything else this probe does. The backlight
         * search drives one pin, or eight at the weakest strength, for as long
         * as a question is open. This holds around twenty push-pull outputs at
         * a megahertz clock for as long as the panel is up, on a board nobody
         * has identified - and the whole point of the exercise is that the pin
         * map might be wrong. */
        s_rgb_allowed = probe_ask("rgb.go",
                                  "The next maps are RGB panels: about 20 pins "
                                  "driven at once, continuously, at a pixel "
                                  "clock - far more than anything tried so far. "
                                  "Pins the chip reserves and pins something "
                                  "else is driving are already excluded. Drive "
                                  "them?",
                                  PROBE_UI_BUTTONS, RGBGO, 2, 120000) == 0;
        if (!s_rgb_allowed) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"rgb maps declined - they stay "
                        "in the ranking and are not tried, which is a choice "
                        "about risk rather than a finding about the board\"}");
        }
    }
    if (!s_rgb_allowed) {
        return RGBT_REFUSED;
    }

    probe_option_t saw_opts[PL_RGB_SAW_N];
    for (int i = 0; i < PL_RGB_SAW_N; i++) {
        saw_opts[i].value = pl_rgb_saw_value(i);
        saw_opts[i].label = pl_rgb_saw_label(i);
    }
    /* The lamp answers are last so trimming them leaves every other index
     * alone; once the lamp is known there is nothing for either to do. */
    size_t nsaw = *lamp_known ? PL_RGB_SAW_DARK : PL_RGB_SAW_N;

    probe_candidate_t trial = *c;
    for (int k = 0; k <= n_alt; k++) {
        if (k > 0) {
            trial.sig[3] = (int8_t) alt[k - 1];
            /* Back to the seed. Nothing appeared, so nothing was described and
             * no correction was earned - but a lamp detour can have left the
             * ladder part-way up, and carrying that into a different pin's
             * trial would attribute one map's correction to another's clock. */
            (void) pl_rgb_timing(c->width, c->height, &t);
            trial.width = c->width;
            trial.height = c->height;
            probe_emitf("{\"t\":\"rgb_pclk\",\"id\":\"%s\",\"msg\":\"nothing at all "
                        "appeared, which on this bus means one thing far more "
                        "often than anything else: no pixel clock, so nothing "
                        "was shifted. Retrying the same map with the clock on "
                        "GPIO %d - the corpus's next most common pixel clock "
                        "that this map does not already use\",\"pclk\":%d,"
                        "\"was\":%d}", c->id, alt[k - 1], alt[k - 1], c->sig[3]);
        }
        /* Every correction rebuilds the bus, because on this bus the timing is
         * the driver. Bounded, because each rung costs a question. */
        for (int fix = 0; fix <= PL_RGB_CORRECTIONS; fix++) {
            probe_panel_rgb_timing(&t);
            if (!probe_panel_up_candidate(&trial) || !probe_bars()) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"this map would not "
                            "initialise - moving on\",\"id\":\"%s\"}", c->id);
                return RGBT_REFUSED;
            }
            int saw;
            do {
                saw = probe_ask("rgb.saw", pl_rgb_saw_question(),
                                PROBE_UI_BUTTONS, saw_opts, nsaw, 120000);
                if (saw == PL_RGB_SAW_AGAIN && !probe_bars()) {
                    break;
                }
            } while (saw == PL_RGB_SAW_AGAIN);

            if (saw < 0 || saw == PL_RGB_SAW_STOP) {
                return RGBT_STOP;
            }
            if (saw == PL_RGB_SAW_AGAIN) {
                /* The redraw itself failed, so the loop above gave up rather
                 * than the operator. Falling through from here would reach the
                 * "something is on the glass" branch below and turn a panel
                 * that stopped accepting pixels into a verdict. */
                probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"the "
                            "panel stopped accepting draws part-way through, so "
                            "there is nothing to be described - not a judgement "
                            "on this map\"}", c->id);
                return RGBT_REFUSED;
            }
            if (saw == PL_RGB_SAW_STRIPES) {
                return RGBT_DREW;
            }
            if (saw == PL_RGB_SAW_COLOURS) {
                /* Pixels are landing where they were addressed, which settles
                 * pclk, DE, both syncs and the whole timing at once. Only the
                 * order of the sixteen colour lines is left, and the corpus
                 * warns about exactly that: its rgb data[] channel labels
                 * disagree between sources for the same board. This is a
                 * verdict with a known cosmetic fault, not a failure. */
                return RGBT_CLOSE;
            }
            if (saw == PL_RGB_SAW_DARK) {
                int bp = c->sig[pl_backlight_slot(PL_BUS_RGB)];
                probe_emitf("{\"t\":\"note\",\"msg\":\"the panel went dark while "
                            "%s was being driven. That is evidence about the "
                            "lamp, not about this map - so no verdict comes "
                            "from it. Taking the map down, which hands GPIO %d "
                            "back.\",\"id\":\"%s\",\"names\":%d}",
                            c->id, bp, c->id, bp);
                probe_panel_down();
                int known = -1;
                if (!probe_backlight_verdict(&known, NULL)
                    && probe_backlight_retry("the screen went dark while an rgb "
                                             "map was being driven, so a pin "
                                             "this trial drove controls the "
                                             "lamp", bp)) {
                    *lamp_known = true;
                    *bl_late = true;
                }
                return RGBT_LAMP;
            }
            if (saw == PL_RGB_SAW_BACKLIGHT) {
                int bp = c->sig[pl_backlight_slot(PL_BUS_RGB)];
                probe_emitf("{\"t\":\"note\",\"msg\":\"the panel lit while %s "
                            "was being driven. Taking it down and finding which "
                            "of the %d pins it was.\",\"id\":\"%s\","
                            "\"names\":%d}", c->id, npins, c->id, bp);
                probe_panel_down();
                if (probe_backlight_retry("the operator reported the backlight "
                                          "coming on during an rgb trial", bp)) {
                    *lamp_known = true;
                    *bl_late = true;
                }
                nsaw = PL_RGB_SAW_DARK;     /* bounded to once a run */
                /* This costs no rung of the correction ladder: nothing about
                 * the timing was described, and the question that was answered
                 * was about the lamp. Bounded anyway, because the option is
                 * gone from the list now and cannot be chosen twice. */
                fix--;
                continue;                   /* draw it again and ask again */
            }
            if (saw == PL_RGB_SAW_NOTHING) {
                break;                      /* the pixel clock, next */
            }
            /* Something is on the glass, which already proves more than any
             * spi or i80 trial can prove short of a verdict: the clock is on
             * the right pin, DE is on the right pin, and sixteen colour lines
             * are landing somewhere. Correct what was described. */
            const char *what = NULL;
            if (fix < PL_RGB_CORRECTIONS
                && pl_rgb_correct(&t, (pl_rgb_saw_t) saw, fix, &what)) {
                /* A correction may change the active size, and on this bus the
                 * frame buffer IS that size - so the map the strips are drawn
                 * against has to move with it. Leaving them apart would draw
                 * an 800-pixel row into a 480-pixel buffer, which the driver
                 * clips, and the operator would then be describing a picture
                 * that was cropped by us rather than by the panel. */
                trial.width = (int16_t) t.h_res;
                trial.height = (int16_t) t.v_res;
                probe_emitf("{\"t\":\"rgb_fix\",\"id\":\"%s\",\"saw\":\"%s\","
                            "\"attempt\":%d,\"did\":\"%s\",\"pclk_hz\":%d,"
                            "\"size\":\"%dx%d\"}",
                            c->id, pl_rgb_saw_value(saw), fix + 1, what,
                            t.pclk_hz, t.h_res, t.v_res);
                continue;
            }
            /* The ladder is spent and a picture is still there. That is a
             * finding, not a failure: the pin map is right and this build's
             * generic timing is not good enough for this glass. Reporting it
             * as "nothing fitted" would throw away the only hard fact the run
             * has. */
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"saw\":\"%s\","
                        "\"msg\":\"pixels are reaching the panel and the timing "
                        "corrections this build knows have run out. The pin map "
                        "is right - a wrong pixel clock or DE pin shows nothing "
                        "at all - and what is left is a timing number nobody has "
                        "written down for this panel\"}",
                        c->id, pl_rgb_saw_value(saw));
            return RGBT_CLOSE;
        }
        probe_panel_down();
    }
    return RGBT_NOTHING;
}

bool probe_discover(void)
{
    if (PROBE_CANDIDATE_COUNT == 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no candidate pin maps compiled in\"}");
        return false;
    }
    probe_panel_down();
    /* Consent is per run, not per process: a second `discover` is a second
     * decision, and carrying the first one forward would be answering for
     * somebody. */
    s_rgb_asked = false;
    s_rgb_allowed = false;

    /* Before anything is measured, driven or asked: does the run already know
     * what this is, and is it something this build cannot drive at all?
     *
     * This check costs nothing and is first for that reason. The alternative -
     * and what happened on the 7" board - is a full inventory, a backlight
     * search over nineteen pins in both polarities, six trials and about
     * twenty questions, ending in a verdict naming a 240x240 SPI panel on an
     * 800x480 RGB board. None of that attention buys anything once the bus is
     * known to be out of reach. */
    int mb_sda = -1, mb_scl = -1, mb_count = 0;
    (void) probe_last_i2c_bus(&mb_sda, &mb_scl);
    const probe_board_t *matched = matched_board_file(mb_sda, mb_scl, &mb_count);
    if (mb_count > 1) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d board files share this touch "
                    "bus, so no single one of them is a fact about this board - "
                    "ranking against the corpus instead\"}", mb_count);
    }
    if (matched && file_states_pins(matched)
        && !pl_bus_drivable((pl_bus_t) matched->bus, probe_chip_kind())) {
        /* The refusal has narrowed, and narrowing it is the whole change.
         *
         * It used to say "this build can only drive spi and i80", which was
         * true when it was written and is now true only on a classic ESP32.
         * What has not changed is when it fires: on exact evidence, a board
         * file this run matched, never on a comparison of scores. What it says
         * is now the reason this particular die cannot reach that bus. */
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"%s\","
                    "\"panel\":\"%dx%d\",\"controller\":\"%s\","
                    "\"msg\":\"this board matched its own board file, which "
                    "states a %s panel, and %s. There is no map in the candidate "
                    "set that could be right, so ranking them would be choosing "
                    "the best of the wrong answers.\"}",
                    matched->id, pl_bus_name((pl_bus_t) matched->bus),
                    matched->width, matched->height, matched->controller,
                    pl_bus_name((pl_bus_t) matched->bus),
                    pl_bus_undrivable_why((pl_bus_t) matched->bus,
                                          probe_chip_kind()));
        report_board_file(matched);
        probe_emitf("{\"t\":\"note\",\"msg\":\"that is a result, not a failure: "
                    "the board is identified and the reason it cannot be brought "
                    "up here is named. An rgb panel is driven from the S3's "
                    "LCD_CAM peripheral, which this die does not have - the same "
                    "board on an S3 build would be attempted rather than "
                    "refused.\"}");
        return false;
    }

    probe_emitf("{\"t\":\"disclaimer\",\"msg\":\"This drives GPIO pins on hardware "
                "it has not identified. It refuses pins the chip reserves and "
                "pins measurement says something else is driving, and asks "
                "before the first one - but it is still a guess made with a "
                "soldering-iron-free hand on someone else's board design. Do "
                "not run it on hardware you cannot afford to lose.\"}");
    /* The strength claim used to be part of that sentence and is now its own,
     * because it stopped being true of everything. The backlight search does
     * drive at the weakest setting; an rgb trial hands twenty pins to the
     * LCD_CAM peripheral, which drives them at the default and at a clock. A
     * disclaimer that is inaccurate about the largest risk in the run is worse
     * than one that names it, so the rgb path asks again on its own terms. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight search drives one pin "
                "at a time, or a small group, at the weakest drive strength. An "
                "rgb pin map is different in kind - about 20 pins held "
                "continuously at a pixel clock - so it asks for its own consent "
                "when it comes to one, and never before saying which pins.\"}");

    /* 1 - measure every pin once, so 152 candidates cost one sweep. */
    probe_emitf("{\"t\":\"stage\",\"name\":\"inventory\",\"doing\":\"measuring every "
                "usable pin once, so the whole corpus can be scored against it\"}");
    /* Pins already accounted for by something we have positively identified.
     * A live I2C device on a pin is proof no panel signal shares it - the
     * strongest elimination available, and it costs nothing because the scan
     * already ran. */
    uint64_t spoken_for = 0;
    /* Which answer or measurement claimed each pin. Reporting all of these as
     * "a pin you named as a header" told one operator to re-run without an
     * answer they never gave - the pins had come from the I2C scan. */
    uint64_t claimed_by_header = 0, claimed_by_i2c = 0, claimed_by_finger = 0;
    /* Pins a touch controller drives. Kept apart from spoken_for because the
     * backlight search deliberately ignores that - a backlight enable is
     * often on a header - but must not ignore this: a touch INT line is an
     * output, usually idle high through a pull-up, which is exactly the
     * signature the search accepts. Driving it fights a real driver. */
    uint64_t touch_driven = 0;
    int bus_sda = -1, bus_scl = -1;
    if (probe_last_i2c_bus(&bus_sda, &bus_scl)) {
        spoken_for |= (1ULL << bus_sda) | (1ULL << bus_scl);
        claimed_by_i2c |= (1ULL << bus_sda) | (1ULL << bus_scl);
        probe_emitf("{\"t\":\"note\",\"msg\":\"a device answered on this bus, so "
                    "no panel signal can share those pins - excluding them\","
                    "\"sda\":%d,\"scl\":%d}", bus_sda, bus_scl);
    }

    /* Things only a person can see, and each one accounts for pins that would
     * otherwise look like panel wiring. Cheap to answer, and no instrument
     * here can establish any of them. */
    /* Named-only labels. These explain loading; they never exclude, because a
     * name on a connector does not say which pin is behind it. */
    /* A board carries several of these at once, so ask until there are no
     * more rather than making one of them stand for all of them. */
    static const probe_option_t MARKS[] = {
        {"tf",   "TF / microSD"},
        {"bat",  "BAT / battery"},
        {"spk",  "SPK / speaker"},
        {"uart", "UART1 or a second serial header"},
        {"i2c",  "I2C header"},
        {"gpio", "A GPIO / expansion header"},
        {"done", "That is all of them"},
    };
    int marks = 0;
    bool taken[7] = {false};
    for (int round = 0; round < 6; round++) {
        /* Offer only what has not been picked. Re-listing an answer someone
         * has already given invites them to give it again, which is what
         * happened the first time this ran. */
        probe_option_t left[7];
        int map[7], nleft = 0;
        for (int i = 0; i < 7; i++) {
            if (i != 6 && taken[i]) {
                continue;
            }
            map[nleft] = i;
            left[nleft++] = MARKS[i];
        }
        if (nleft <= 1) {
            break;                          /* only "that is all" remains */
        }
        int pick = probe_ask("board.marks",
                             round == 0 ? "Which of these are printed on the board?"
                                        : "Any others?",
                             PROBE_UI_SELECT, left, nleft, 90000);
        if (pick < 0 || map[pick] == 6) {
            break;
        }
        taken[map[pick]] = true;
        marks++;
        probe_emitf("{\"t\":\"note\",\"msg\":\"%s noted - it accounts for loaded "
                    "pins that are not the panel. Its pins are not identified, "
                    "so nothing is excluded on this alone\"}",
                    MARKS[map[pick]].label);
    }
    if (marks) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d marking(s) noted\"}", marks);
    }

    /*
     * The silkscreen. Two kinds of marking, and only one of them is safe to
     * eliminate on.
     *
     * A label like UART0, I2C, SPK, TF or BAT names a *peripheral*. It says
     * something is there and therefore that some pins are legitimately
     * loaded, but not which - so it adjusts what loading means and nothing
     * more.
     *
     * A number printed next to a header - IO40, IO19 - is different. It is
     * the board telling us that pin is broken out for a user, and a panel's
     * data bus is not broken out to a header. That is a certain match, so it
     * eliminates.
     */
    char line[96];
    if (probe_ask_line("board.headers",
                       "Are GPIO numbers printed next to any headers or pads "
                       "(IO40, IO19...)? Type them separated by spaces, or "
                       "press enter to skip",
                       line, sizeof(line), 120000) == 0) {
        int claimed = 0;
        for (const char *p = line; *p; ) {
            while (*p && (*p < '0' || *p > '9')) {
                p++;                       /* skips the IO / GPIO prefixes too */
            }
            if (!*p) {
                break;
            }
            int v = 0;
            while (*p >= '0' && *p <= '9') {
                v = v * 10 + (*p++ - '0');
            }
            if (v <= 48 && !probe_pin_is_dangerous(v)) {
                spoken_for |= 1ULL << v;
                claimed_by_header |= 1ULL << v;
                claimed++;
            }
        }
        if (claimed) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d pin(s) are broken out to "
                        "headers, so they are not the panel bus - excluded\"}",
                        claimed);
        }
    }

    /* A finger is an instrument, and the operator is already here. Anything
     * that moves under one is the touch subsystem's, not the panel's. */
    static const probe_option_t TOUCHQ[] = {
        {"yes",  "Yes, it has a touchscreen"},
        {"no",   "No touch, or not sure"},
    };
    if (probe_ask("board.touch", "Does the panel have touch? A finger can rule "
                  "pins out that no measurement can", PROBE_UI_BUTTONS,
                  TOUCHQ, 2, 60000) == 0) {
        uint64_t moved = 0;
        int m = probe_touch_moved(&moved, 4);
        if (m > 0) {
            spoken_for |= moved;
            claimed_by_finger |= moved;
            touch_driven |= moved;
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d pin(s) moved under a finger "
                        "and are excluded from panel candidates\"}", m);
        } else if (m == 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing moved. Either the touch "
                        "INT line is not routed to the MCU - which is true of "
                        "some real boards - or the controller does not assert it "
                        "until its bus is initialised. Not a failure.\"}");
        }
    }

    /* Static, not stack. These are ~1.2 kB between them and this function
     * then calls down into the ask machinery, which needs a kilobyte of its
     * own for one line of JSON. A task stack is the wrong place for either. */
    static const char *state[49];
    static int mv[49];
    static probe_pin_reading_t raw[49];
    int loaded = 0, freep = 0;
    for (int p = 0; p < 49; p++) {
        state[p] = probe_pin_observe_ex(p, &mv[p], &raw[p]);
        if (!strcmp(state[p], "free")) {
            freep++;
        } else if (measured_loaded(state[p])) {
            loaded++;
        }
    }
    /* Every pin, with what it actually measured. The summary above says how
     * many pins are loaded; it does not say which, or how, and both of those
     * are what the selection rules are written against. Two rules for picking
     * backlight candidates were written from what a circuit ought to measure
     * and were wrong on real boards - and the evidence that showed it was a
     * handful of numbers that only reached the log by accident, as part of an
     * unrelated I2C note. This makes that evidence the normal output, so a
     * pasted transcript is enough to test a rule against a real board. */
    for (int p = 0; p < 49; p++) {
        if (!state[p] || probe_pin_is_dangerous(p)) {
            continue;               /* never measured, or never ours to drive */
        }
        /* bl_tier is the field that matters now. bl_ok is kept because two
         * recorded runs are read with it, but it only ever meant "not
         * refused outright", and reading it as "would be searched" is the
         * mistake that lost two boards. */
        pl_bl_tier_t bt = pl_backlight_tier(state[p], mv[p], raw[p].mv_up);
        probe_emitf("{\"t\":\"pin\",\"gpio\":%d,\"state\":\"%s\",\"mv\":%d,"
                    "\"up\":%d,\"dn\":%d,\"mv_up\":%d,\"mv_dn\":%d,"
                    "\"driven\":%s,\"bl_ok\":%s,\"bl_tier\":\"%s\"}",
                    p, state[p], mv[p], raw[p].digital_up, raw[p].digital_dn,
                    raw[p].mv_up, raw[p].mv_dn,
                    raw[p].moved ? "true" : "false",
                    bt != PL_BL_NEVER ? "true" : "false",
                    pl_backlight_tier_name(bt));
    }
    probe_emitf("{\"t\":\"inventory\",\"loaded\":%d,\"free\":%d,\"note\":\"loaded "
                "means something is holding or damping the pin. A panel's inputs "
                "are high-impedance, so this ranks candidates - it does not "
                "decide them.\"}", loaded, freep);

    /* 2 - score. A candidate needing a pin the chip reserves is impossible;
     *     everything else is a matter of degree. */
    static int score[PROBE_CANDIDATE_COUNT];
    /* Kept so the backlight filter can be taken back. It is the only filter
     * here resting on a single answer about a single pin, and when it is
     * wrong it removes everything - including the right board. */
    static int score_before_bl[PROBE_CANDIDATE_COUNT];
    bool bl_filtered = false;
    int n_killed = 0, n_reported = 0;
    unsigned pkgver = 0;
#if CONFIG_IDF_TARGET_ESP32
    pkgver = esp_efuse_get_pkg_ver();
#endif
    const pl_chip_t chipkind = probe_chip_kind();
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        pl_fit_t why = PL_FIT_OK;
        int killed_pin = -1;
        score[i] = pl_score_candidate(c->sig, c->data, c->data_width,
                                      (pl_bus_t) c->bus, chipkind, pkgver,
                                      state, spoken_for, &why, &killed_pin);
        bool impossible = (score[i] < 0);
        bool killed_by_answer = (why == PL_FIT_TAKEN);
        /* An answer that eliminates a candidate is worth naming. A wrong
         * header number silently removed the only schematic-verified map for
         * this board in one run, and everything downstream failed because of
         * it with nothing pointing back here. */
        if (impossible && killed_by_answer && n_killed < 8) {
            bool by_header = (claimed_by_header >> killed_pin) & 1ULL;
            const char *by = by_header ? "a pin you named as a header"
                           : ((claimed_by_i2c >> killed_pin) & 1ULL)
                             ? "a pin the I2C scan found a device on"
                             : "a pin that moved under your finger";
            probe_emitf("{\"t\":\"ruled_out\",\"id\":\"%s\",\"by\":\"%s\","
                        "\"pin\":%d,\"note\":\"if that pin is actually part of "
                        "this panel's bus, this candidate should not have been "
                        "removed\"}", c->id, by, killed_pin);
            n_killed += by_header ? 1 : 0;
            n_reported++;
        }
    }
    /* 2a - what the board file already settles.
     *
     * A candidate on a different bus, or declaring a different panel, is not a
     * lower-ranked possibility - it is a contradiction of something a person
     * read off a schematic. Removing them here is what makes the invariant
     * downstream simple enough to be worth stating: no verdict can disagree
     * with the file, because nothing that disagrees is ever tried. */
    int matched_ci = -1;
    if (matched) {
        int cut_by_file = 0;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            const probe_candidate_t *c = &PROBE_CANDIDATES[i];
            if (strcmp(c->id, matched->id) == 0) {
                matched_ci = (int) i;
            }
            if (score[i] < 0) {
                continue;
            }
            if (pl_candidate_agrees((pl_bus_t) c->bus, c->width, c->height,
                                    (pl_bus_t) matched->bus,
                                    matched->width, matched->height)
                != PL_AGREE_OK) {
                score[i] = -1;
                cut_by_file++;
            }
        }
        if (cut_by_file) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d candidate(s) contradict the "
                        "board file this run matched (%s: %s, %dx%d) and are not "
                        "worth an operator's time - a map on the wrong bus, or "
                        "for a different panel, cannot be this board however "
                        "well its pins happen to score\",\"id\":\"%s\"}",
                        cut_by_file, matched->id,
                        pl_bus_name((pl_bus_t) matched->bus),
                        matched->width, matched->height, matched->id);
        }
        if (matched_ci >= 0 && score[matched_ci] >= 0
            && file_states_pins(matched)) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"the board file for %s matched "
                        "this touch bus and states a complete pin map. That is "
                        "not a candidate to rank, it is a fact needing one "
                        "confirmation, so it is tried first whatever it "
                        "scores.\",\"id\":\"%s\"}", matched->id, matched->id);
        }
    }

    /* Only an answer is worth warning about, because only an answer can be
     * taken back. A measurement being wrong is a different problem and this
     * advice does not help with it. */
    if (n_killed) {
        probe_emitf("{\"t\":\"warn\",\"msg\":\"%d candidate(s) were ruled out by "
                    "pins you named as headers, not by measurement. If any of "
                    "those names was wrong, re-run and leave it out.\"}",
                    n_killed);
    }
    (void) n_reported;

    /* 2b - the backlight, before any full pin map. One pin, observable
     *      without pixels, and it cuts the field by an order of magnitude.
     *
     * Tiers, not a filter. "Can this pin be a backlight" turned out to be two
     * questions wearing one answer: whether driving it is safe, and whether
     * it is likely. Only the first can exclude, and it does so for very
     * little - an output that moves, a divider, a rail. Everything else is
     * ordered, safest first, and the corpus frequency ranks pins *within* a
     * tier. A halving group is the unit of risk, so a group never mixes
     * tiers: each tier is searched on its own.
     *
     * This is the correction that cost two boards. Both put their backlight
     * on a pin the old rule refused outright - GPIO2 on the 7", GPIO27 on the
     * 2.4" - and on both the panel lit later, when a trial happened to drive
     * the pin the search had thrown away. See the long note in logic.h. */
    static int bl_tier_pins[PL_BL_FREE + 1][MAX_BL];
    int bl_tier_n[PL_BL_FREE + 1] = {0};
    /* Safest first. This array is the search order and the report order. */
    static const pl_bl_tier_t BL_ORDER[] = {
        PL_BL_FREE, PL_BL_PULLED, PL_BL_UNKNOWN, PL_BL_DRIVEN,
    };
    /* Every pin any board has used as a backlight, not only the survivors' -
     * a candidate can be wrong about the bus and right about the backlight,
     * and the backlight has to be found first or nothing after it is
     * visible. */
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT; f++) {
        if (strcmp(PROBE_PIN_FREQ[f].role, "backlight") != 0) {
            continue;
        }
        int p = PROBE_PIN_FREQ[f].pin;
        /* Deliberately NOT filtered by spoken_for. A backlight enable is
         * commonly broken out to a header as well - GPIO21 on the CYD family
         * is exactly that - so excluding header pins here loses the pin that
         * makes everything afterwards visible. The header rule is about the
         * data bus, and a backlight is not the bus. */
        if (probe_pin_is_dangerous(p) || (touch_driven >> p & 1ULL)
            || pl_pin_boot_strap(probe_chip_kind(), p)
            || (bus_sda >= 0 && (p == bus_sda || p == bus_scl))) {
            continue;
        }
        bl_add(bl_tier_pins, bl_tier_n, p, state[p], mv[p], raw[p].mv_up);
    }
    /* Every candidate's backlight, including maps that were ruled out. A map
     * can be wrong about its bus - or eliminated by a mistaken answer - and
     * still be right about which pin lights the panel, and without a lit
     * panel nothing after this can be judged at all. */
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *cc = &PROBE_CANDIDATES[i];
        int p = cc->sig[pl_backlight_slot((pl_bus_t) cc->bus)];
        if (p < 0 || probe_pin_is_dangerous(p) || (touch_driven >> p & 1ULL)
            || pl_pin_boot_strap(probe_chip_kind(), p)) {
            continue;
        }
        /* What must be excluded is a pin something is *driving*, because
         * driving against it is a short rather than a test - and a mid-rail
         * pin, which is a divider and cannot be a backlight control.
         *
         * Everything else gets a turn, in one order or another, and it has to.
         * Requiring a pin to measure "free" is what made this search useless
         * on a real board: 15 of its 20 pins were loaded, the candidate list
         * came out as exactly the 5 free ones, and GPIO4 - the actual
         * backlight, named outright by the map that later lit the panel - was
         * never in it. Then refusing "held_low" did the same thing again, on
         * the 7" board's GPIO2 and the 2.4" board's GPIO27. */
        bl_add(bl_tier_pins, bl_tier_n, p, state[p], mv[p], raw[p].mv_up);
    }

    /* Rank within each tier by how often the corpus has used that pin as a
     * backlight. Across tiers the order is safety, and likelihood does not
     * get to overrule it. */
    int nbl = 0;
    for (size_t t = 0; t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
        bl_rank(bl_tier_pins[BL_ORDER[t]], bl_tier_n[BL_ORDER[t]]);
        nbl += bl_tier_n[BL_ORDER[t]];
    }

    /* What the board file already knows.
     *
     * Stage 3 matched this touch bus against the boards on file and said so.
     * If one of them names a backlight pin then this is not a search at all,
     * it is a lookup with one confirming question - and it is also the safest
     * test available, because a person has read the schematic. Running the
     * blind search anyway spends the operator's attention on a fact already
     * in the repository. The 7" board is exactly this case: its file says
     * `backlight: 2`, the run matched that file, and then drove nineteen
     * other pins in both polarities. */
    int bl_hint = -1;
    const char *bl_hint_id = NULL;
    if (matched) {
        int p = matched->sig[pl_backlight_slot((pl_bus_t) matched->bus)];
        if (p >= 0 && p <= 48 && !probe_pin_is_dangerous(p)
            && pl_backlight_tier(state[p], mv[p], raw[p].mv_up) != PL_BL_NEVER) {
            bl_hint = p;
            bl_hint_id = matched->id;
        }
    }

    /* One announcement, in search order, covering every pin any phase may
     * drive. A recorded run is checked against this list, so a pin driven
     * later and not named here is a defect - which is why the last tier
     * belongs in it even though most runs never reach it. */
    if (nbl >= 1) {
        char list[224] = "";
        for (size_t t = 0; t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
            const int *pp = bl_tier_pins[BL_ORDER[t]];
            for (int i = 0; i < bl_tier_n[BL_ORDER[t]]
                            && strlen(list) < sizeof(list) - 8; i++) {
                char one[8];
                snprintf(one, sizeof(one), "%s%d", list[0] ? "," : "", pp[i]);
                strlcat(list, one, sizeof(list));
            }
        }
        probe_emitf("{\"t\":\"note\",\"msg\":\"backlight candidates, most likely "
                    "first: %s. These are the only pins about to be driven.\"}",
                    list);
        /* And the reasoning, as data. Order alone does not say why a pin is
         * where it is, and the tier is the whole argument. */
        char tiers[224] = "";
        for (size_t t = 0; t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
            char one[80];
            char pins[56] = "";
            for (int i = 0; i < bl_tier_n[BL_ORDER[t]]
                            && strlen(pins) < sizeof(pins) - 8; i++) {
                char v[8];
                snprintf(v, sizeof(v), "%s%d", i ? "," : "",
                         bl_tier_pins[BL_ORDER[t]][i]);
                strlcat(pins, v, sizeof(pins));
            }
            snprintf(one, sizeof(one), "%s\"%s\":[%s]", t ? "," : "",
                     pl_backlight_tier_name(BL_ORDER[t]), pins);
            strlcat(tiers, one, sizeof(tiers));
        }
        char declared[8] = "";
        if (bl_hint >= 0) {
            snprintf(declared, sizeof(declared), "%d", bl_hint);
        }
        /* Data on one line and prose on another, because both on one exceeds
         * the emit buffer and a truncated line is unparseable. */
        probe_emitf("{\"t\":\"backlight_tiers\",\"declared\":[%s],%s}",
                    declared, tiers);
        probe_emitf("{\"t\":\"note\",\"msg\":\"those tiers are tried in that "
                    "order, and the order is how safe each pin is to drive "
                    "rather than how likely it is to be the answer - likelihood "
                    "only ranks pins within a tier. free follows the internal "
                    "pull-up; pulled lifts partway, which is what a backlight "
                    "behind a pull-down looks like; unknown has no ADC on that "
                    "pin, and absent data is never grounds to exclude; driven "
                    "cannot be lifted at all, and goes %d at a time last.\"}",
                    PL_BL_LAST_RESORT_GROUP);
        if (bl_hint >= 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"the board file for %s matched "
                        "this touch bus and names GPIO %d as its backlight. That "
                        "is not a search, it is a lookup someone read off a "
                        "schematic - so it is confirmed first.\",\"id\":\"%s\","
                        "\"pin\":%d}", bl_hint_id, bl_hint, bl_hint_id, bl_hint);
        }
    }

    /* Remember what a later stage would have to reconsider, if the operator
     * turns out to see a light this pass could not find. The pinned tier is
     * the one the operator may have declined, and the one whose answers are
     * most worth doubting. */
    s_bl_nlast = 0;
    for (int i = 0; i < bl_tier_n[PL_BL_DRIVEN] && s_bl_nlast < MAX_BL; i++) {
        s_bl_last[s_bl_nlast++] = bl_tier_pins[PL_BL_DRIVEN][i];
    }

    int backlight = -1;
    bool rest_lit = false;
    int bl_level = 1;
    if (nbl >= 1 || bl_hint >= 0) {
        probe_emitf("{\"t\":\"stage\",\"name\":\"backlight\",\"doing\":\"finding "
                    "the backlight among %d candidate pins, safest tier first, "
                    "halving within a tier\"}", nbl);

        /* Phase 0 - the lookup. One pin, one question. */
        if (bl_hint >= 0) {
            int one[1] = {bl_hint};
            backlight = find_backlight(one, 1, &rest_lit, &bl_level);
            if (backlight < 0) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"the board file's pin did "
                            "not light anything, so either this is not that "
                            "board or the file is wrong. Searching after "
                            "all.\"}");
            }
        }
        /* Phases 1..4 - one tier at a time, safest first. */
        for (size_t t = 0;
             backlight < 0 && t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
            pl_bl_tier_t tier = BL_ORDER[t];
            int cnt = bl_tier_n[tier];
            if (cnt == 0) {
                continue;
            }
            if (tier == PL_BL_DRIVEN) {
                /* The one tier that is a risk rather than a cost, so it is
                 * the one tier that asks. Reached only when everything safer
                 * has failed, which on both of this project's boards is every
                 * time - and the alternative is not "stay safe", it is
                 * finishing the run blind with every answer taken on a dark
                 * screen. */
                backlight = search_pinned(bl_tier_pins[tier], cnt,
                                          &rest_lit, &bl_level);
                continue;
            }
            probe_emitf("{\"t\":\"note\",\"msg\":\"trying the %d pin(s) in the "
                        "'%s' tier\",\"tier\":\"%s\"}", cnt,
                        pl_backlight_tier_name(tier),
                        pl_backlight_tier_name(tier));
            backlight = find_backlight(bl_tier_pins[tier], cnt,
                                       &rest_lit, &bl_level);
        }

        if (backlight < 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"no candidate pin lit the panel. "
                        "It may be active-low, driven through an IO expander, or "
                        "simply always on - carrying on without this filter\"}");
            probe_emitf("{\"t\":\"warn\",\"msg\":\"WITHOUT A BACKLIGHT EVERY ANSWER "
                        "AFTER THIS IS UNRELIABLE. A candidate can draw a "
                        "perfect image into a dark panel and look like a "
                        "failure. If you saw a brief flash during any trial, "
                        "that trial was working - answer for what you saw, not "
                        "for what is on the glass now. Every question from here "
                        "on carries an option that says the backlight has just "
                        "come on; choosing it goes back and finds the pin.\"}");
        } else {
            probe_emitf("{\"t\":\"verdict\",\"backlight\":%d,\"active\":\"%s\","
                        "\"rest_state\":\"%s\",\"tier\":\"%s\",\"note\":\"polarity "
                        "was measured, not assumed - %s\"}",
                        backlight, bl_level ? "high" : "low",
                        rest_lit ? "lit" : "dark",
                        pl_backlight_tier_name(
                            pl_backlight_tier(state[backlight], mv[backlight],
                                              raw[backlight].mv_up)),
                        rest_lit ? "the panel was already on, so it was found by "
                                   "turning it off" : "found by turning it on");
            probe_backlight_set_verdict(backlight, bl_level, false);
            int cut = 0;
            memcpy(score_before_bl, score, sizeof(score));
            bl_filtered = true;
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
                const probe_candidate_t *bc = &PROBE_CANDIDATES[i];
                int bslot = pl_backlight_slot((pl_bus_t) bc->bus);
                if (score[i] >= 0 && bc->sig[bslot] != backlight) {
                    score[i] = -1;
                    cut++;
                }
            }
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d candidates ruled out by the "
                        "backlight alone\"}", cut);
        }
    }

    /* 3 - present the shortlist before driving anything. */
    probe_emitf("{\"t\":\"stage\",\"name\":\"shortlist\",\"doing\":\"ranking %d "
                "candidate pin maps by how well each agrees with the "
                "measurements\"}", (int) PROBE_CANDIDATE_COUNT);
    int order[TRY_LIMIT];
    int n = 0;
rank_again:
    /* The matched board file first, and not because it scores highest.
     *
     * Scoring ranks maps by how well the pins agree with what was measured,
     * which is evidence. A board file is a different kind of thing: somebody
     * read the schematic and wrote it down. On the 7" run the file was in the
     * pool with 154 harvested maps and lost to six of them, which is the
     * ranking working exactly as designed on an input it should never have
     * been given. One trial settles it either way, and if it draws, the run is
     * over in one question instead of six. */
    if (matched_ci >= 0 && score[matched_ci] >= 0 && file_states_pins(matched)) {
        order[n++] = matched_ci;
        const probe_candidate_t *c = &PROBE_CANDIDATES[matched_ci];
        probe_emitf("{\"t\":\"candidate\",\"rank\":1,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"%s\",\"score\":%d,"
                    "\"source\":\"board file\",\"also_known_as\":\"%s\"}",
                    c->id, c->controller, pl_bus_name((pl_bus_t) c->bus),
                    score[matched_ci], c->aliases);
    }
    /* No touch bus matched a file, but the pin inventory agreed with exactly
     * one. Weaker evidence, and it buys exactly one thing: that map is tried
     * before 154 harvested ones. Nothing is cut, nothing is withheld and no
     * refusal rests on it - see probe_match_boards_by_pins(). */
    if (n == 0) {
        const probe_board_t *pf = probe_pin_matched_file();
        if (pf && file_states_pins(pf)) {
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
                if (strcmp(PROBE_CANDIDATES[i].id, pf->id) != 0
                    || score[i] < 0) {
                    continue;
                }
                order[n++] = (int) i;
                const probe_candidate_t *c = &PROBE_CANDIDATES[i];
                probe_emitf("{\"t\":\"candidate\",\"rank\":1,\"id\":\"%s\","
                            "\"controller\":\"%s\",\"bus\":\"%s\",\"score\":%d,"
                            "\"source\":\"pin inventory\",\"also_known_as\":\"%s\"}",
                            c->id, c->controller,
                            pl_bus_name((pl_bus_t) c->bus), score[i], c->aliases);
                break;
            }
        }
    }
    for (int slot = n; slot < TRY_LIMIT; slot++) {
        int best = -1;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            bool taken = false;
            for (int j = 0; j < n; j++) {
                taken |= (order[j] == (int) i);
            }
            if (!taken && score[i] >= 0 && (best < 0 || score[i] > score[best])) {
                best = (int) i;
            }
        }
        if (best < 0) {
            break;
        }
        order[n++] = best;
        const probe_candidate_t *c = &PROBE_CANDIDATES[best];
        probe_emitf("{\"t\":\"candidate\",\"rank\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"%s\",\"score\":%d,"
                    "\"also_known_as\":\"%s\"}",
                    n, c->id, c->controller, pl_bus_name((pl_bus_t) c->bus),
                    score[best], c->aliases);
    }
    /* An empty field is far more likely to mean a filter was wrong than that
     * a board is unknown, and the backlight filter is the one built on a
     * single answer. It emptied the field once on a board that was in the
     * corpus, schematic-verified, and identified on the next run without it.
     * So back it out and rank again before saying anything so final. */
    if (n == 0 && bl_filtered) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"filtering on the backlight left "
                    "nothing at all, which says more about that answer than "
                    "about this board - no real panel is ruled out by every "
                    "map at once. Putting those candidates back and ranking "
                    "without it.\"}");
        memcpy(score, score_before_bl, sizeof(score));
        bl_filtered = false;
        goto rank_again;
    }
    if (n == 0) {
        /* Nothing drivable fits - which used to be reported as "this wiring is
         * not in the corpus". That is only one of the two things it can mean,
         * and the other one is more likely: 28.6% of the reference set is on a
         * bus this build has no driver for at all, so a board that is in the
         * corpus, and correctly described in it, produces exactly this. Score
         * the off-bus maps with the gate lifted and say which it is.
         *
         * This is the sound half of "the candidates indicate a bus we cannot
         * drive". It never has to compare an off-bus map against an on-bus one
         * - the comparison the long note in logic.h shows cannot be made - it
         * only asks what fits when nothing drivable does. */
        int off_best = -1;
        const probe_candidate_t *off = NULL;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            const probe_candidate_t *c = &PROBE_CANDIDATES[i];
            if (pl_bus_drivable((pl_bus_t) c->bus, chipkind)) {
                continue;
            }
            /* The board file rules these out too. Naming an rgb map as "what
             * fits" on a board whose own file says i80 would be the same
             * mistake in the other direction. */
            if (matched
                && pl_candidate_agrees((pl_bus_t) c->bus, c->width, c->height,
                                       (pl_bus_t) matched->bus, matched->width,
                                       matched->height) != PL_AGREE_OK) {
                continue;
            }
            int sc = pl_score_candidate_any_bus(c->sig, c->data, c->data_width,
                                                (pl_bus_t) c->bus, chipkind,
                                                pkgver, state, spoken_for,
                                                NULL, NULL);
            if (sc > off_best) {
                off_best = sc;
                off = c;
            }
        }
        if (off) {
            probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"%s\","
                        "\"msg\":\"no map this build can drive fits, and %s "
                        "does - a %s panel. This board is not unknown; it is out "
                        "of reach, which is a different answer and a different "
                        "thing to fix.\"}",
                        off->id, pl_bus_name((pl_bus_t) off->bus), off->id,
                        pl_bus_name((pl_bus_t) off->bus));
            probe_emitf("{\"t\":\"note\",\"msg\":\"that is a ranking, not a "
                        "measurement of the bus - nothing on these pins can be "
                        "measured to say which bus they are. What is certain is "
                        "that every map this build could drive was ruled out by "
                        "a pin the chip reserves or an answer given here.\"}");
            return false;
        }
        if (matched) {
            /* Two filters could have done this and they mean opposite things.
             * Say which, because "not in the corpus" is a claim about the
             * repository and the operator can check it. */
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing is left, and this run "
                        "matched the board file for %s - so either that match "
                        "is wrong, or the file disagrees with every map that "
                        "would otherwise have been offered\",\"id\":\"%s\"}",
                        matched->id, matched->id);
        }
        probe_emitf("{\"t\":\"note\",\"msg\":\"every candidate needs a pin this chip "
                    "reserves, so none of them can be this board. That is a real "
                    "answer: this wiring is not in the corpus.\"}");
        return false;
    }

    /* 4 - the panel decides. */
    static const probe_option_t GO[] = {
        {"go",   "Try them, in order"},
        {"stop", "Not now"},
    };
    if (probe_ask("discover.go",
                  "Ready to try these pin maps. Each one drives real pins - "
                  "candidates needing a reserved pin were already discarded",
                  PROBE_UI_BUTTONS, GO, 2, 120000) != 0) {
        return false;
    }

    static const probe_option_t SAW[] = {
        {"bars",    "Clean vertical stripes of colour, side by side"},
        {"colours", "Colour or noise, but not clean stripes"},
        {"flash",   "A picture appeared for an instant, then the screen "
                    "went dark again"},
        {"nothing", "Nothing - the screen stayed as it was"},
        {"again",   "Draw it again"},
        {"stop",    "Stop trying"},
        /* The inverse observation, and until now there was no true answer for
         * it. A panel that was lit and has gone dark has not "stayed as it
         * was" and has not flashed a picture, so an operator watching that
         * happen had to choose something untrue - and one did, which put a
         * verdict on a board that had never drawn. It is always offered,
         * because a map can take the lamp away whether or not the lamp is
         * known, and it never produces a verdict. */
        {"dark",    "The screen went DARK - the backlight turned off"},
        /* Offered only while the lamp is unknown, and last so that every
         * index above it is unchanged. The operator is looking at the panel
         * for the whole run; if the search missed the backlight and a trial
         * happens to drive it, they are the instrument that notices. Asking
         * them to hold that observation until the end of the run, or to fold
         * it into "nothing", is how the last two sessions were lost. */
        {"backlight", "The BACKLIGHT just came on - the screen lit up"},
    };
    /* 7 questions, or 8 while there is still a lamp to find. */
    size_t nsaw = s_bl_known ? 7 : 8;
    /* Whether anything is lighting the panel while these maps are judged. If
     * it is not, a "nothing" answer is about the lamp and not about the map. */
    bool lamp_known = (backlight >= 0);
    bool bl_late = false, had_dark_trials = false;
retry_lit:
    for (int i = 0; i < n; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[order[i]];
        probe_emitf("{\"t\":\"trying\",\"rank\":%d,\"of\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"%s\"}",
                    i + 1, n, c->id, c->controller,
                    pl_bus_name((pl_bus_t) c->bus));
        if (c->bus == BUS_RGB) {
            /* A different bus, a different question, and a different way of
             * being wrong - so a different trial. Folding it into the loop
             * below would mean asking about "clean vertical stripes" on a bus
             * where the informative answers are "it rolls" and "it is shifted",
             * and PROBING.md's rule 2 says what happens then: the honest answer
             * is not on the list, so it gets answered anyway and answered
             * wrongly. */
            rgb_try_t r = try_rgb(c, state, chipkind, pkgver, spoken_for,
                                  &lamp_known, &bl_late);
            if (r == RGBT_STOP) {
                probe_panel_down();
                return false;
            }
            if (r == RGBT_LAMP) {
                had_dark_trials = true;
                if (bl_late) {
                    nsaw = 7;
                }
                continue;
            }
            if (r == RGBT_DREW || r == RGBT_CLOSE) {
                if (!verdict_agrees(c, matched)) {
                    probe_panel_down();
                    continue;
                }
                probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\","
                            "\"controller\":\"%s\",\"exact\":%s,"
                            "\"note\":\"%s\"}",
                            c->id, c->controller,
                            r == RGBT_DREW ? "true" : "false",
                            r == RGBT_DREW
                              ? "the stripes are there and in the right colours "
                                "- the pixel clock, DE, both syncs, the timing "
                                "and the order of all sixteen colour lines are "
                                "right, and on this bus every one of those "
                                "would have shown a different fault"
                              : "pixels are landing where they were addressed, "
                                "so the pin map is the board - a wrong pixel "
                                "clock or DE shows nothing at all. What is left "
                                "is colour order or a timing number, neither of "
                                "which is a wiring fault");
                probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\","
                            "\"controller\":\"%s\",\"bus\":\"rgb\","
                            "\"also_known_as\":\"%s\",\"de\":%d,"
                            "\"vsync\":%d,\"hsync\":%d,\"pclk\":%d,"
                            "\"backlight\":%d,\"data\":[%d,%d,%d,%d,%d,%d,%d,"
                            "%d,%d,%d,%d,%d,%d,%d,%d,%d]}",
                            c->id, c->controller, c->aliases, c->sig[0],
                            c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                            c->data[0], c->data[1], c->data[2], c->data[3],
                            c->data[4], c->data[5], c->data[6], c->data[7],
                            c->data[8], c->data[9], c->data[10], c->data[11],
                            c->data[12], c->data[13], c->data[14], c->data[15]);
                probe_emitf("{\"t\":\"note\",\"msg\":\"the timing above is "
                            "this build's, not this board's - it was seeded from "
                            "the resolution and corrected from what you "
                            "described. Only 2 of the 42 rgb boards in the "
                            "reference set say anything about timing at all, so "
                            "it is worth writing down beside this pin map\"}");
                return true;
            }
            /* Nothing, or a refusal that named itself. Either way this map has
             * not been judged if there was no lamp to judge it by. */
            had_dark_trials |= !lamp_known;
            probe_panel_down();
            continue;
        }
        if (!probe_panel_up_candidate(c) || !probe_bars()) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"this map would not initialise - "
                        "moving on\",\"id\":\"%s\"}", c->id);
            continue;
        }
        int saw;
        do {
            /* Naming the pattern matters: someone who does not know that
             * vertical stripes are the target reads a striped screen as
             * noise, and a correct map gets discarded. */
            saw = probe_ask("discover.saw",
                            "A pattern of vertical colour stripes has just been "
                            "sent to the screen. What do you actually see?",
                            PROBE_UI_BUTTONS, SAW, nsaw, 120000);
            if (saw == 4 && !probe_bars()) {      /* draw it again */
                break;
            }
        } while (saw == 4);
        if (saw == 5 || saw < 0) {
            probe_panel_down();
            return false;
        }
        if (saw == 4) {
            /* "Draw it again" survived the loop above, which means the redraw
             * failed rather than that the operator asked for another. Every
             * test below reads a value that describes the glass, and none of
             * them matches, so this used to fall all the way through to the
             * verdict and report a map that had just stopped drawing as the
             * board. Found while giving the rgb path the same loop; it is the
             * same bug, and it is one line either way. */
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"the panel "
                        "stopped accepting draws part-way through, so there is "
                        "nothing to describe - not a judgement on this map\"}",
                        c->id);
            probe_panel_down();
            continue;
        }
        if (saw == 6) {
            /* Lit, and now dark: something this trial is driving is the lamp,
             * or is holding the lamp's enable at the wrong level. Either way
             * it is a statement about the lamp and not about whether this map
             * can draw, so no verdict comes out of it - the map comes down,
             * which hands the pin back and normally brings the light with it,
             * and the run goes back to the backlight with this trial's pins as
             * the field to look in. */
            int bslot = pl_backlight_slot((pl_bus_t) c->bus);
            int bp = c->sig[bslot];
            probe_emitf("{\"t\":\"note\",\"msg\":\"the panel went dark while %s "
                        "was being driven. That is evidence about the lamp, not "
                        "about this map - a map cannot be judged on a screen it "
                        "has just switched off - so no verdict comes from it. "
                        "Taking the map down, which hands GPIO %d back.\","
                        "\"id\":\"%s\",\"names\":%d}", c->id, bp, c->id, bp);
            probe_panel_down();
            int known_pin = -1, known_level = 1;
            if (probe_backlight_verdict(&known_pin, &known_level)) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"the lamp this run proved "
                            "is GPIO %d, and it is held for every trial from "
                            "here - this map's declared GPIO %d does not "
                            "replace a measurement.\",\"pin\":%d}",
                            known_pin, bp, known_pin);
            } else if (probe_backlight_retry("the screen went dark while a map "
                                             "was being driven, so a pin this "
                                             "trial drove controls the lamp",
                                             bp)) {
                lamp_known = true;
                bl_late = true;
                nsaw = 7;
            }
            /* Judged in the dark either way, so this map has not been judged. */
            had_dark_trials = true;
            continue;
        }
        if (saw == 7) {
            /* The operator saw the lamp come on. That is the observation the
             * search failed to produce, and this trial names the pins that
             * produced it - so go back to the backlight over those, not over
             * the whole field again.
             *
             * The map has to come down first. Driving a pin the panel driver
             * is also driving is two outputs on one pin, which is the one
             * thing §8 of PROBING.md says never to do. */
            int bslot = pl_backlight_slot((pl_bus_t) c->bus);
            int bp = c->sig[bslot];
            probe_emitf("{\"t\":\"note\",\"msg\":\"the panel lit while %s was "
                        "being driven. That map names GPIO %d as its backlight, "
                        "and the trial drove %d pins in all - taking the panel "
                        "down and finding which of them it was.\",\"id\":\"%s\","
                        "\"names\":%d}", c->id, bp, s_bl_ntrial, c->id, bp);
            probe_panel_down();
            if (probe_backlight_retry("the operator reported the backlight "
                                      "coming on during a trial", bp)) {
                lamp_known = true;
                bl_late = true;
            }
            /* Used, once. Whether it found the pin or not, the retry is
             * bounded to one per run, so leaving the option on the screen
             * would be offering something that can no longer do anything. */
            nsaw = 7;
            /* Judged or not, this map was judged on a screen whose lamp state
             * changed underneath the question. Draw it again and ask again. */
            if (!probe_panel_up_candidate(c) || !probe_bars()) {
                continue;
            }
            do {
                saw = probe_ask("discover.saw",
                                "The stripes have been drawn again. What is on "
                                "the screen now?",
                                PROBE_UI_BUTTONS, SAW, nsaw, 120000);
                if (saw == 4 && !probe_bars()) {
                    break;
                }
            } while (saw == 4);
            if (saw == 5 || saw < 0) {
                probe_panel_down();
                return false;
            }
        }
        if (saw == 2) {
            bool lit_now = false;
            /* A flash means the map worked and something turned the panel off
             * again - almost always the backlight, which is a different fault
             * from a dead bus and must not be scored as one.
             *
             * And this map names the pin. Saying "that is a backlight problem"
             * and then running the colour, geometry and orientation tests
             * against a dark panel is what happened on a real board: every
             * answer after this point was taken on an unlit screen and the run
             * ended having established nothing. So light it here. */
            int bslot = pl_backlight_slot((pl_bus_t) c->bus);
            int bp = c->sig[bslot];
            /* Only when the run has no lamp of its own.
             *
             * This ladder holds the pin *this map declares*, and that is the
             * right thing to do exactly once: when nothing better is known.
             * Once a pin has been driven and the panel has been seen to light,
             * that pin is the run's lamp, and reaching in here to hold a
             * different one because the next candidate's file says so is how
             * a screen that had just been got working went dark again on the
             * very next trial - with the operator then judging maps on it. A
             * map's guess does not override a measurement. */
            int have_pin = -1, have_level = 1;
            if (probe_backlight_verdict(&have_pin, &have_level)) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"a flash, and this run "
                            "already knows its lamp: GPIO %d, active %s, which "
                            "is held for every trial. This map declares GPIO "
                            "%d and that is not tried - a measurement outranks "
                            "a map's guess.\",\"pin\":%d}",
                            have_pin, have_level ? "high" : "low", bp, have_pin);
            } else if (bp >= 0 && !probe_pin_is_dangerous(bp)) {
                static const probe_option_t STAYS[] = {
                    {"yes",   "Yes - the picture is on the screen and staying"},
                    {"lit",   "The screen is LIT now, but there is no picture "
                              "on it"},
                    {"dark",  "No - the screen is still dark"},
                    {"stop",  "Stop"},
                };
                for (int lvl = 1; lvl >= 0; lvl--) {
                    probe_emitf("{\"t\":\"note\",\"msg\":\"this map says its "
                                "backlight is on GPIO %d - holding it %s so the "
                                "rest of the run has something to look at\","
                                "\"pin\":%d,\"level\":%d}",
                                bp, lvl ? "high" : "low", bp, lvl);
                    drive_group(&bp, 1, lvl);
                    if (!probe_bars()) {
                        break;
                    }
                    /* Three observations, not two. "No" used to have to carry
                     * both "the screen is dark" and "the screen is lit but the
                     * picture has gone", which are opposite answers about this
                     * pin: the first says it is not the lamp, the second says
                     * it is. Conflating them lost the pin. */
                    int st = probe_ask("bl.hold",
                                       "The backlight pin this map names is now "
                                       "being held on. What is on the screen?",
                                       PROBE_UI_BUTTONS, STAYS, 4, 120000);
                    if (st == 0 || st == 1) {
                        probe_emitf("{\"t\":\"verdict\",\"backlight\":%d,"
                                    "\"active\":\"%s\",\"note\":\"found from the "
                                    "pin map rather than by search - the search "
                                    "had ruled this pin out%s\"}",
                                    bp, lvl ? "high" : "low",
                                    st == 1 ? ". The lamp is this pin; the "
                                              "picture is not there, which is a "
                                              "separate question and is asked "
                                              "again below" : "");
                        lit_now = true;
                        lamp_known = true;
                        bl_late = true;
                        probe_backlight_set_verdict(bp, lvl, true);
                        nsaw = 7;
                        break;
                    }
                    if (st != 2) {
                        probe_panel_down();
                        return false;
                    }
                }
            }
            /* The previous answer was about a dark screen, so it is not an
             * answer about this map. Ask again now the lamp is on, and let
             * the normal handling below judge what is actually drawn. */
            if (lit_now && probe_bars()) {
                do {
                    saw = probe_ask("discover.saw",
                                    "The backlight is now being held on and the "
                                    "stripes have been drawn again. What is on "
                                    "the screen now?",
                                    PROBE_UI_BUTTONS, SAW, nsaw, 120000);
                    if (saw == 4 && !probe_bars()) {
                        break;
                    }
                } while (saw == 4);
                if (saw == 5 || saw < 0) {
                    probe_panel_down();
                    return false;
                }
            }
            if ((saw == 2 || saw == 3) && verdict_agrees(c, matched)) {
                probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\","
                            "\"controller\":\"%s\",\"exact\":false,\"note\":\"a "
                            "flash means this map drew successfully - the panel "
                            "going dark afterwards is a backlight problem, not "
                            "a bus one\"}", c->id, c->controller);
                return true;
            }
        }
        if (saw == 3) {
            /* "Nothing" on an unlit panel is not a statement about this map.
             * Remember it, so that if the lamp is found later these maps get
             * a second look instead of staying discarded. */
            had_dark_trials |= !lamp_known;
            probe_panel_down();
            continue;
        }
        if (saw == 1) {
            /* Colour without structure, or a blank glow: the bus initialised,
             * so this map is probably right and a setting is wrong. Work
             * through those before discarding a candidate that may be it. */
            probe_rescue_white();
        }
        /* Bars, or colour without structure. Either way pixels are landing,
         * which is the thing 6e24 possibilities were hiding. */
        if (!verdict_agrees(c, matched)) {
            probe_panel_down();
            continue;
        }
        probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\",\"controller\":\"%s\","
                    "\"exact\":%s,\"note\":\"%s\"}",
                    c->id, c->controller, saw == 0 ? "true" : "false",
                    saw == 0 ? "pixels land and the data lines are in the right "
                               "order - this pin map is the board"
                             : "pixels land, so the pin set, WR and DC are right "
                               "and only the data line order is wrong - a "
                               "cosmetic error, not a wiring one");
        if (c->bus == BUS_SPI) {
            probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\",\"controller\":\"%s\","
                        "\"bus\":\"spi\",\"also_known_as\":\"%s\",\"sck\":%d,"
                        "\"mosi\":%d,\"miso\":%d,\"cs\":%d,\"dc\":%d,\"rst\":%d,"
                        "\"backlight\":%d}",
                        c->id, c->controller, c->aliases, c->sig[0], c->sig[1],
                        c->sig[2], c->sig[3], c->sig[4], c->sig[5], c->sig[6]);
        } else {
            probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\",\"controller\":\"%s\","
                        "\"bus\":\"i80\",\"also_known_as\":\"%s\",\"wr\":%d,\"rd\":%d,"
                        "\"dc\":%d,\"cs\":%d,\"rst\":%d,\"backlight\":%d}",
                        c->id, c->controller, c->aliases, c->sig[0], c->sig[1],
                        c->sig[2], c->sig[3], c->sig[4], c->sig[5]);
        }
        return true;
    }
    /* Out of maps, and nothing appeared - on a panel nothing was lighting.
     *
     * That is the inferred trigger, and it is the one that matters most: the
     * operator answered "nothing" to every trial, which reads as a fact about
     * 154 pin maps and is a fact about the lamp. Going back here is the
     * difference between finishing with "this wiring is not in the corpus" and
     * finishing with a working panel. The retry is bounded to once a run, so
     * this cannot loop. */
    if (!lamp_known && had_dark_trials
        && probe_backlight_retry("every candidate map was judged on a panel "
                                 "with no backlight, and none of them showed "
                                 "anything - which says more about the lamp "
                                 "than about the maps", -1)) {
        lamp_known = true;
        bl_late = true;
    }

    /* If the lamp was only found part-way down the list, every map judged
     * before it was judged on a dark screen - including, on a real board, the
     * three ranked above the one that finally drew. Those answers say nothing
     * about those maps, so they are worth exactly one more pass. */
    if (bl_late && had_dark_trials) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight was only found "
                    "part-way down this list, so every map tried before it was "
                    "judged on a dark screen. Those answers were about the lamp, "
                    "not about the wiring - going back over them once with the "
                    "panel lit.\"}");
        had_dark_trials = false;
        goto retry_lit;
    }

    /* Out of candidates is not the end of the road - the best-scoring map may
     * be correct with one setting wrong, and that is a shorter list than
     * another candidate. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"no candidate showed anything. The best "
                "map may still be right with a setting wrong, so working "
                "through those before giving up\"}");
    probe_emitf("{\"t\":\"note\",\"msg\":\"and one thing this outcome can mean "
                "that no measurement here would show: %s\"}",
                probe_chip_kind() == PL_CHIP_S3
                  ? "12.4% of the reference set is qspi, mipi-dsi or i2c, and "
                    "no build here drives any of those. A panel on one of them "
                    "looks exactly like every map failing, because that is what "
                    "it is"
                  : "28.6% of the reference set is rgb, qspi, mipi-dsi or i2c. "
                    "This chip has no LCD_CAM peripheral, so the 16.2% that is "
                    "rgb is out of reach here and would have been attempted on "
                    "an S3");
    if (probe_panel_up_candidate(&PROBE_CANDIDATES[order[0]])) {
        return probe_rescue_white();
    }
    return false;
}
/* @req end */
