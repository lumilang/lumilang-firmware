/* @req SEC-44. The lists are values.json's `design`, word for word (plugin/test/test_ai_panel.py compares them). Reading tokens
 * and not a tree, it judges every member, a repeated one too. */
#include "design_gate.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "json_stream.h"

/* What a value stands for, by the object it stands in and its name there. The first ones are objects with rules of their own. */
typedef enum {
    ANY = 'a', DOCUMENT, ICONS, PUSHED, PUSHED_ICON, PICTURE, ON, ACTION, NAMED, SET, GLOBALS,
    EMIT, TYPE, KIND, DATA, TEST, THEN, ELSE,
    REFUSED = '!',
} place_t;

/* The names an object may have, each with what its value stands for (`=` and a place_t; without one, anything), then that of every other name. */
static const struct {
    const char *names;
    char other;
} RULES[] = {
    [ANY - ANY] = {"src=f on=g type=m kind=n set=j classes=i pushed=i globals=i nav=! script=! provider=! touch-action=!", ANY},
    [DOCUMENT - ANY] = {"_ lumilang id classes=i icons=c globals=k root layers still", REFUSED},
    [ICONS - ANY] = {"pushed=d", REFUSED},
    [PUSHED - ANY] = {"", PUSHED_ICON},
    [PUSHED_ICON - ANY] = {"data=o", REFUSED},
    [PICTURE - ANY] = {"data=o $=p then=q else=r", REFUSED},
    [ON - ANY] = {"src=! type=! kind=! on=! nav=! script=! provider=! touch-action=!", ACTION},
    [ACTION - ANY] = {"emit=l set=j $ expr direction debounce throttle duration timing-function repeat alternate arc-color background-color "
                      "background-opacity border-color border-radius color opacity rotate scale tint track-color", REFUSED},
    [NAMED - ANY] = {"", ANY},   /* the design chooses the names in these */
    [SET - ANY] = {"", ANY},
    [GLOBALS - ANY] = {"", ANY},
};
_Static_assert(ICONS == 'c' && PUSHED == 'd' && PICTURE == 'f' && ON == 'g' && NAMED == 'i' && SET == 'j' && GLOBALS == 'k' && EMIT == 'l' &&
               TYPE == 'm' && KIND == 'n' && DATA == 'o' && TEST == 'p' && THEN == 'q' && ELSE == 'r', "RULES names the places by letter");

static const char KINDS[] = "box row col spacer label button arc bar slider toggle scale line polygon image repeat shapes input path cuboid prism "
                            "extrusion face polyline";
static const char INPUT_KINDS[] = "text number select segmented multiselect";
/* Members whose string is shown as it stands, but for what is in braces. */
static const char SHOWN[] = "text note alt placeholder _ options";

enum { TEXT_ROOM = 256, WORD_ROOM = 8 };   /* longer than any name or word a list holds */

typedef struct {
    uint8_t place;
    bool array;
    uint8_t next;                    /* what the value that comes stands for, and how a string there is read */
    bool shown, expression;
    bool input, strange_kind;        /* its type is `input`; its kind is none a design may have */
    uint8_t parts;                   /* of a picture: a bit for each of DATA, TEST, THEN, ELSE */
} level_t;

struct design_gate {
    json_stream_t *stream;
    bool refused, begun;
    bool inside, braces;             /* a name or string has begun; it is read as an expression from here on */
    uint8_t depth, fill;             /* `fill`: the `=` at the end of a picture's data */
    level_t levels[JSON_STREAM_TOKEN_LEVELS];
    char before, word[WORD_ROOM + 1], text[TEXT_ROOM];   /* of a word and a text, the beginning; the lengths are of the whole */
    size_t word_length, text_length;
};

static bool begins(const char *text, const char *with) { return !strncmp(text, with, strlen(with)); }

/* What a list says of a word: the letter behind its `=`, ANY where it has none, 0 where the list lacks it. */
static char listed(const char *words, const char *word, size_t length)
{
    while (*words) {
        size_t span = strcspn(words, " =");
        bool same = span == length && !memcmp(words, word, length);   /* every listed word is shorter than what is kept of one */
        words += span;
        if (same) return *words == '=' ? words[1] : ANY;
        words += strspn(words + strcspn(words, " "), " ") + strcspn(words, " ");
    }
    return 0;
}

/* How many letters, digits, _ and - a text begins with. */
static size_t name_span(const char *text)
{
    size_t length = 0;
    while (isalnum((unsigned char) text[length]) || text[length] == '_' || text[length] == '-') length++;
    return length;
}

/* Past an icon's name (`mdi:lamp`, `play`: no address), or NULL. */
static const char *past_icon(const char *text)
{
    if (begins(text, "mdi:")) text += 4;
    size_t length = name_span(text);
    return length - 1 < 64 ? text + length : NULL;
}

/* Past an icon's name in quotes and the spaces around it. */
static const char *past_quoted_icon(const char *text)
{
    static const char SPACES[] = " \t\r\n";
    text += strspn(text, SPACES);
    if (*text != '\'' || !(text = past_icon(text + 1)) || *text != '\'') return NULL;
    return text + 1 + strspn(text + 1, SPACES);
}

/* An icon's name, or `{… ? 'a' : 'b'}`, whose names both stand there. */
static bool picture(const char *text)
{
    if (*text == '{') {
        size_t condition = strcspn(++text, "{}?:'");
        return condition && text[condition] == '?' && (text = past_quoted_icon(text + condition + 1)) && *text == ':' &&
               (text = past_quoted_icon(text + 1)) && !strcmp(text, "}");
    }
    return (text = past_icon(text)) && !*text;
}

/* A name the service hears: none by which the panel's own pages move, nor one a value could turn into them. */
static bool verb(const char *text)
{
    return !begins(text, "nav.") && !begins(text, "sys.") && !listed("home exit quit", text, strlen(text)) &&
           (!strchr(text, '{') || (name_span(text) && text[name_span(text)] == '.'));
}

/* The next byte of a string, 0 at its end. Of the panel's values (`g.`) only the time may be read; `tick` is an old name of one. */
static void read_words(design_gate_t *gate, char one, bool shown)
{
    if (isalnum((unsigned char) one) || one == '_' || one == '.') {
        if (gate->word_length < WORD_ROOM) gate->word[gate->word_length] = one;
        gate->word_length++;
        return;
    }
    gate->word[gate->word_length < WORD_ROOM ? gate->word_length : WORD_ROOM] = '\0';
    if (begins(gate->word, "g.") && !begins(gate->word, "g.time.")) gate->refused |= gate->braces || !shown;
    if (!strcmp(gate->word, "tick") && gate->before != '/') gate->refused |= gate->braces;
    gate->word_length = 0;
    gate->before = one;
    gate->braces |= one == '{';
}

/* A picture's pixels, of any length: base64 with at most two `=` at its end. */
static void read_data(design_gate_t *gate, char one)
{
    bool fill = one == '=';
    gate->fill += fill;
    gate->refused |= fill ? gate->fill > 2 || gate->fill > gate->text_length : gate->fill || !(isalnum((unsigned char) one) || one == '+' || one == '/');
}

static void name_ended(design_gate_t *gate, level_t *level)
{
    const char *name = gate->text;
    size_t length = gate->text_length;
    char next = listed(RULES[level->place - ANY].names, name, length);
    level->next = next ? next : RULES[level->place - ANY].other;
    level->shown = level->place != SET && listed(SHOWN, name, length);
    level->expression = listed("$ expr", name, length);
    if (level->next >= DATA && level->next <= ELSE) level->parts |= 1u << (level->next - DATA);
    gate->refused |= level->next == REFUSED || (level->place == GLOBALS && !begins(name, "g.time."));
}

static bool string_refused(const design_gate_t *gate, level_t *level)
{
    const char *text = gate->text;
    size_t length = gate->text_length;
    if (level->next == ANY || level->next == TEST || (level->next >= ON && level->next <= GLOBALS && level->next != ACTION)) return false;
    if (level->next == DATA) return !length;
    if (level->next == KIND) {
        level->strange_kind |= !listed(INPUT_KINDS, text, length);
        return listed("password pin", text, length);
    }
    if (strlen(text) != length) return true;   /* longer than what is kept of it, or a NUL in it */
    switch (level->next) {
    case TYPE:
        level->input |= !strcmp(text, "input");
        return !listed(KINDS, text, length);
    case ACTION: case EMIT: return !verb(text);
    case PICTURE: return !picture(text);
    case THEN: case ELSE: return *text == '{' || !picture(text);
    }
    return true;   /* an object stands here */
}

/* Bytes of a name or a string. */
static void read_text(design_gate_t *gate, level_t *level, bool name, const char *data, size_t length, bool last)
{
    if (!gate->inside) {
        gate->text_length = gate->word_length = gate->fill = 0;
        gate->before = '\0';
        gate->braces = !name && level->expression;
        gate->inside = true;
    }
    for (size_t index = 0; index < length; index++) {
        if (gate->text_length < TEXT_ROOM - 1) gate->text[gate->text_length] = data[index];
        if (!name) read_words(gate, data[index], level->shown);
        if (!name && level->next == DATA) read_data(gate, data[index]);
        gate->text_length++;
    }
    if (!last) return;
    gate->text[gate->text_length < TEXT_ROOM ? gate->text_length : TEXT_ROOM - 1] = '\0';
    gate->inside = false;
    if (name) {
        name_ended(gate, level);
    } else {
        read_words(gate, '\0', level->shown);
        gate->refused |= string_refused(gate, level);
    }
}

/* A number, true, false, null or an array where the list asks for a string or an object. */
static bool other_refused(level_t *level)
{
    level->strange_kind |= level->next == KIND;
    return level->next != ANY && level->next != KIND && (level->next < ON || level->next > GLOBALS || level->next == ACTION);
}

static void open_level(design_gate_t *gate, level_t *level, bool array)
{
    level_t inner = {.place = DOCUMENT, .array = array, .next = ANY};
    if (level) {
        gate->refused |= (array || level->next > GLOBALS) && other_refused(level);
        inner.place = level->next > GLOBALS ? ANY : level->next;
        inner.shown = level->shown;
        inner.expression = level->expression;
    } else {
        gate->refused |= array || gate->begun;   /* a document is one object */
        gate->begun = true;
    }
    if (gate->depth == JSON_STREAM_TOKEN_LEVELS) gate->refused = true;
    else gate->levels[gate->depth++] = inner;
}

static bool closed_refused(const level_t *level)
{
    return !level->array && ((level->place == PICTURE && level->parts != 1 && level->parts != 14) || (level->place == PUSHED_ICON && !level->parts) ||
                             (level->input && level->strange_kind));
}

static void on_token(void *context, json_stream_token_t token, const char *data, size_t length, bool last)
{
    design_gate_t *gate = context;
    level_t *level = gate->depth ? &gate->levels[gate->depth - 1] : NULL;
    if (gate->refused) return;
    if (token == JSON_STREAM_TOKEN_OBJECT || token == JSON_STREAM_TOKEN_ARRAY) {
        open_level(gate, level, token == JSON_STREAM_TOKEN_ARRAY);
    } else if (!level) {
        gate->refused = true;
    } else if (token == JSON_STREAM_TOKEN_CLOSE) {
        gate->refused = closed_refused(level);
        gate->depth--;
    } else if (token == JSON_STREAM_TOKEN_NAME || token == JSON_STREAM_TOKEN_STRING) {
        read_text(gate, level, token == JSON_STREAM_TOKEN_NAME, data, length, last);
    } else {
        gate->refused = other_refused(level);
    }
}

design_gate_t *design_gate_open(void)
{
    design_gate_t *gate = calloc(1, sizeof *gate);
    if (gate && !(gate->stream = json_stream_open_tokens(on_token, gate))) {
        free(gate);
        gate = NULL;
    }
    return gate;
}

bool design_gate_feed(design_gate_t *gate, const char *text, size_t length)
{
    gate->refused |= !json_stream_feed(gate->stream, text, length);
    return !gate->refused;
}

bool design_gate_close(design_gate_t *gate)
{
    bool good = !gate->refused && gate->begun && json_stream_end(gate->stream) && !gate->refused;
    json_stream_close(gate->stream);
    free(gate);
    return good;
}
