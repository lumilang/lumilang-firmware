/* @req SEC-44. The lists are values.json's `design`, in the engine's ids (plugin/test/test_ai_panel.py compares them). */
#include "design_gate.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* What a value stands for, by the object it stands in and its name there. Those up to GLOBALS are objects with rules of their own. */
typedef enum {
    ANY, DOCUMENT, ICONS, PUSHED, PUSHED_ICON, PICTURE, ON, ACTION, NAMED, SET, GLOBALS,
    EMIT, TYPE, KIND, DATA, CHOICE, REFUSED,
    SHOWN = 32,        /* its string is shown as it stands, but for what is in braces */
    EXPRESSION = 64,   /* its string is an expression without braces */
} place_t;

/* For each object, in the order above: what the value of any other name stands for, then the names with a rule. */
static const struct { uint8_t name, value; } RULES[] = {
    {0, ANY}, {LUMIK_SRC, PICTURE}, {LUMIK_ON, ON}, {LUMIK_TYPE, TYPE}, {LUMIK_KIND, KIND}, {LUMIK_SET, SET}, {LUMIK_CLASSES, NAMED}, {LUMIK_PUSHED, NAMED},
        {LUMIK_GLOBALS, GLOBALS}, {LUMIK_NAV, REFUSED}, {LUMIK_PROVIDER, REFUSED}, {LUMIK_TOUCH_ACTION, REFUSED}, {LUMIK_TEXT, SHOWN}, {LUMIK_NOTE, SHOWN},
        {LUMIK_ALT, SHOWN}, {LUMIK_PLACEHOLDER, SHOWN}, {LUMIK_OPTIONS, SHOWN}, {LUMIK__, EXPRESSION}, {LUMIK_EXPR, EXPRESSION},
    {0, REFUSED}, {LUMIK_LUMILANG, ANY}, {LUMIK_ID, ANY}, {LUMIK_CLASSES, NAMED}, {LUMIK_ICONS, ICONS}, {LUMIK_GLOBALS, GLOBALS}, {LUMIK_ROOT, ANY}, {LUMIK_LAYERS, ANY}, {LUMIK_STILL, ANY},
    {0, REFUSED}, {LUMIK_PUSHED, PUSHED},
    {0, PUSHED_ICON},
    {0, REFUSED}, {LUMIK_DATA, DATA},
    {0, REFUSED}, {LUMIK_DATA, DATA}, {LUMIK__, EXPRESSION}, {LUMIK_THEN, CHOICE}, {LUMIK_ELSE, CHOICE},
    {0, ACTION}, {LUMIK_SRC, REFUSED}, {LUMIK_TYPE, REFUSED}, {LUMIK_KIND, REFUSED}, {LUMIK_ON, REFUSED}, {LUMIK_NAV, REFUSED}, {LUMIK_PROVIDER, REFUSED}, {LUMIK_TOUCH_ACTION, REFUSED},
    {0, REFUSED}, {LUMIK_EMIT, EMIT}, {LUMIK_SET, SET}, {LUMIK__, EXPRESSION}, {LUMIK_EXPR, EXPRESSION}, {LUMIK_DIRECTION, ANY}, {LUMIK_DEBOUNCE, ANY}, {LUMIK_THROTTLE, ANY},
        {LUMIK_DURATION, ANY}, {LUMIK_TIMING_FUNCTION, ANY}, {LUMIK_REPEAT, ANY}, {LUMIK_ALTERNATE, ANY}, {LUMIK_ARC_COLOR, ANY}, {LUMIK_BACKGROUND_COLOR, ANY},
        {LUMIK_BACKGROUND_OPACITY, ANY}, {LUMIK_BORDER_COLOR, ANY}, {LUMIK_BORDER_RADIUS, ANY}, {LUMIK_COLOR, ANY}, {LUMIK_OPACITY, ANY}, {LUMIK_ROTATE, ANY},
        {LUMIK_SCALE, ANY}, {LUMIK_TINT, ANY}, {LUMIK_TRACK_COLOR, ANY},
    {0, ANY}, {0, ANY}, {0, ANY},   /* NAMED, SET, GLOBALS: the design chooses the names */
    {0, 0},
};

static const uint8_t KINDS[] = {
    LUMIVV_BOX, LUMIVV_ROW, LUMIVV_COL, LUMIVV_SPACER, LUMIVV_LABEL, LUMIVV_BUTTON, LUMIVV_ARC, LUMIVV_BAR, LUMIVV_SLIDER, LUMIVV_TOGGLE, LUMIVV_SCALE, LUMIVV_LINE,
    LUMIVV_POLYGON, LUMIVV_IMAGE, LUMIVV_REPEAT, LUMIVV_SHAPES, LUMIVV_INPUT, LUMIVV_PATH, LUMIVV_CUBOID, LUMIVV_PRISM, LUMIVV_EXTRUSION, LUMIVV_FACE, LUMIVV_POLYLINE,
};
static const uint8_t INPUT_KINDS[] = {LUMIVV_TEXT, LUMIVV_NUMBER, LUMIVV_SELECT, LUMIVV_SEGMENTED, LUMIVV_MULTISELECT};

static unsigned rule(unsigned place, int name)
{
    unsigned at = 0;
    for (; place; place--) while (RULES[++at].name) {}
    unsigned other = RULES[at].value;
    while (RULES[++at].name) if (RULES[at].name == name) return RULES[at].value;
    return other;
}

static bool begins(const char *text, const char *with) { return !strncmp(text, with, strlen(with)); }

/* How many letters, digits, _ and - a text begins with. */
static size_t name_span(const char *text)
{
    size_t length = 0;
    while (isalnum((unsigned char) text[length]) || text[length] == '_' || text[length] == '-') length++;
    return length;
}

/* Past an icon's name (`mdi:lamp`, `play`: no address), in quotes and spaces when `quoted`; NULL when none stands there. */
static const char *past_icon(const char *text, bool quoted)
{
    if (quoted && *(text += strspn(text, " \t\r\n")) != '\'') return NULL;
    text += quoted;
    if (begins(text, "mdi:")) text += 4;
    size_t length = name_span(text);
    text += length;
    if (length - 1 >= 64 || (quoted && *text != '\'')) return NULL;
    return quoted ? text + 1 + strspn(text + 1, " \t\r\n") : text;
}

/* An icon's name, or `{… ? 'a' : 'b'}`, whose names both stand there. */
static bool picture(const char *text)
{
    if (*text == '{') {
        size_t condition = strcspn(++text, "{}?:'");
        return condition && text[condition] == '?' && (text = past_icon(text + condition + 1, true)) && *text == ':' &&
               (text = past_icon(text + 1, true)) && !strcmp(text, "}");
    }
    return (text = past_icon(text, false)) && !*text;
}

/* A name the service hears: none by which the panel's own pages move, nor one a value could turn into them. */
static bool verb(const char *text)
{
    return !begins(text, "nav.") && !begins(text, "sys.") && strcmp(text, "home") && strcmp(text, "exit") && strcmp(text, "quit") &&
           (!strchr(text, '{') || (name_span(text) && text[name_span(text)] == '.'));
}

/* Of the panel's values (`g.`) only the time may be read; `tick` is an old name of one. */
static bool reads_panel(const char *text, unsigned value)
{
    bool braces = value & EXPRESSION;
    for (char before = '\0'; *text; before = *text++) {
        size_t length = 0;
        while (isalnum((unsigned char) text[length]) || text[length] == '_' || text[length] == '.') length++;
        if ((braces || !(value & SHOWN)) && begins(text, "g.") && !begins(text, "g.time.")) return true;
        if (braces && length == 4 && begins(text, "tick") && before != '/') return true;
        text += length;
        if (!*text) break;
        braces |= *text == '{';
    }
    return false;
}

/* Base64 with at most two `=` at its end. */
static bool pixels(const char *text)
{
    size_t length = 0;
    while (isalnum((unsigned char) text[length]) || text[length] == '+' || text[length] == '/') length++;
    return length && strspn(text + length, "=") < 3 && !text[length + strspn(text + length, "=")];
}

/* Whether `text` may stand at `place`; `open`: any text may. */
static bool text_fits(const char *text, unsigned place, bool open)
{
    switch (place) {
    case EMIT: return verb(text);
    case PICTURE: return picture(text);
    case CHOICE: return *text != '{' && picture(text);
    case DATA: return pixels(text);
    default: return open;
    }
}

static bool text_good(const luminode_doc_t *design, uint16_t handle, unsigned value, bool open)
{
    int word = luminode_vocab(design, handle);
    unsigned place = value % SHOWN, length;
    bool escaped = luminode_meta(design, handle) & LUMINODE_F_ESCAPED;
    if (place == KIND && (escaped || word == LUMIVV_PASSWORD || word == LUMIVV_PIN)) return false;
    if (place == TYPE) return word && memchr(KINDS, word, sizeof KINDS);
    const char *text = luminode_program(design, handle), *span = text ? text : luminode_span(design, handle, &length);
    char *plain = NULL;
    if (!span) return !place;   /* a length or a colour */
    if (escaped) {
        length = strlen(span);
        if (!(plain = malloc(length + 1)) || luminode_decode(span, length, plain, length + 1) < 0) {
            free(plain);
            return false;
        }
        span = plain;
    }
    bool good = text_fits(span, place, open) && !reads_panel(span, value);
    free(plain);
    return good;
}

/* An object as it begins: a picture is its pixels or a whole choice, an icon sent along is not empty, an input asks for nothing secret. */
static bool object_good(const luminode_doc_t *design, uint16_t handle, unsigned place)
{
    unsigned members = luminode_len(design, handle);
    if (place == PICTURE) return members == (luminode_get(design, handle, LUMIK_DATA) ? 1 : 3);
    if (place == PUSHED_ICON) return members;
    uint16_t kind = luminode_get(design, handle, LUMIK_KIND), type = luminode_get(design, handle, LUMIK_TYPE);
    return !kind || !type || luminode_vocab(design, type) != LUMIVV_INPUT || memchr(INPUT_KINDS, luminode_vocab(design, kind), sizeof INPUT_KINDS);
}

/* What may stand at `handle`, whose container allows `value`; REFUSED for a name that may not. */
static unsigned value_here(const luminode_doc_t *design, uint16_t handle, unsigned value, bool array)
{
    unsigned place = value % SHOWN, length;
    if (array) {   /* in a list no name is the design's choice */
        return luminode_type(design, handle) == LUMIN_OBJECT && (place == NAMED || place == SET) ? ANY : value;
    }
    const char *name = luminode_key_span(design, handle, &length);
    if ((luminode_meta(design, handle) & LUMINODE_F_KEY_ESC) || (place == GLOBALS && !begins(name, "g.time."))) return REFUSED;
    if ((place == ANY || place == ON) && length == 6 && !memcmp(name, "script", 6)) return REFUSED;
    int key = luminode_key(design, handle);
    value = rule(place, key);
    /* A name the design chose may be one of these too: its string is read the same way. */
    if (place == NAMED) value |= rule(ANY, key) & (SHOWN | EXPRESSION);
    if (place == SET) value |= rule(ANY, key) & EXPRESSION;
    return value;
}

static bool good_here(const luminode_doc_t *design, uint16_t handle, unsigned value)
{
    unsigned place = value % SHOWN;
    int type = luminode_type(design, handle);
    bool open = place == ANY || place == KIND || (place >= ON && place <= GLOBALS && place != ACTION);   /* anything but an object may stand there too */
    if (type == LUMIN_STRING || type == LUMIN_PROGRAM) return text_good(design, handle, value, open);
    if (type == LUMIN_OBJECT) return (place <= GLOBALS || place == KIND) && object_good(design, handle, place);
    return open;
}

bool design_gate(const luminode_doc_t *design)
{
    struct { uint16_t end; uint8_t value; bool array; } levels[LUMINODE_MAX_DEPTH + 1];
    unsigned depth = 0;
    uint16_t handle = luminode_root(design);
    if (!handle || luminode_type(design, handle) != LUMIN_OBJECT) return false;
    levels[0].end = design->n;
    levels[0].value = DOCUMENT;
    levels[0].array = true;   /* of the one design */
    for (; handle < design->n; handle = luminode_step(design, handle)) {
        while (handle >= levels[depth].end) depth--;
        unsigned value = value_here(design, handle, levels[depth].value, levels[depth].array);
        if (!good_here(design, handle, value)) return false;
        int type = luminode_type(design, handle);
        if (type < LUMIN_ARRAY || type > LUMIN_OBJECT || luminode_packed(design, handle)) continue;
        depth++;
        levels[depth].end = luminode_end(design, handle);
        levels[depth].value = (uint8_t) (value % SHOWN == KIND && type == LUMIN_OBJECT ? ANY : value);
        levels[depth].array = type == LUMIN_ARRAY;
    }
    return true;
}
