#pragma once
/*
 * System gesture recognition, as a pure function of a stroke.
 *
 * @req UI-3
 *
 * There is no LVGL in this file and none in gesture.c, on purpose and as a
 * hard requirement rather than a preference. Recognition is
 * `(points, geometry, density) -> gesture | none`, so every threshold below is
 * a test rather than a claim: panel/test/test_gesture.c compiles this with cc
 * and asks it the awkward questions in a millisecond, with no board, no
 * emulator and no toolchain. That is what PLG-20 asks of a plugin's own logic
 * and there is no reason the panel's own logic should be held to less.
 *
 * The wiring - where the points come from, what happens when one is
 * recognised, and what is drawn while it is in progress - is panel_gesture.c.
 * The split is the same one lumilang.c and plug.c already make: the part that
 * decides is separable from the part that draws, and only the part that
 * decides is subtle.
 *
 * ------------------------------------------------------------------ the rule
 *
 * The single property everything else hangs off:
 *
 *     A gesture strip is a motion filter, not a touch surface.
 *
 * A press inside a strip is not taken. It goes to the app underneath, and the
 * app is none the wiser. The stroke is claimed only once the finger has
 * travelled inward, perpendicular to the edge, past a threshold and inside a
 * time window - by which point it is not a tap and could not have been meant
 * as one.
 *
 * That is what keeps lumilang/TOUCH.md rule 2 - "touch surfaces must not overlap"
 * - true. A button sitting at the very edge of the panel still receives every
 * tap aimed at it, because nothing is sitting in front of it: the recogniser
 * observes the pointer, it does not intercept it. The only thing an edge costs
 * an app is a *drag* that starts there, which is why the one genuine casualty
 * is a control whose whole interaction is a drag - a slider or an arc against
 * the edge - and why `"gesture": "exclude"` exists for exactly that case.
 */
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    GEST_EDGE_NONE = 0,
    GEST_EDGE_LEFT,
    GEST_EDGE_RIGHT,
    GEST_EDGE_TOP,
    GEST_EDGE_BOTTOM,
} gest_edge_t;

/* Three, and there is no fourth.
 *
 * Android's fourth is recents, and this panel has nothing to put in it. A set
 * runs one app at a time by construction - plug.c's enter() calls the outgoing
 * app's stop() before it asks the incoming one for a view, so apps are opened
 * and closed rather than resident - and PLG-9 settled that deliberately. A
 * recents gesture would open a window onto state this system does not have,
 * and a gesture that lies about what exists is worse than one that is absent.
 * plug_next_app() cycles a table; it is not a stack of live apps and must not
 * be dressed as one. */
typedef enum {
    GEST_NONE = 0,
    GEST_BACK,       /* inward from the left or right edge */
    GEST_HOME,       /* up from the bottom edge */
    GEST_SETTINGS,   /* down from the top edge */
} gest_action_t;

typedef enum {
    /* Nothing is happening, or the press was not in a strip. The app owns the
     * pointer and this recogniser will not ask for it. */
    GEST_PHASE_IDLE = 0,
    /* Pressed inside a strip, not yet claimed. The app *still* owns the
     * pointer: this phase is invisible to everything, and most of them end in
     * IDLE because most presses in a strip are taps on whatever is there. */
    GEST_PHASE_WATCH,
    /* Claimed. The caller takes the pointer away from the app at the moment
     * this is first returned, and draws the overlay from here on. */
    GEST_PHASE_DRAG,
    /* Released past the threshold: act. Returned once, on the release. */
    GEST_PHASE_COMMIT,
    /* Released without committing, or dragged back to the edge. Returned once;
     * the overlay comes off and nothing else happens. */
    GEST_PHASE_CANCEL,
} gest_phase_t;

typedef struct {
    int32_t w, h;      /* panel geometry in device pixels */
    int     dpi;       /* the panel's own density; see lumilang_dpi() */
    bool    round;     /* a round panel is not a small rectangle */
} gest_panel_t;

/*
 * The thresholds, in millimetres, and why each one is that number.
 *
 * Every one of these is a starting value chosen with a reason, not a measured
 * figure. They are here as named constants rather than buried in the code so
 * that changing one is a visible edit and so the host test can state them
 * independently - a test that reads the same constant as the code proves only
 * that C is deterministic.
 */
/* The strip. Deliberately under TOUCH.md's 7 mm floor, which it is allowed to
 * be because it is not a target: nothing is drawn there, nothing is tapped
 * there, and a tap that lands there reaches the app. What it has to be is wide
 * enough that a finger arriving from off the glass lands inside it, and narrow
 * enough that it is a minority of any control an app puts at the edge. 4 mm is
 * a little over half a minimum target. */
#define GEST_STRIP_MM   4.0
/* Inward travel before the stroke is claimed. Equal to the strip width, so the
 * finger has left the strip before anything is taken from the app. */
#define GEST_CLAIM_MM   4.0
/* And it has to happen quickly. A press that sits in the strip for a third of
 * a second and then moves is somebody dragging a control, not somebody
 * swiping in from the bezel. */
#define GEST_CLAIM_MS   300
/* Full commit on travel alone. About a quarter of the short axis of the
 * smallest panel here, which is far enough to be unambiguous and near enough
 * that it does not need a second hand. */
#define GEST_COMMIT_MM  12.0
/* The floor. Below this nothing commits, however fast the finger was moving:
 * come back inside 6 mm of the edge and the gesture is cancelled.
 *
 * This is one constant rather than the two it started as. "Cancel if the
 * finger comes back within 6 mm" and "a fling commits past 6 mm" are the same
 * sentence read from opposite ends, and writing them as separate thresholds
 * produced a branch that could not change an outcome - which the mutation run
 * over panel/test/test_gesture.c found by deleting it and watching every test
 * still pass. Dead code a test cannot see is worse than no code. */
#define GEST_CANCEL_MM   6.0
/* "Still moving", in mm per second. A finger being placed and lifted is under
 * this; a finger being thrown is well over it. */
#define GEST_FLING_MM_S 30.0

typedef struct {
    gest_panel_t panel;

    /* The millimetre thresholds above, resolved once against this panel's
     * density. Public so the wiring can size the strips it draws and so the
     * tree dump can report them - a checker that cannot see the strip cannot
     * reason about it. */
    int32_t strip_px, claim_px, commit_px, cancel_px, fling_px_s;

    /* live stroke state */
    gest_phase_t phase;
    gest_edge_t  edge;
    bool     down;
    int32_t  sx, sy;            /* where the press landed */
    uint32_t st;                /* and when */
    int32_t  travel;            /* inward, perpendicular to the edge; may go negative */
    int32_t  vel_travel;        /* a sample at least GEST_VEL_MS old, for the fling test */
    uint32_t vel_ms;
} gest_t;

/* The window the release speed is measured over. Two consecutive samples are
 * too noisy at a 10 ms loop and a single dropped frame turns a fling into a
 * stop; 20 ms is short enough to still be "at release". */
#define GEST_VEL_MS 20

void gest_init(gest_t *g, const gest_panel_t *panel);

/*
 * One sample of the pointer. `ms` is any monotonic millisecond clock.
 *
 * `excluded` says the press point lies inside a node that claimed its rect
 * back with `"gesture": "exclude"`. It is consulted on the press sample only,
 * and - this is the bound, and it lives here rather than in the caller so that
 * it is covered by the host test - it is honoured for the **left and right**
 * strips only. The bottom and top strips are home and settings: they are how a
 * person leaves an app that has gone wrong, and an app that could switch them
 * off could trap somebody in front of a wall panel. An app may take back the
 * edge that has a fallback; it may not take back the edges that are the
 * fallback.
 *
 * Returns the phase after this sample. COMMIT and CANCEL are returned exactly
 * once, on the release, and persist until the next press.
 */
gest_phase_t gest_feed(gest_t *g, int32_t x, int32_t y, bool pressed,
                       uint32_t ms, bool excluded);

/* Which action a COMMIT means. GEST_NONE in every other phase. */
gest_action_t gest_action(const gest_t *g);

/* How far along, 0..1000, for the overlay to draw. Saturates at 1000: past the
 * commit threshold the overlay says "let go now" and stops growing. */
int gest_progress(const gest_t *g);

/* Whether the overlay should read as committing. The overlay changes colour
 * here, which is the only feedback a person gets before they let go. */
bool gest_will_commit(const gest_t *g);

/* Which strip a point is in, or GEST_EDGE_NONE. Exposed because the wiring
 * needs the same answer to place the overlay, and two implementations of an
 * edge test is two places for it to disagree. */
gest_edge_t gest_edge_at(const gest_t *g, int32_t x, int32_t y);

/* The action an edge carries. */
gest_action_t gest_edge_action(gest_edge_t e);

/*
 * Whether a stroke beginning at this point is allowed to scroll a view.
 * @req UI-5
 *
 * The one place the two recognisers in this panel would otherwise race.
 * lumilang.c claims a stroke as a scroll after 2 mm of travel; this file claims
 * one as a gesture after GEST_CLAIM_MM, which is 4. On a screen with a
 * scrolling container at the bottom the scroll wins on the numbers, and the
 * panel's only guaranteed way home is swallowed - which would make that
 * guarantee depend on whether an app happened to put a list near the bottom
 * edge.
 *
 * So the strip is not shared. Movement that begins inside the bottom strip
 * never scrolls: that strip is offered to this layer alone. A press that does
 * not move is still an ordinary tap on whatever is under it, and a stroke that
 * starts one strip-width higher scrolls normally. There is no deferral and no
 * waiting to see which recogniser gets there first, because a race has a loser
 * and the loser here is somebody standing in front of a wall panel.
 *
 * It is one-sided on purpose, and only the bottom. Home has exactly one place
 * to start from and scrolling has a whole screen of them, so the scarce
 * resource wins. Left and right are back, which rule 18 already requires an
 * on-screen equivalent of, so a horizontal scroll starting at the left edge
 * costs nothing that is not still reachable; the top is settings, which is not
 * an app's escape from anything.
 *
 * The answer is derived from gest_edge_at(), so it is the strip this file
 * actually recognises rather than a second copy of the number. Retune
 * GEST_STRIP_MM and this moves with it; that is asserted rather than assumed
 * in panel/test/test_gesture.c.
 */
bool gest_scroll_allowed(const gest_t *g, int32_t x, int32_t y);

/*
 * ---------------------------------------------------------- the display timeout
 *
 * @req UI-13
 *
 * The other pure function of a stroke, and the reason it is in this file
 * rather than beside the wiring: it has to be asked *before* the recogniser
 * is fed, and keeping the two in one file with no LVGL in it is what lets
 * panel/test/test_gesture.c ask them together, with cc, in a millisecond.
 *
 * What a panel does when nobody has touched it for a while is three states
 * and not two:
 *
 *   ACTIVE  ordinary.
 *   DIM     left alone for a while. Still legible, so a touch here is an
 *           ordinary touch: it reaches whatever is under it, and it is what
 *           brings the panel back. Consuming it would be indefensible on a
 *           board that cannot dim, where a dim panel looks exactly like an
 *           active one and every press would need a second press for a reason
 *           nobody could see.
 *   OFF     the panel is showing nothing anybody could have aimed at, so the
 *           touch that ends it is consumed entirely and reaches nothing.
 *
 * `off` is deliberately not "the backlight goes out". A backlit LCD goes
 * dark; a reflective panel keeps its image without power, so off there means
 * *stop updating* and nothing else, and a timeout written as "turn the
 * backlight off" would do nothing at all on one while looking correct in
 * code. This machine says which state the panel is in; panel_gesture.c asks
 * the board what that state costs it.
 *
 * ------------------------------------------------------- and waking is not a press
 *
 * These panels drive a Samsung television, Sonos zones and Wake-on-LAN. A
 * brush past a sleeping one must not turn the television on, so the touch
 * that wakes the panel is consumed **entirely** - and "entirely" is the
 * load-bearing word, because swallowing only the press is the classic wrong
 * implementation:
 *
 *   - swallow the press and the release still lands, so a button fires on
 *     lift;
 *   - swallow press and release and a drag still becomes a swipe, so waking
 *     with a sideways brush navigates.
 *
 * So from the waking touch until the glass is clear again, every sample is
 * discarded - and discarded *here*, above the recogniser, rather than
 * recognised and then thrown away. A swallowed stroke that had been fed to
 * gest_feed() would leave the edge and back detectors holding half a stroke.
 * The next fresh touch is the first one the panel acts on.
 */
typedef enum {
    PANEL_PRESENT_ACTIVE = 0,
    PANEL_PRESENT_DIM,
    PANEL_PRESENT_OFF,
} panel_present_t;

typedef struct {
    /* Both in milliseconds, and 0 means never - an always-on panel is a
     * legitimate answer and is what a picture frame wants. Where they
     * overlap, off wins: it is checked first. */
    uint32_t dim_ms;
    uint32_t off_ms;

    panel_present_t state;
    uint32_t seen_ms;      /* when a finger was last on the glass */
    bool     down;         /* and whether one is on it now */
    /* ...and whether that finger is the one that woke the panel, in which
     * case nothing it does counts, including letting go. */
    bool     eating;
} wake_t;

/* `ms` is the same monotonic millisecond clock gest_feed() takes, and is the
 * moment the panel starts counting from: a board nobody touches after a boot
 * dims and goes off on the same timers as one nobody touches after a tap. */
void wake_init(wake_t *w, uint32_t dim_ms, uint32_t off_ms, uint32_t ms);

/* The clock moved. Returns the state the panel is now in; call it every pass
 * of the UI loop and act on a change. */
panel_present_t wake_tick(wake_t *w, uint32_t ms);

/*
 * One sample of the pointer, before anything else sees it.
 *
 * Returns whether the sample is to be delivered - to LVGL, and to the
 * recogniser. False means this touch is being consumed: it woke the panel,
 * and it will go on being consumed until it lifts.
 */
bool wake_input(wake_t *w, bool pressed, uint32_t ms);

panel_present_t wake_state(const wake_t *w);

/* Whether a stroke is being consumed right now. For the tree dump and the
 * log: a panel that is eating input should be able to say so. */
bool wake_eating(const wake_t *w);

/* "active", "dim", "off" - one spelling, shared by the log, the @@ protocol
 * and a scenario's expectations, so nothing has to translate. */
const char *wake_present_name(panel_present_t p);
