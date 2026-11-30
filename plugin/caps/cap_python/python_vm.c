/* A script's interpreter and its `lumilang` module: one MicroPython runtime per document, its handlers
 * rooted in the VM state, every call guarded by a budget and an abort point. @req PLG-102 */
#include <math.h>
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
#include "python_args.h"

/* The handlers live in the VM state, so the collector finds them and mp_deinit() drops them. */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_verbs);
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_timers);

static bool s_running;
static bool s_between;   /* see python_vm_between_calls() */
static uint32_t s_handlers_run;
static struct { uint32_t period, due; } s_timer_times[CAP_PYTHON_TIMERS_MAX];

/* An exception's traceback as one line, its tail kept: the innermost frame and the error. */
typedef struct { char *text; size_t used, room; } text_sink_t;

static void sink_write(void *data, const char *text, size_t length)
{
    text_sink_t *sink = data;
    for (size_t index = 0; index < length; index++) {
        if (sink->used + 1 == sink->room) memmove(sink->text, sink->text + 1, --sink->used);
        sink->text[sink->used++] = text[index] == '\n' ? ' ' : text[index];
    }
    sink->text[sink->used] = '\0';
}

static void exception_text(mp_obj_t exception, char *out, size_t room)
{
    text_sink_t sink = { out, 0, room };
    mp_print_t print = { &sink, sink_write };
    out[0] = '\0';
    mp_obj_print_exception(&print, exception);
}

/* `fun` run under `budget` ms; false when it raised or ran past the budget, and the script is stopped. */
static bool call_guarded(mp_obj_t fun, uint32_t budget, const char *what)
{
    nlr_buf_t *outer = nlr_get_abort();   /* the run's, restored so the error's printing stays stoppable */
    nlr_buf_t nlr;
    nlr.ret_val = NULL;
    if (nlr_push(&nlr) == 0) {
        nlr_set_abort(&nlr);
        python_budget_begin(budget);
        s_handlers_run++;
        mp_call_function_0(fun);
        nlr_set_abort(outer);
        nlr_pop();
        return true;
    }
    nlr_set_abort(outer);
    if (nlr.ret_val == NULL) {
        python_say("%s ran past its %u ms budget: script stopped", what, (unsigned) budget);
    } else {
        char text[CAP_PYTHON_REPORT_BYTES - 48];
        exception_text(MP_OBJ_FROM_PTR(nlr.ret_val), text, sizeof text);
        python_say("%s raised, script stopped: %s", what, text);
    }
    python_vm_stop();
    return false;
}

/* ---------------------------------------------------------------- the `lumilang` module -- */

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

/* The bytes of the UTF-8 sequence at `at`; 0 for one cut short, overlong, a surrogate or past U+10FFFF. */
static size_t utf8_sequence(const byte *at, size_t left)
{
    static const uint32_t SHORTEST[] = { 0, 0x80, 0x800, 0x10000 };
    size_t follow = at[0] >= 0xF0 ? 3 : at[0] >= 0xE0 ? 2 : 1;
    if (at[0] < 0xC2 || at[0] > 0xF4 || left <= follow) return 0;
    uint32_t point = at[0] & (0x3F >> follow);
    for (size_t taken = 1; taken <= follow; taken++) {
        if ((at[taken] & 0xC0) != 0x80) return 0;
        point = point << 6 | (at[taken] & 0x3F);
    }
    bool surrogate = point >= 0xD800 && point <= 0xDFFF;
    return point < SHORTEST[follow] || point > 0x10FFFF || surrogate ? 0 : follow + 1;
}

/* Keys, strings and verbs stand in the screen's JSON as written, and a str here may hold any bytes. @req PLG-102 */
static void require_screen_text(const char *text, size_t length)
{
    const byte *at = (const byte *) text;
    size_t step = 1;   /* 0 once a byte is refused, which ends the loop */
    for (size_t used = 0; used < length && step; used += step) {
        byte lead = at[used];
        if (lead >= 0x80) step = utf8_sequence(at + used, length - used);
        else step = lead >= 0x20 && lead != '"' && lead != '\\';
    }
    if (!step) mp_raise_ValueError(MP_ERROR_TEXT("set and emit take UTF-8 with no quote, backslash or control character"));
}

void python_key_text(mp_obj_t key, char *out)
{
    size_t length = 0;
    const char *text = mp_obj_str_get_data(key, &length);
    if (length == 0 || length >= CAP_PYTHON_KEY_BYTES)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("a key is 1 to %d bytes"), (int) CAP_PYTHON_KEY_BYTES - 1);
    memcpy(out, text, length);
    out[length] = '\0';
}

void python_literal_text(mp_obj_t value, char *out)
{
    if (mp_obj_is_bool(value)) {
        snprintf(out, CAP_PYTHON_LITERAL_BYTES, "%s", mp_obj_is_true(value) ? "true" : "false");
    } else if (mp_obj_is_int(value)) {
        snprintf(out, CAP_PYTHON_LITERAL_BYTES, "%ld", (long) mp_obj_get_int(value));
    } else if (mp_obj_is_float(value)) {
        double number = (double) mp_obj_get_float(value);
        if (!isfinite(number)) mp_raise_ValueError(MP_ERROR_TEXT("set: a value is a finite number"));
        snprintf(out, CAP_PYTHON_LITERAL_BYTES, "%.6g", number);
    } else if (mp_obj_is_str(value)) {
        size_t length = 0;
        const char *text = mp_obj_str_get_data(value, &length);
        if (length + 3 > CAP_PYTHON_LITERAL_BYTES)
            mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("set: a string is at most %d bytes"),
                              (int) CAP_PYTHON_LITERAL_BYTES - 3);
        require_screen_text(text, length);
        snprintf(out, CAP_PYTHON_LITERAL_BYTES, "\"%.*s\"", (int) length, text);
    } else {
        mp_raise_TypeError(MP_ERROR_TEXT("set: a value is a number, a boolean or a string"));
    }
}

static void write_one(mp_obj_t key, mp_obj_t value, python_writer_t writer)
{
    char key_buffer[CAP_PYTHON_KEY_BYTES], literal[CAP_PYTHON_LITERAL_BYTES];
    size_t length = 0;
    const char *text = mp_obj_str_get_data(key, &length);
    python_key_text(key, key_buffer);
    require_screen_text(text, length);
    python_literal_text(value, literal);
    const char *refused = writer(key_buffer, literal);
    if (refused) mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("set: %s"), refused);
}

mp_obj_t python_set_arguments(size_t count, const mp_obj_t *arguments, mp_map_t *keywords, python_writer_t writer)
{
    if (count == 2) write_one(arguments[0], arguments[1], writer);
    else if (count != 0) mp_raise_TypeError(MP_ERROR_TEXT("set(key, value) or set(key=value, ...)"));
    for (size_t slot = 0; slot < keywords->alloc; slot++)
        if (mp_map_slot_is_filled(keywords, slot)) write_one(keywords->table[slot].key, keywords->table[slot].value, writer);
    return mp_const_none;
}

static mp_obj_t lumilang_get(mp_obj_t key)
{
    char key_buffer[CAP_PYTHON_KEY_BYTES];
    cap_python_value_t value;
    python_key_text(key, key_buffer);
    if (!python_read(key_buffer, &value)) return mp_const_none;
    if (value.kind == CAP_PYTHON_UNREADABLE)
        mp_raise_msg_varg(&mp_type_TypeError, MP_ERROR_TEXT("get: '%s' is not a number, a boolean or a string under %d bytes"),
                          key_buffer, (int) CAP_PYTHON_LITERAL_BYTES - 1);
    return value_object(&value);
}
static MP_DEFINE_CONST_FUN_OBJ_1(lumilang_get_obj, lumilang_get);

/* lumilang.set("key", value) or lumilang.set(key=value, ...). */
static mp_obj_t lumilang_set(size_t count, const mp_obj_t *arguments, mp_map_t *keywords)
{
    return python_set_arguments(count, arguments, keywords, python_write);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(lumilang_set_obj, 0, lumilang_set);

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
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(lumilang_on_obj, lumilang_on);

static mp_obj_t lumilang_every(mp_obj_t milliseconds, mp_obj_t handler)
{
    mp_int_t period = mp_obj_get_int(milliseconds);
    size_t count = 0;
    mp_obj_t *handlers = NULL;
    mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
    if (count >= CAP_PYTHON_TIMERS_MAX)
        mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("every: %d timers is the bound"), (int) CAP_PYTHON_TIMERS_MAX);
    if (!mp_obj_is_callable(handler)) mp_raise_TypeError(MP_ERROR_TEXT("every: the handler is callable"));
    if (period < (mp_int_t) CAP_PYTHON_FRAME_MS) {
        python_say("every(%ld) floored to %u ms, the frame cadence", (long) period, CAP_PYTHON_FRAME_MS);
        period = CAP_PYTHON_FRAME_MS;
    }
    s_timer_times[count].period = (uint32_t) period;
    s_timer_times[count].due = python_now_ms() + (uint32_t) period;
    mp_obj_list_append(MP_STATE_VM(lumilang_timers), handler);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(lumilang_every_obj, lumilang_every);

bool python_emit_arguments(size_t count, const mp_obj_t *arguments, char *verb_buffer, double *value)
{
    size_t length = 0;
    const char *verb = mp_obj_str_get_data(arguments[0], &length);
    if (length == 0 || length >= CAP_PYTHON_VERB_BYTES)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("emit: a verb is 1 to %d bytes"), (int) CAP_PYTHON_VERB_BYTES - 1);
    require_screen_text(verb, length);
    memcpy(verb_buffer, verb, length);
    verb_buffer[length] = '\0';
    *value = 0.0;
    bool valued = count > 1 && arguments[1] != mp_const_none;
    if (valued) *value = (double) mp_obj_get_float(arguments[1]);
    if (valued && !isfinite(*value)) mp_raise_ValueError(MP_ERROR_TEXT("emit: a value is a finite number"));
    return valued;
}

static mp_obj_t lumilang_emit(size_t count, const mp_obj_t *arguments)
{
    char verb_buffer[CAP_PYTHON_VERB_BYTES];
    double value;
    bool valued = python_emit_arguments(count, arguments, verb_buffer, &value);
    const char *refused = python_queue_emit(verb_buffer, valued ? &value : NULL);
    if (refused) mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("emit: %s"), refused);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(lumilang_emit_obj, 1, 2, lumilang_emit);

/* Milliseconds since boot, wrapped to a small int: it wraps every 12.4 days. */
static mp_obj_t lumilang_uptime(void)
{
    return MP_OBJ_NEW_SMALL_INT((mp_int_t) (python_now_ms() & 0x3FFFFFFFu));
}
static MP_DEFINE_CONST_FUN_OBJ_0(lumilang_uptime_obj, lumilang_uptime);

static const mp_rom_map_elem_t lumilang_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_lumilang) },
    { MP_ROM_QSTR(MP_QSTR_get), MP_ROM_PTR(&lumilang_get_obj) },
    { MP_ROM_QSTR(MP_QSTR_set), MP_ROM_PTR(&lumilang_set_obj) },
    { MP_ROM_QSTR(MP_QSTR_on), MP_ROM_PTR(&lumilang_on_obj) },
    { MP_ROM_QSTR(MP_QSTR_every), MP_ROM_PTR(&lumilang_every_obj) },
    { MP_ROM_QSTR(MP_QSTR_emit), MP_ROM_PTR(&lumilang_emit_obj) },
    { MP_ROM_QSTR(MP_QSTR_uptime), MP_ROM_PTR(&lumilang_uptime_obj) },
};
static MP_DEFINE_CONST_DICT(lumilang_module_globals, lumilang_module_globals_table);

const mp_obj_module_t lumilang_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &lumilang_module_globals,
};
MP_REGISTER_MODULE(MP_QSTR_lumilang, lumilang_module);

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

/* Every mp_compile(), eval()'s and exec()'s too: the build links with -Wl,--wrap=mp_compile. @req PLG-102 */
mp_obj_t __wrap_mp_compile(mp_parse_tree_t *parse_tree, qstr source_file, bool interactive)   // namecheck: ok ld's --wrap
{
    /* eval() inside a recursion has less stack left than a script's top level. */
    size_t reserved = mp_stack_usage() + PYTHON_COMPILE_BASE_BYTES, limit = MP_STATE_THREAD(stack_limit);
    size_t fits = reserved < limit ? (limit - reserved) / PYTHON_COMPILE_NODE_BYTES : 0;
    size_t allowed = fits < CAP_PYTHON_NESTING_MAX ? fits : CAP_PYTHON_NESTING_MAX;
    refuse_nesting_past(parse_tree->root, allowed, allowed);
    return __real_mp_compile(parse_tree, source_file, interactive);   // namecheck: ok ld's --wrap
}

/* --------------------------------------------------------------- the lifetime -- */

bool python_vm_running(void) { return s_running; }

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

bool python_vm_start(void *heap, size_t heap_bytes, const char *source, size_t length)
{
    python_vm_stop();
    gc_init(heap, (uint8_t *) heap + heap_bytes);
    mp_init();
    MP_STATE_VM(lumilang_verbs) = mp_obj_new_dict(0);
    MP_STATE_VM(lumilang_timers) = mp_obj_new_list(0, NULL);
    mp_store_global(MP_QSTR_lumilang, MP_OBJ_FROM_PTR(&lumilang_module));
    s_running = true;

    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_lexer_t *lexer = mp_lexer_new_from_str_len(MP_QSTR_script, source, length, 0);
        qstr name = lexer->source_name;
        mp_parse_tree_t tree = mp_parse(lexer, MP_PARSE_FILE_INPUT);
        mp_obj_t top = mp_compile(&tree, name, false);
        nlr_pop();
        return call_guarded(top, CAP_PYTHON_START_BUDGET_MS, "the script's top level");
    }
    char text[CAP_PYTHON_REPORT_BYTES - 48];
    exception_text(MP_OBJ_FROM_PTR(nlr.ret_val), text, sizeof text);
    python_say("the script does not compile: %s", text);
    python_vm_stop();
    return false;
}

void python_vm_stop(void)
{
    if (!s_running) return;
    s_running = false;
    MP_STATE_VM(lumilang_verbs) = MP_OBJ_NULL;
    MP_STATE_VM(lumilang_timers) = MP_OBJ_NULL;
    mp_deinit();
}

bool python_vm_verb(const char *verb)
{
    if (!s_running) return false;
    collect_between();
    mp_map_elem_t *handler = mp_map_lookup(mp_obj_dict_get_map(MP_STATE_VM(lumilang_verbs)),
                                           mp_obj_new_str(verb, strlen(verb)), MP_MAP_LOOKUP);
    if (!handler) return false;
    char what[CAP_PYTHON_VERB_BYTES + 12];
    snprintf(what, sizeof what, "on(\"%s\")", verb);
    return call_guarded(handler->value, CAP_PYTHON_CALL_BUDGET_MS, what);
}

/* @cost O(timers) per frame; timers <= CAP_PYTHON_TIMERS_MAX */
bool python_vm_tick(uint32_t now_ms)
{
    size_t count = 0;
    mp_obj_t *handlers = NULL;
    if (!s_running) return false;
    collect_between();
    mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
    for (size_t timer = 0; timer < count && s_running; timer++) {
        if ((int32_t) (now_ms - s_timer_times[timer].due) < 0) continue;
        uint32_t period = s_timer_times[timer].period;
        /* A late frame is not made up: the next one is a period from now. */
        s_timer_times[timer].due = now_ms - s_timer_times[timer].due >= period ? now_ms + period
                                                                               : s_timer_times[timer].due + period;
        char what[24];
        snprintf(what, sizeof what, "every(%u)", (unsigned) period);
        mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
        if (!call_guarded(handlers[timer], CAP_PYTHON_CALL_BUDGET_MS, what)) return false;
        if (s_running) mp_obj_list_get(MP_STATE_VM(lumilang_timers), &count, &handlers);
    }
    return python_vm_has_timers();
}
