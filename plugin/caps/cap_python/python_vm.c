/* A script's interpreter and its `lumilang` core, one at a time: the document's or a session's (python_dev_vm.c),
 * routed by the python_route_t it started with; its handlers rooted in the VM state, every call guarded by a
 * budget and an abort point. @req PLG-102 @req PLG-124 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "py/compile.h"
#include "py/gc.h"
#include "py/lexer.h"
#include "py/nlr.h"
#include "py/obj.h"
#include "py/objlist.h"
#include "py/objstr.h"
#include "py/parse.h"
#include "py/runtime.h"
#include "py/smallint.h"
#include "py/stackctrl.h"

#include "python_vm.h"
#include "python_lumilang_core.h"

/* The handlers live in the VM state, so the collector finds them and mp_deinit() drops them. */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_verbs);
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_timers);
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_frame);

static const python_route_t *s_route = &PYTHON_DOCUMENT_ROUTE;
static bool s_up;        /* mp_init() ran and mp_deinit() has not */
static bool s_running;   /* up, and no handler failed since */
static bool s_in_call;   /* a top level or handler is running: only then does a budget count */
static bool s_between;   /* see python_vm_between_calls() */
static uint32_t s_handlers_run;
static struct { uint32_t period, due; } s_timer_times[CAP_PYTHON_TIMERS_MAX];
static unsigned s_timer_count;   /* s_timer_times' rows in use, read by the renderer between calls */
static struct { bool handled, owed; uint32_t last_ms; } s_frame;   /* on_frame(): set, not yet run, its last run */

/* An exception's traceback as one line, its tail kept: the innermost frame and the error. */
typedef struct { char *text; size_t used, room, line; } text_sink_t;   /* `line`: characters since the last break within the text */

static void sink_write(void *data, const char *text, size_t length)
{
    text_sink_t *sink = data;
    for (size_t index = 0; index < length; index++) {
        if (sink->used + 1 == sink->room) memmove(sink->text, sink->text + 1, --sink->used);
        bool broken = sink->used && sink->text[sink->used - 1] == '\n';
        if (broken && text[index] == '\n') continue;
        if (broken) sink->text[sink->used - 1] = ' ', sink->line = 0;
        sink->text[sink->used++] = text[index];
        sink->line++;
    }
    sink->text[sink->used] = '\0';
}

/* The length of its last line, the error, is returned. */
static size_t exception_text(mp_obj_t exception, char *out, size_t room)
{
    text_sink_t sink = { out, 0, room, 0 };
    mp_print_t print = { &sink, sink_write };
    out[0] = '\0';
    mp_obj_print_exception(&print, exception);
    if (sink.used && out[sink.used - 1] == '\n') out[--sink.used] = '\0', sink.line--;
    return sink.line < sink.used ? sink.line : sink.used;
}

#if CAP_PYTHON_SESSION
#define TASK_BUSY(registration) python_task_busy(registration)
#define TASK_FORGET(registration) python_task_forget(registration)
#define TASK_TAKE(returned, registration) python_task_take(returned, registration)
#else   /* no coroutine exists in this image */
#define TASK_BUSY(registration) false
#define TASK_FORGET(registration) ((void) 0)
#define TASK_TAKE(returned, registration) ((void) (returned), (void) (registration))
#endif

/* The route told of what ended a call. An error's text is the script's: written under a budget of its own, or named in its place. */
static void tell_failed(void *exception, const char *what, uint32_t budget)
{
    nlr_buf_t *outer = nlr_get_abort();
    nlr_buf_t nlr;
    nlr.ret_val = NULL;
    if (exception && nlr_push(&nlr) == 0) {
        MP_STATE_VM(vm_abort) = false;   /* the call's own bound, met as it raised */
        nlr_set_abort(&nlr);
        s_route->begin(budget);
        s_in_call = true;
        s_route->failed(exception, what, budget);
        s_in_call = false;
        nlr_set_abort(outer);
        nlr_pop();
        return;
    }
    s_in_call = false;
    nlr_set_abort(outer);
    if (nlr.ret_val) nlr_jump(nlr.ret_val);   /* its own text raised: the run's to say */
    void *named = exception ? MP_OBJ_TO_PTR(mp_obj_new_exception_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("an error whose text takes too long"))) : NULL;
    s_route->failed(named, what, budget);
}

/* `handler` run under `budget` ms, given `argument` unless it is MP_OBJ_NULL; false when it raised, ran past the budget
 * or was stopped, and the route told. A coroutine it returned becomes the task of `registration`: an on()'s verb, an
 * every()'s number, or MP_OBJ_NULL. */
static bool call_guarded(mp_obj_t handler, mp_obj_t argument, uint32_t budget, const char *what, mp_obj_t registration)
{
    nlr_buf_t *outer = nlr_get_abort();   /* the run's, restored so the error's printing stays stoppable */
    bool within = s_in_call;   /* a timer or a verb served while the tasks' loop waits: the loop's bound counts on after it */
    nlr_buf_t nlr;
    nlr.ret_val = NULL;
    if (nlr_push(&nlr) == 0) {
        nlr_set_abort(&nlr);
        s_route->begin(budget);
        s_in_call = true;
        s_handlers_run++;
        mp_obj_t returned = argument == MP_OBJ_NULL ? mp_call_function_0(handler) : mp_call_function_1(handler, argument);
        TASK_TAKE(returned, registration);
        s_in_call = within;
        nlr_set_abort(outer);
        nlr_pop();
        return true;
    }
    nlr_set_abort(outer);
    s_running = s_in_call = false;
    tell_failed(nlr.ret_val, what, budget);
    return false;
}

/* ---------------------------------------------------------------- the `lumilang` core -- */

static mp_obj_t value_object(const cap_python_value_t *value)
{
    switch (value->kind) {
    case CAP_PYTHON_NUMBER:
        if (value->number == floor(value->number) && fabs(value->number) <= (double) MP_SMALL_INT_MAX)
            return MP_OBJ_NEW_SMALL_INT((mp_int_t) value->number);
        return mp_obj_new_float((mp_float_t) value->number);
    case CAP_PYTHON_TRUTH:
        return mp_obj_new_bool(value->truth);
    case CAP_PYTHON_TEXT:
        return mp_obj_new_str(value->text, strlen(value->text));
    default:
        return mp_const_none;
    }
}

size_t python_utf8_sequence(const byte *at, size_t left, uint32_t *point)
{
    static const uint32_t SHORTEST[] = { 0, 0x80, 0x800, 0x10000 };
    size_t follow = at[0] >= 0xF0 ? 3 : at[0] >= 0xE0 ? 2 : 1;
    if (at[0] < 0xC2 || at[0] > 0xF4 || left <= follow) return 0;
    uint32_t code = at[0] & (0x3F >> follow);
    for (size_t taken = 1; taken <= follow; taken++) {
        if ((at[taken] & 0xC0) != 0x80) return 0;
        code = code << 6 | (at[taken] & 0x3F);
    }
    *point = code;
    bool surrogate = code >= 0xD800 && code <= 0xDFFF;
    return code < SHORTEST[follow] || code > 0x10FFFF || surrogate ? 0 : follow + 1;
}

/* The lead and continuation bytes at the end of `at` that a longer text would finish. */
static bool cut_short(const byte *at, size_t left)
{
    size_t follow = at[0] >= 0xF0 ? 3 : at[0] >= 0xE0 ? 2 : 1;
    if (at[0] < 0xC2 || at[0] > 0xF4 || left > follow) return false;
    for (size_t taken = 1; taken < left; taken++) {
        if ((at[taken] & 0xC0) != 0x80) return false;
    }
    return true;
}

/* @req PLG-183 */
mp_obj_t python_device_text(const char *data, size_t length, bool cut)
{
    const byte *at = (const byte *) data;
    vstr_t text;
    vstr_init(&text, length + 1);
    size_t plain = 0, used = 0;
    uint32_t point;
    while (used < length) {
        size_t step = at[used] < 0x80 ? 1 : python_utf8_sequence(at + used, length - used, &point);
        if (step) {
            used += step;
            continue;
        }
        vstr_add_strn(&text, data + plain, used - plain);
        plain = used;
        if (cut && cut_short(at + used, length - used)) break;
        vstr_add_strn(&text, "\xEF\xBF\xBD", 3);   /* U+FFFD */
        plain = ++used;
    }
    vstr_add_strn(&text, data + plain, used - plain);
    return mp_obj_new_str_from_vstr(&text);
}

/* The screen's JSON holds a key and a verb as written and a string value escaped (PLG-120); its parser reads
 * neither a NUL nor bytes that are not whole UTF-8, and a str here may hold any. @req PLG-102 */
static void require_screen_text(const char *text, size_t length, bool escaped)
{
    const byte *at = (const byte *) text;
    size_t step = 1;   /* 0 once a byte is refused, which ends the loop */
    uint32_t point = 0;
    for (size_t used = 0; used < length && step; used += step) {
        byte lead = at[used];
        if (lead >= 0x80) step = python_utf8_sequence(at + used, length - used, &point);
        else step = lead && (escaped || (lead >= 0x20 && lead != '"' && lead != '\\'));
    }
    if (!step)
        mp_raise_ValueError(MP_ERROR_TEXT("set and emit take UTF-8 with no NUL, keys and verbs no quote, backslash or control character"));
}

static void key_text(mp_obj_t key, char *out)
{
    size_t length = 0;
    const char *text = mp_obj_str_get_data(key, &length);
    if (length == 0 || length >= CAP_PYTHON_KEY_BYTES)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("a key is 1 to %d bytes"), (int) CAP_PYTHON_KEY_BYTES - 1);
    memcpy(out, text, length);
    out[length] = '\0';
}

static void write_one(mp_obj_t key, mp_obj_t value)
{
    char key_buffer[CAP_PYTHON_KEY_BYTES];
    key_text(key, key_buffer);
    size_t length = 0;
    const char *text = mp_obj_str_get_data(key, &length);
    require_screen_text(text, length, false);
    size_t count = 1;
    mp_obj_t *items = &value;
    if (mp_obj_is_type(value, &mp_type_list) || mp_obj_is_type(value, &mp_type_tuple)) mp_obj_get_array(value, &count, &items);
    for (size_t index = 0; index < count; index++) {
        if (!mp_obj_is_str(items[index])) continue;
        text = mp_obj_str_get_data(items[index], &length);
        require_screen_text(text, length, true);
    }
    vstr_t literal;   /* on the GC heap: a 1 KB value never sits on the interpreter's stack @req PLG-120 */
    vstr_init(&literal, 32);
    python_literal_text(value, &literal);
    const char *refused = s_route->write(key_buffer, vstr_null_terminated_str(&literal));
    if (refused) mp_raise_msg_varg(strncmp(refused, PYTHON_NO_MEMORY, sizeof PYTHON_NO_MEMORY - 1) ? &mp_type_RuntimeError : &mp_type_MemoryError,
                                   MP_ERROR_TEXT("set: %s"), refused);
}

/* A string past the value's inline text, in a GC-heap buffer the host's bound sizes. */
static mp_obj_t long_text(const char *key)
{
    size_t bound = s_route->read_text ? s_route->read_text(key, NULL, 0) : (size_t) -1;
    if (bound == (size_t) -1) mp_raise_msg_varg(&mp_type_TypeError, MP_ERROR_TEXT("get: '%s' is not a number, a boolean or a string"), key);
    char *text = m_new(char, bound + 1);
    mp_obj_t object = mp_obj_new_str(text, s_route->read_text(key, text, bound + 1));
    m_del(char, text, bound + 1);
    return object;
}

static mp_obj_t lumilang_get(mp_obj_t key)
{
    char key_buffer[CAP_PYTHON_KEY_BYTES];
    cap_python_value_t value;
    key_text(key, key_buffer);
    if (!s_route->read(key_buffer, &value)) return mp_const_none;
    return value.kind == CAP_PYTHON_UNREADABLE ? long_text(key_buffer) : value_object(&value);
}
MP_DEFINE_CONST_FUN_OBJ_1(python_lumilang_get_obj, lumilang_get);

/* lumilang.set("key", value) or lumilang.set(key=value, ...). */
static void write_all(size_t count, const mp_obj_t *arguments, mp_map_t *keywords)
{
    if (count == 2) write_one(arguments[0], arguments[1]);
    else if (count != 0) mp_raise_TypeError(MP_ERROR_TEXT("set(key, value) or set(key=value, ...)"));
    for (size_t slot = 0; slot < keywords->alloc; slot++)
        if (mp_map_slot_is_filled(keywords, slot)) write_one(keywords->table[slot].key, keywords->table[slot].value);
}

/* One call's keys reach the screen together (#55): the route holds the UI task's apply until the call closes, also when it raises. */
static mp_obj_t lumilang_set(size_t count, const mp_obj_t *arguments, mp_map_t *keywords)
{
    if (!s_route->batch) {
        write_all(count, arguments, keywords);
        return mp_const_none;
    }
    s_route->batch(true);
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        write_all(count, arguments, keywords);
        nlr_pop();
        s_route->batch(false);
        return mp_const_none;
    }
    s_route->batch(false);
    nlr_jump(nlr.ret_val);
}
MP_DEFINE_CONST_FUN_OBJ_KW(python_lumilang_set_obj, 0, lumilang_set);

static mp_obj_t lumilang_on(mp_obj_t verb, mp_obj_t handler)
{
    size_t length = 0;
    mp_obj_str_get_data(verb, &length);
    if (length == 0 || length >= CAP_PYTHON_VERB_BYTES)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("on: a verb is 1 to %d bytes"), (int) CAP_PYTHON_VERB_BYTES - 1);
    if (!mp_obj_is_callable(handler)) mp_raise_TypeError(MP_ERROR_TEXT("on: the handler is callable"));
    mp_map_t *verbs = mp_obj_dict_get_map(MP_STATE_VM(lumilang_verbs));
    if (verbs->used >= CAP_PYTHON_VERBS_MAX && !mp_map_lookup(verbs, verb, MP_MAP_LOOKUP))
        mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("on: %d verbs is the bound"), (int) CAP_PYTHON_VERBS_MAX);
    mp_obj_dict_store(MP_STATE_VM(lumilang_verbs), verb, handler);
    TASK_FORGET(verb);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_2(python_lumilang_on_obj, lumilang_on);

static mp_obj_t lumilang_every(mp_obj_t milliseconds, mp_obj_t handler)
{
    mp_int_t period = mp_obj_get_int(milliseconds);
    size_t count = 0;
    mp_obj_t *handlers = NULL;
    mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
    if (count >= CAP_PYTHON_TIMERS_MAX)
        mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("every: %d timers is the bound"), (int) CAP_PYTHON_TIMERS_MAX);
    if (!mp_obj_is_callable(handler)) mp_raise_TypeError(MP_ERROR_TEXT("every: the handler is callable"));
    if (period < (mp_int_t) CAP_PYTHON_EVERY_MIN_MS) {
        char floored[72];
        snprintf(floored, sizeof floored, "every(%ld) raised to %u ms, its shortest period", (long) period, CAP_PYTHON_EVERY_MIN_MS);
        s_route->say(floored);
        period = CAP_PYTHON_EVERY_MIN_MS;
    }
    s_timer_times[count].period = (uint32_t) period;
    s_timer_times[count].due = s_route->now_ms() + (uint32_t) period;
    mp_obj_list_append(MP_STATE_VM(lumilang_timers), handler);
    s_timer_count = count + 1;
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_2(python_lumilang_every_obj, lumilang_every);

/* on_frame(handler), or on_frame(None) to stop; the document's interpreter only. @req PLG-182 */
static mp_obj_t lumilang_on_frame(mp_obj_t handler)
{
    bool handled = handler != mp_const_none;
    if (handled && !mp_obj_is_callable(handler)) mp_raise_TypeError(MP_ERROR_TEXT("on_frame: the handler is callable or None"));
    MP_STATE_VM(lumilang_frame) = handled ? handler : MP_OBJ_NULL;
    s_frame.handled = s_frame.owed = handled;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(lumilang_on_frame_obj, lumilang_on_frame);

/* emit(verb, value=None). */
static mp_obj_t lumilang_emit(size_t count, const mp_obj_t *arguments)
{
    size_t length = 0;
    const char *verb = mp_obj_str_get_data(arguments[0], &length);
    if (length == 0 || length >= CAP_PYTHON_VERB_BYTES)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("emit: a verb is 1 to %d bytes"), (int) CAP_PYTHON_VERB_BYTES - 1);
    require_screen_text(verb, length, false);
    char verb_buffer[CAP_PYTHON_VERB_BYTES];
    memcpy(verb_buffer, verb, length);
    verb_buffer[length] = '\0';
    double value = 0.0;
    bool valued = count > 1 && arguments[1] != mp_const_none;
    if (valued) value = (double) mp_obj_get_float(arguments[1]);
    if (valued && !isfinite(value)) mp_raise_ValueError(MP_ERROR_TEXT("emit: a value is a finite number"));
    const char *refused = s_route->emit(verb_buffer, valued ? &value : NULL);
    if (refused) mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("emit: %s"), refused);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(python_lumilang_emit_obj, 1, 2, lumilang_emit);

/* Milliseconds since boot, wrapped to a small int: it wraps every 12.4 days. */
static mp_obj_t lumilang_uptime(void)
{
    return MP_OBJ_NEW_SMALL_INT((mp_int_t) (s_route->now_ms() & 0x3FFFFFFFu));
}
MP_DEFINE_CONST_FUN_OBJ_0(python_lumilang_uptime_obj, lumilang_uptime);

const mp_rom_obj_tuple_t python_lumilang_version_obj = { { &mp_type_tuple }, 2, { MP_ROM_INT(CAP_PYTHON_MAJOR), MP_ROM_INT(CAP_PYTHON_MINOR) } };

static const mp_rom_map_elem_t lumilang_module_globals_table[] = {
    PYTHON_LUMILANG_CORE_ENTRIES
    { MP_ROM_QSTR(MP_QSTR_on_frame), MP_ROM_PTR(&lumilang_on_frame_obj) },
};
static MP_DEFINE_CONST_DICT(lumilang_module_globals, lumilang_module_globals_table);

static const mp_obj_module_t lumilang_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &lumilang_module_globals,
};

/* ---------------------------------------------------------------- the document's route -- */

static void document_failed(void *exception, const char *what, uint32_t budget_ms)
{
    char text[CAP_PYTHON_REPORT_BYTES] = "";
    size_t room = sizeof text - (what ? strlen(what) : 0) - 32;   /* the words below around it: the report is never cut at its end */
    size_t error = exception ? exception_text(MP_OBJ_FROM_PTR(exception), text, room) : 0;
    if (!what) python_say("the script does not compile: %s", text);
    else if (!exception) python_say("%s ran past its %u ms budget: script stopped", what, (unsigned) budget_ms);
    else python_say("%s raised, script stopped: %s", what, text);
    python_say_error(error);
    python_vm_stop();
}

static void document_say(const char *text) { python_say("%s", text); }

const python_route_t PYTHON_DOCUMENT_ROUTE = {
    python_read, python_write, python_document_emit, python_now_ms, python_budget_begin, document_failed, document_say,
    &lumilang_module, python_read_text, NULL,
};

/* ------------------------------------------------------- the compiler's stack -- */

/* py/grammar.h's rule numbers, as compile.c and parse.c number them: a parse node's kind. */
enum {
#define DEF_RULE(rule, comp, kind, ...) RULE_##rule,   // namecheck: ok py/grammar.h expands it
#define DEF_RULE_NC(rule, kind, ...)   // namecheck: ok py/grammar.h expands it
#include "py/grammar.h"
#undef DEF_RULE
#undef DEF_RULE_NC
    RULE_const_object,
#define DEF_RULE(rule, comp, kind, ...)   // namecheck: ok py/grammar.h expands it
#define DEF_RULE_NC(rule, kind, ...) RULE_##rule,   // namecheck: ok py/grammar.h expands it
#include "py/grammar.h"
#undef DEF_RULE
#undef DEF_RULE_NC
};

/* mp_compile() recurses per node and per `with` item, unchecked: more than `room` of them raises here instead. */
static void refuse_nesting_past(mp_parse_node_t node, size_t room, size_t allowed)
{
    if (!MP_PARSE_NODE_IS_STRUCT(node)) return;
    const mp_parse_node_struct_t *parent = (const mp_parse_node_struct_t *) node;
    unsigned kind = MP_PARSE_NODE_STRUCT_KIND(parent);
    if (kind == RULE_const_object) return;   /* its `nodes` hold an object, not parse nodes */
    if (kind == RULE_dotted_name) {   /* Held to the script's stack bound. @req PLG-197 */
        size_t bytes = 0;
        for (size_t index = 0; index < MP_PARSE_NODE_STRUCT_NUM_NODES(parent); index++) bytes += qstr_len(MP_PARSE_NODE_LEAF_ARG(parent->nodes[index])) + 1;
        if (bytes > 256) mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("name too long"));
        return;
    }
    size_t levels = 1;
    if (kind == RULE_with_stmt && MP_PARSE_NODE_IS_STRUCT_KIND(parent->nodes[0], RULE_with_stmt_list))
        levels = MP_PARSE_NODE_STRUCT_NUM_NODES((const mp_parse_node_struct_t *) parent->nodes[0]);
    if (levels > room)
        mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("line %u nests more than %u levels deep"),
                          (unsigned) parent->source_line, (unsigned) allowed);
    for (size_t index = 0; index < MP_PARSE_NODE_STRUCT_NUM_NODES(parent); index++)
        refuse_nesting_past(parent->nodes[index], room - levels, allowed);
}

__typeof__(mp_compile) __real_mp_compile, __wrap_mp_compile;   // namecheck: ok ld's --wrap names, held to its signature

/* Every mp_compile(): the build links with -Wl,--wrap=mp_compile. @req PLG-102 */
mp_obj_t __wrap_mp_compile(mp_parse_tree_t *parse_tree, qstr source_file, bool interactive)   // namecheck: ok ld's --wrap
{
    /* A compile with less stack left than a script's top level gets fewer levels. */
    size_t reserved = mp_stack_usage() + PYTHON_COMPILE_BASE_BYTES, limit = MP_STATE_THREAD(stack_limit);
    size_t fits = reserved < limit ? (limit - reserved) / PYTHON_COMPILE_NODE_BYTES : 0;
    size_t allowed = fits < CAP_PYTHON_NESTING_MAX ? fits : CAP_PYTHON_NESTING_MAX;
    refuse_nesting_past(parse_tree->root, allowed, allowed);
    return __real_mp_compile(parse_tree, source_file, interactive);   // namecheck: ok ld's --wrap
}

/* -------------------------------------------------------- a repetition's size -- */

__typeof__(mp_seq_multiply) __real_mp_seq_multiply, __wrap_mp_seq_multiply;   // namecheck: ok ld's --wrap names, held to its signature

/* Every `sequence * count`: ld's --wrap redirects calls from other files only, which test_cap_python.py holds. @req PLG-139 */
void __wrap_mp_seq_multiply(const void *items, size_t item_size, size_t length, size_t times, void *destination)   // namecheck: ok ld's --wrap
{
    size_t bytes;
    if (__builtin_mul_overflow(item_size, length, &bytes) || __builtin_mul_overflow(bytes, times, &bytes) || bytes > PTRDIFF_MAX)
        mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("the repeated sequence is too long"));
    if (bytes) __real_mp_seq_multiply(items, item_size, length, times, destination);   // namecheck: ok ld's --wrap
}

/* ------------------------------------------------- the bounds inside built-in calls -- @req PLG-197 */

__typeof__(mp_cstack_check) __real_mp_cstack_check, __wrap_mp_cstack_check;   // namecheck: ok ld's --wrap names, held to its signature
__typeof__(mp_obj_equal) __real_mp_obj_equal, __wrap_mp_obj_equal;   // namecheck: ok ld's --wrap names, held to its signature
__typeof__(mp_unary_op) __real_mp_unary_op, __wrap_mp_unary_op;   // namecheck: ok ld's --wrap names, held to its signature
__typeof__(mp_call_function_n_kw) __real_mp_call_function_n_kw, __wrap_mp_call_function_n_kw;   // namecheck: ok ld's --wrap names, held to its signature
__typeof__(mp_call_method_n_kw) __real_mp_call_method_n_kw, __wrap_mp_call_method_n_kw;   // namecheck: ok ld's --wrap names, held to its signature
__typeof__(m_malloc_maybe) __real_m_malloc_maybe, __wrap_m_malloc_maybe;   // namecheck: ok ld's --wrap names, held to its signature
#define PYTHON_STACK_FALLBACK 256u   /* smaller ones, an exception's own among them, fit below the bound */
#define PYTHON_CHECKS_PER_ASK 8u     /* one check may stand for a pass over a whole list */

void python_vm_ask(void)   // namecheck: ok python_vm.c's prefix
{
    if (!s_in_call) return;
    python_budget_poll();
    if (MP_STATE_VM(vm_abort) || MP_STATE_THREAD(mp_pending_exception) != MP_OBJ_NULL) mp_handle_pending(true);   /* jumps to the run's abort point */
}

/* Every 8th time inside a call asks the budget too, as every 64th of the VM's branches does. */
void __wrap_mp_cstack_check(void)   // namecheck: ok ld's --wrap
{
    static uint8_t s_asked;
    __real_mp_cstack_check();   // namecheck: ok ld's --wrap
    if (++s_asked % PYTHON_CHECKS_PER_ASK == 0) python_vm_ask();
}

/* Held to the script's stack bound. @req PLG-197 */
void *__wrap_m_malloc_maybe(size_t bytes)   // namecheck: ok ld's --wrap
{
    void *block = __real_m_malloc_maybe(bytes);   // namecheck: ok ld's --wrap
    if (!block && bytes > PYTHON_STACK_FALLBACK && mp_stack_usage() + bytes >= MP_STATE_THREAD(stack_limit)) mp_raise_recursion_depth();
    return block;
}

bool __wrap_mp_obj_equal(mp_obj_t left, mp_obj_t right)   // namecheck: ok ld's --wrap
{
    mp_cstack_check();
    return __real_mp_obj_equal(left, right);   // namecheck: ok ld's --wrap
}

mp_obj_t __wrap_mp_unary_op(mp_unary_op_t operation, mp_obj_t value)   // namecheck: ok ld's --wrap
{
    mp_cstack_check();
    return __real_mp_unary_op(operation, value);   // namecheck: ok ld's --wrap
}

mp_obj_t __wrap_mp_call_function_n_kw(mp_obj_t function, size_t positional, size_t named, const mp_obj_t *arguments)   // namecheck: ok ld's --wrap
{
    mp_cstack_check();
    return __real_mp_call_function_n_kw(function, positional, named, arguments);   // namecheck: ok ld's --wrap
}

mp_obj_t __wrap_mp_call_method_n_kw(size_t positional, size_t named, const mp_obj_t *arguments)   // namecheck: ok ld's --wrap
{
    mp_cstack_check();
    return __real_mp_call_method_n_kw(positional, named, arguments);   // namecheck: ok ld's --wrap
}

/* --------------------------------------------------------------- the lifetime -- */

bool python_vm_running(void) { return s_running; }

void python_vm_abandon(void) { s_running = false; }   // namecheck: ok python_vm.c's prefix

uint32_t python_vm_handlers_run(void) { return s_handlers_run; }

bool python_vm_between_calls(void) { return s_between; }

/* A collection where no C local holds a Python object, when the heap is half used: the only kind a
 * target whose stack the collector cannot scan (wasm) gets. */
static void collect_between(void)
{
    gc_info_t heap;
    gc_info(&heap);
    if (heap.used < heap.free) return;
    s_between = true;
    gc_collect();
    s_between = false;
}

bool python_vm_has_timers(void)
{
    size_t count = 0;
    mp_obj_t *handlers = NULL;
    if (!s_running) return false;
    mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
    return count > 0;
}

bool python_vm_serving(void)   // namecheck: ok python_vm.c's prefix
{
    return python_vm_has_timers() || (s_running && mp_obj_dict_len(MP_STATE_VM(lumilang_verbs)) > 0);
}

#if CAP_PYTHON_SESSION
uint32_t python_vm_period(unsigned timer) { return s_timer_times[timer].period; }   // namecheck: ok python_vm.c's prefix

bool python_vm_loop(mp_obj_t loop) { return call_guarded(loop, MP_OBJ_NULL, CAP_PYTHON_CALL_BUDGET_MS, "the tasks", MP_OBJ_NULL); }   // namecheck: ok python_vm.c's prefix
#endif

bool python_vm_start(void *heap, size_t heap_bytes, const char *source, size_t length, const python_route_t *route,   // namecheck: ok python_vm.c's prefix
                     void (*compiled)(void))
{
    python_vm_stop();
    s_route = route;
    gc_init(heap, (uint8_t *) heap + heap_bytes);
    mp_init();
    MP_STATE_VM(lumilang_verbs) = mp_obj_new_dict(0);
    MP_STATE_VM(lumilang_timers) = mp_obj_new_list(0, NULL);
    MP_STATE_VM(lumilang_frame) = MP_OBJ_NULL;
#if CAP_PYTHON_SESSION
    python_tasks_reset(source, length);
#endif
    s_timer_count = 0;
    memset(&s_frame, 0, sizeof s_frame);
    /* `import lumilang` and the bare name both find this route's module. */
    mp_obj_t module = MP_OBJ_FROM_PTR(route->module);
    mp_obj_dict_store(MP_OBJ_FROM_PTR(&MP_STATE_VM(mp_loaded_modules_dict)), MP_OBJ_NEW_QSTR(MP_QSTR_lumilang), module);
    mp_store_global(MP_QSTR_lumilang, module);
    s_up = s_running = true;

    mp_obj_t top = MP_OBJ_NULL;
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_lexer_t *lexer = mp_lexer_new_from_str_len(MP_QSTR_script, source, length, 0);
        qstr name = lexer->source_name;
        mp_parse_tree_t tree = mp_parse(lexer, MP_PARSE_FILE_INPUT);
        top = mp_compile(&tree, name, false);
        nlr_pop();
    } else {
        s_running = false;
        route->failed(nlr.ret_val, NULL, 0);
        return false;
    }
    if (compiled) compiled();
    return call_guarded(top, MP_OBJ_NULL, CAP_PYTHON_START_BUDGET_MS, "the script's top level", MP_OBJ_NULL);
}

void python_vm_stop(void)
{
    if (!s_up) return;
    s_up = s_running = s_in_call = false;
    s_timer_count = 0;
    s_frame.handled = s_frame.owed = false;
    MP_STATE_VM(lumilang_verbs) = MP_OBJ_NULL;
    MP_STATE_VM(lumilang_timers) = MP_OBJ_NULL;
    MP_STATE_VM(lumilang_frame) = MP_OBJ_NULL;
    mp_deinit();
}

bool python_vm_verb(const char *verb)
{
    if (!s_running) return false;
    collect_between();
    mp_map_elem_t *handler = mp_map_lookup(mp_obj_dict_get_map(MP_STATE_VM(lumilang_verbs)),
                                           mp_obj_new_str(verb, strlen(verb)), MP_MAP_LOOKUP);
    if (!handler || TASK_BUSY(handler->key)) return false;
    char what[CAP_PYTHON_VERB_BYTES + 12];
    snprintf(what, sizeof what, "on(\"%s\")", verb);
    return call_guarded(handler->value, MP_OBJ_NULL, CAP_PYTHON_CALL_BUDGET_MS, what, handler->key);
}

/* @cost O(timers) per tick; timers <= CAP_PYTHON_TIMERS_MAX */
bool python_vm_tick(uint32_t now_ms)
{
    size_t count = 0;
    mp_obj_t *handlers = NULL;
    if (!s_running) return false;
    mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
    for (size_t timer = 0; timer < count && s_running; timer++) {
        if ((int32_t) (now_ms - s_timer_times[timer].due) < 0) continue;
        uint32_t period = s_timer_times[timer].period;
        /* A late tick is not made up: the next one is a period from now. */
        s_timer_times[timer].due = now_ms - s_timer_times[timer].due >= period ? now_ms + period
                                                                               : s_timer_times[timer].due + period;
        if (TASK_BUSY(MP_OBJ_NEW_SMALL_INT(timer))) continue;
        char what[24];
        snprintf(what, sizeof what, "every(%u)", (unsigned) period);
        collect_between();
        mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
        if (!call_guarded(handlers[timer], MP_OBJ_NULL, CAP_PYTHON_CALL_BUDGET_MS, what, MP_OBJ_NEW_SMALL_INT(timer))) return false;
        if (s_running) mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
    }
    return python_vm_has_timers();
}

/* @cost O(timers) per call; timers <= CAP_PYTHON_TIMERS_MAX */
bool python_vm_due(uint32_t now_ms, uint32_t *wait_ms, bool *frame)   // namecheck: ok python_vm.c's prefix
{
    *frame = s_running && s_frame.owed;
    unsigned timers = s_running ? s_timer_count : 0;
    int32_t shortest_wait = INT32_MAX;
    for (unsigned timer = 0; timer < timers; timer++) {
        int32_t wait = (int32_t) (s_timer_times[timer].due - now_ms);
        if (wait < shortest_wait) shortest_wait = wait;
    }
    *wait_ms = shortest_wait < 0 ? 0 : (uint32_t) shortest_wait;
    return timers > 0;
}

bool python_vm_frame_handled(void) { return s_running && s_frame.handled; }   // namecheck: ok python_vm.c's prefix

bool python_vm_frame(uint32_t now_ms)   // namecheck: ok python_vm.c's prefix
{
    if (!python_vm_frame_handled()) return false;
    uint32_t since = s_frame.owed ? 0 : now_ms - s_frame.last_ms;
    s_frame.owed = false;
    s_frame.last_ms = now_ms;
    collect_between();
    return call_guarded(MP_STATE_VM(lumilang_frame), MP_OBJ_NEW_SMALL_INT((mp_int_t) (since & 0x3FFFFFFFu)), CAP_PYTHON_CALL_BUDGET_MS,
                        "on_frame()", MP_OBJ_NULL);
}
