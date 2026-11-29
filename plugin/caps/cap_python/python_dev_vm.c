/* The dev session's interpreter: its own heap, the worker's stack, and a `lumilang` of its own - the document's
 * get/set/emit/uptime/on/every (through the UI task), plus write, stdin, http, i2c, network, ssdp and, in a set with
 * cap_ble, ble. print() and tracebacks go to the output ring (MP_PLAT_PRINT_STRN, port/mpconfigport.h). Scanned and
 * compiled only under PANEL_DEV_PYTHON=1. @req DEV-49 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "py/compile.h"
#include "py/gc.h"
#include "py/lexer.h"
#include "py/nlr.h"
#include "py/obj.h"
#include "py/objlist.h"
#include "py/parse.h"
#include "py/runtime.h"
#include "py/stackctrl.h"

#include "cap_i2c_python.h"
#include "cap_network_python.h"
#include "cap_ssdp_python.h"
#if CAP_PYTHON_BLE
#include "cap_ble_python.h"
#endif
#include "python_args.h"
#include "python_dev.h"
#include "python_vm.h"

MP_REGISTER_ROOT_POINTER(mp_obj_t dev_verbs);
MP_REGISTER_ROOT_POINTER(mp_obj_t dev_timers);

extern const mp_obj_module_t python_dev_http_module;
extern const mp_obj_module_t json_stream_module;
extern const mp_obj_module_t xml_stream_module;
static struct { uint32_t period, due; } s_timers[CAP_PYTHON_TIMERS_MAX];
static bool s_live;   /* this file's interpreter is up: print() goes to the ring */

void python_dev_print(const char *text, size_t length)
{
    if (!s_live || !python_dev_owns_vm()) {
        printf("%.*s", (int) length, text);
        return;
    }
    if (python_dev_write(text, length) != DEV_OK) python_dev_vm_abort();
}

void python_dev_vm_abort(void)
{
    mp_sched_vm_abort();
    mp_handle_pending(true);   /* jumps to the run's abort point now when there is one; else the VM's next check */
}

size_t python_dev_vm_heap_free(void)
{
    gc_info_t heap;
    gc_info(&heap);
    return heap.free;
}

void python_dev_waited(dev_wait_t outcome, const char *what)
{
    if (outcome == DEV_OK) return;
    if (outcome == DEV_BUDGET) {
        char detail[96];
        snprintf(detail, sizeof detail, "%s waited past the %u ms bound on one blocking call", what, PYTHON_DEV_CALL_MS);
        python_dev_end(DEV_BUDGET, detail);
    }
    python_dev_vm_abort();
    mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("the session is ending"));   /* reached only outside a run */
}

/* ------------------------------------------------------------------------------- the document's half, re-routed -- */

static mp_obj_t dev_set(size_t count, const mp_obj_t *arguments, mp_map_t *keywords)
{
    return python_set_arguments(count, arguments, keywords, python_dev_queue_write);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(dev_set_obj, 0, dev_set);

static mp_obj_t dev_get(mp_obj_t key)
{
    char key_buffer[CAP_PYTHON_KEY_BYTES];
    python_key_text(key, key_buffer);
    cap_python_value_t value;
    bool found = false;
    python_dev_waited(python_dev_get(key_buffer, &value, &found), "lumilang.get()");
    if (!found) return mp_const_none;
    switch (value.kind) {
    case CAP_PYTHON_NUMBER:
        if (value.number == floor(value.number) && fabs(value.number) < 1e9) return mp_obj_new_int((mp_int_t) value.number);
        return mp_obj_new_float((mp_float_t) value.number);
    case CAP_PYTHON_TRUTH: return mp_obj_new_bool(value.truth);
    case CAP_PYTHON_TEXT: return mp_obj_new_str(value.text, strlen(value.text));
    case CAP_PYTHON_UNREADABLE:
        mp_raise_msg_varg(&mp_type_TypeError, MP_ERROR_TEXT("get: '%s' is not a number, a boolean or a short string"), key_buffer);
    default: return mp_const_none;
    }
}
static MP_DEFINE_CONST_FUN_OBJ_1(dev_get_obj, dev_get);

static mp_obj_t dev_emit(size_t count, const mp_obj_t *arguments)
{
    char verb_buffer[CAP_PYTHON_VERB_BYTES];
    double value;
    bool valued = python_emit_arguments(count, arguments, verb_buffer, &value);
    const char *refused = python_dev_queue_emit(verb_buffer, valued ? &value : NULL);
    if (refused) mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("emit: %s"), refused);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(dev_emit_obj, 1, 2, dev_emit);

static mp_obj_t dev_uptime(void) { return MP_OBJ_NEW_SMALL_INT((mp_int_t) (python_dev_now_ms() & 0x3FFFFFFFu)); }
static MP_DEFINE_CONST_FUN_OBJ_0(dev_uptime_obj, dev_uptime);

static mp_obj_t dev_on(mp_obj_t verb, mp_obj_t handler)
{
    size_t length = 0;
    mp_obj_str_get_data(verb, &length);
    if (length == 0 || length >= CAP_PYTHON_VERB_BYTES) mp_raise_ValueError(MP_ERROR_TEXT("on: a verb is 1 to 31 bytes"));
    if (!mp_obj_is_callable(handler)) mp_raise_TypeError(MP_ERROR_TEXT("on: the handler is callable"));
    mp_map_t *verbs = mp_obj_dict_get_map(MP_STATE_VM(dev_verbs));
    if (verbs->used >= CAP_PYTHON_VERBS_MAX && !mp_map_lookup(verbs, verb, MP_MAP_LOOKUP))
        mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("on: %d verbs is the bound"), (int) CAP_PYTHON_VERBS_MAX);
    mp_obj_dict_store(MP_STATE_VM(dev_verbs), verb, handler);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(dev_on_obj, dev_on);

static mp_obj_t dev_every(mp_obj_t milliseconds, mp_obj_t handler)
{
    mp_int_t period = mp_obj_get_int(milliseconds);
    size_t count = 0;
    mp_obj_t *handlers = NULL;
    mp_obj_list_get(MP_STATE_VM(dev_timers), &count, &handlers);
    if (count >= CAP_PYTHON_TIMERS_MAX)
        mp_raise_msg_varg(&mp_type_RuntimeError, MP_ERROR_TEXT("every: %d timers is the bound"), (int) CAP_PYTHON_TIMERS_MAX);
    if (!mp_obj_is_callable(handler)) mp_raise_TypeError(MP_ERROR_TEXT("every: the handler is callable"));
    if (period < (mp_int_t) CAP_PYTHON_FRAME_MS) period = CAP_PYTHON_FRAME_MS;   /* the frame floor, as a document's */
    s_timers[count].period = (uint32_t) period;
    s_timers[count].due = python_dev_now_ms() + (uint32_t) period;
    mp_obj_list_append(MP_STATE_VM(dev_timers), handler);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(dev_every_obj, dev_every);

/* lumilang.write(bytes or str): print() without the separator; blocks while the ring is full. */
static mp_obj_t dev_write(mp_obj_t data)
{
    mp_buffer_info_t buffer;
    mp_get_buffer_raise(data, &buffer, MP_BUFFER_READ);
    python_dev_print(buffer.buf, buffer.len);
    return MP_OBJ_NEW_SMALL_INT((mp_int_t) buffer.len);
}
static MP_DEFINE_CONST_FUN_OBJ_1(dev_write_obj, dev_write);

/* A PSRAM block a C frame holds while Python allocates: freed by any jump past the frame, a run's stop included. */
typedef struct {
    nlr_jump_callback_node_t node;
    void *block;
} held_block_t;

static void free_held(void *data) { python_dev_free(((held_block_t *) data)->block); }

/* A dict (or JSON text) as JSON in PSRAM, `bound` bytes at most; the caller frees it. */
static char *json_of(mp_obj_t value, size_t bound, const char *what)
{
    held_block_t held = { .block = python_dev_alloc(bound) };
    char *text = held.block;
    if (!text) mp_raise_msg_varg(&mp_type_MemoryError, MP_ERROR_TEXT("render: no PSRAM for the %s"), what);
    nlr_push_jump_callback(&held.node, free_held);
    if (mp_obj_is_str(value)) {
        size_t length = 0;
        const char *raw = mp_obj_str_get_data(value, &length);
        if (length + 1 > bound) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("render: the %s is over %d bytes"), what, (int) bound - 1);
        memcpy(text, raw, length);
        text[length] = '\0';
    } else {
        python_dev_json_write((void *) value, text, bound);
    }
    nlr_pop_jump_callback(false);
    return text;
}

/* lumilang.render(doc, state=None): the document on the glass through lumilang_load(), as a pushed one; ValueError with
 * the renderer's refusal, and the previous screen stays. */
static mp_obj_t dev_render(size_t count, const mp_obj_t *positional, mp_map_t *named)
{
    enum { ARG_doc, ARG_state };
    static const mp_arg_t ALLOWED[] = {
        { MP_QSTR_doc, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_state, MP_ARG_OBJ, {.u_rom_obj = MP_ROM_NONE} },
    };
    mp_arg_val_t arguments[MP_ARRAY_SIZE(ALLOWED)];
    mp_arg_parse_all(count, positional, named, MP_ARRAY_SIZE(ALLOWED), ALLOWED, arguments);
    held_block_t document = { .block = json_of(arguments[ARG_doc].u_obj, CAP_PYTHON_DEV_DOC_MAX, "document") };
    nlr_push_jump_callback(&document.node, free_held);
    char *state = arguments[ARG_state].u_obj == mp_const_none ? NULL : json_of(arguments[ARG_state].u_obj, CAP_PYTHON_DEV_STATE_MAX, "state");
    nlr_pop_jump_callback(false);
    char why[200] = "";
    bool loaded = false;
    dev_wait_t outcome = python_dev_render(document.block, state, &loaded, why, sizeof why);
    python_dev_free(document.block);
    python_dev_free(state);
    python_dev_waited(outcome, "lumilang.render()");
    if (!loaded) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("render: %s"), why);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(dev_render_obj, 1, dev_render);

/* lumilang.document(): the document up, as a dict; None when the screen up is not a document's. */
static mp_obj_t dev_document(void)
{
    held_block_t text = { .block = python_dev_alloc(CAP_PYTHON_DEV_DOC_MAX) };
    if (!text.block) mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("document: no PSRAM to read it into"));
    long length = 0;
    dev_wait_t outcome = python_dev_document(text.block, CAP_PYTHON_DEV_DOC_MAX, &length);
    if (outcome != DEV_OK || length <= 0) {
        python_dev_free(text.block);
        python_dev_waited(outcome, "lumilang.document()");
        if (length < 0) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("document: over %d bytes as JSON"), (int) CAP_PYTHON_DEV_DOC_MAX);
        return mp_const_none;
    }
    nlr_push_jump_callback(&text.node, free_held);
    mp_obj_t value = (mp_obj_t) python_dev_json_read(text.block, (size_t) length);
    nlr_pop_jump_callback(true);
    return value;
}
static MP_DEFINE_CONST_FUN_OBJ_0(dev_document_obj, dev_document);

/* lumilang.stdin.read(n=1024): bytes, b"" at EOF; waits for the sender's window. */
static mp_obj_t stdin_read(size_t count, const mp_obj_t *arguments)
{
    mp_int_t wanted = count ? mp_obj_get_int(arguments[0]) : (mp_int_t) PYTHON_DEV_READ_MAX;
    if (wanted <= 0) return mp_obj_new_bytes((const uint8_t *) "", 0);
    if (wanted > (mp_int_t) PYTHON_DEV_READ_MAX) wanted = PYTHON_DEV_READ_MAX;
    uint8_t bytes[PYTHON_DEV_READ_MAX];
    size_t got = 0;
    python_dev_waited(python_dev_stdin_read(bytes, (size_t) wanted, &got), "stdin.read()");
    return mp_obj_new_bytes(bytes, got);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(stdin_read_obj, 0, 1, stdin_read);

static const mp_rom_map_elem_t stdin_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_stdin) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&stdin_read_obj) },
};
static MP_DEFINE_CONST_DICT(stdin_globals, stdin_globals_table);
static const mp_obj_module_t stdin_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &stdin_globals };

static const mp_rom_map_elem_t dev_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_lumilang) },
    { MP_ROM_QSTR(MP_QSTR_get), MP_ROM_PTR(&dev_get_obj) },
    { MP_ROM_QSTR(MP_QSTR_set), MP_ROM_PTR(&dev_set_obj) },
    { MP_ROM_QSTR(MP_QSTR_on), MP_ROM_PTR(&dev_on_obj) },
    { MP_ROM_QSTR(MP_QSTR_every), MP_ROM_PTR(&dev_every_obj) },
    { MP_ROM_QSTR(MP_QSTR_emit), MP_ROM_PTR(&dev_emit_obj) },
    { MP_ROM_QSTR(MP_QSTR_uptime), MP_ROM_PTR(&dev_uptime_obj) },
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&dev_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_render), MP_ROM_PTR(&dev_render_obj) },
    { MP_ROM_QSTR(MP_QSTR_document), MP_ROM_PTR(&dev_document_obj) },
    { MP_ROM_QSTR(MP_QSTR_stdin), MP_ROM_PTR(&stdin_module) },
    { MP_ROM_QSTR(MP_QSTR_http), MP_ROM_PTR(&python_dev_http_module) },
    { MP_ROM_QSTR(MP_QSTR_json), MP_ROM_PTR(&json_stream_module) },
    { MP_ROM_QSTR(MP_QSTR_xml), MP_ROM_PTR(&xml_stream_module) },
    { MP_ROM_QSTR(MP_QSTR_i2c), MP_ROM_PTR(&i2c_python_module) },
    { MP_ROM_QSTR(MP_QSTR_network), MP_ROM_PTR(&network_python_module) },
    { MP_ROM_QSTR(MP_QSTR_ssdp), MP_ROM_PTR(&ssdp_python_module) },
#if CAP_PYTHON_BLE
    { MP_ROM_QSTR(MP_QSTR_ble), MP_ROM_PTR(&ble_python_module) },
#endif
};
static MP_DEFINE_CONST_DICT(dev_globals, dev_globals_table);
static const mp_obj_module_t dev_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &dev_globals };

/* ------------------------------------------------------------------------------------------- running -- */

/* An exception's last line, for the `error` event; the whole traceback goes to the console. */
typedef struct { char *text; size_t used, room; } tail_t;
static void tail_write(void *data, const char *text, size_t length)
{
    tail_t *tail = data;
    for (size_t index = 0; index < length; index++) {
        if (text[index] == '\n') {
            if (index + 1 < length || tail->used) tail->used = 0;   /* keep the last non-empty line */
            continue;
        }
        if (tail->used + 1 < tail->room) tail->text[tail->used++] = text[index];
        tail->text[tail->used] = '\0';
    }
}

static void raised(mp_obj_t exception, const char *phase)
{
    mp_obj_print_exception(&mp_plat_print, exception);
    char last[120] = "";
    tail_t tail = { last, 0, sizeof last };
    mp_print_t print = { &tail, tail_write };
    mp_obj_print_exception(&print, exception);
    python_dev_error(phase, last);
    python_dev_end(DEV_ERROR, last);
}

/* `fun()` with the session's abort point; false when it raised or the session ended. */
static bool guarded(mp_obj_t fun, mp_obj_t argument)
{
    nlr_buf_t *outer = nlr_get_abort();   /* the run's, restored so the traceback's printing stays stoppable */
    nlr_buf_t nlr;
    nlr.ret_val = NULL;
    if (nlr_push(&nlr) == 0) {
        nlr_set_abort(&nlr);
        if (argument == MP_OBJ_NULL) mp_call_function_0(fun);
        else mp_call_function_1(fun, argument);
        nlr_set_abort(outer);
        nlr_pop();
        return true;
    }
    nlr_set_abort(outer);
    if (nlr.ret_val != NULL) raised(MP_OBJ_FROM_PTR(nlr.ret_val), "run");
    else python_dev_end(DEV_STOP, "stopped");   /* the reason was set first, which this does not overwrite */
    return false;
}

static bool never(void *unused)
{
    (void) unused;
    return false;
}

static bool has_handlers(void)
{
    size_t count = 0;
    mp_obj_t *handlers = NULL;
    mp_obj_list_get(MP_STATE_VM(dev_timers), &count, &handlers);
    return count > 0 || mp_obj_dict_len(MP_STATE_VM(dev_verbs)) > 0;
}

/* every() and on() after the top level, on the worker, until the session ends. @cost O(timers) per pass */
static void serve(void)
{
    while (has_handlers()) {
        if (python_dev_wait(never, NULL, 5) == DEV_STOP) return;
        uint32_t now = python_dev_now_ms();
        size_t count = 0;
        mp_obj_t *handlers = NULL;
        mp_obj_list_get(MP_STATE_VM(dev_timers), &count, &handlers);
        for (size_t timer = 0; timer < count; timer++) {
            if ((int32_t) (now - s_timers[timer].due) < 0) continue;
            s_timers[timer].due = now + s_timers[timer].period;
            mp_obj_list_get(MP_STATE_VM(dev_timers), &count, &handlers);
            if (!guarded(handlers[timer], MP_OBJ_NULL)) return;
        }
        char verb[CAP_PYTHON_VERB_BYTES];
        while (python_dev_take_verb(verb, sizeof verb)) {
            mp_map_elem_t *handler = mp_map_lookup(mp_obj_dict_get_map(MP_STATE_VM(dev_verbs)),
                                                   mp_obj_new_str(verb, strlen(verb)), MP_MAP_LOOKUP);
            if (handler && !guarded(handler->value, MP_OBJ_NULL)) return;
        }
    }
}

/* The run's last abort point caught a failed MicroPython check, a raise outside every handler, or a stop. @req PLG-136 */
static void run_stopped(void *exception)
{
    char detail[96];
    if (!python_run_failed_check(detail, sizeof detail)) {
        if (!exception) {
            python_dev_end(DEV_STOP, "stopped");   /* the reason was set first, which this does not overwrite */
            return;
        }
        snprintf(detail, sizeof detail, "%s raised outside a handler", mp_obj_get_type_str(MP_OBJ_FROM_PTR(exception)));
    }
    python_dev_error("run", detail);
    python_dev_end(DEV_ERROR, detail);
}

static void run_script(void *heap, size_t heap_bytes, const char *source, size_t length)
{
    python_doc_interpreter_release();
    gc_init(heap, (uint8_t *) heap + heap_bytes);
    mp_init();
    MP_STATE_VM(dev_verbs) = mp_obj_new_dict(0);
    MP_STATE_VM(dev_timers) = mp_obj_new_list(0, NULL);
    /* `import lumilang` and the bare name both find the session's module, not the document's. */
    mp_obj_dict_store(MP_OBJ_FROM_PTR(&MP_STATE_VM(mp_loaded_modules_dict)), MP_OBJ_NEW_QSTR(MP_QSTR_lumilang), MP_OBJ_FROM_PTR(&dev_module));
    mp_store_global(MP_QSTR_lumilang, MP_OBJ_FROM_PTR(&dev_module));
    s_live = true;

    mp_obj_t top = MP_OBJ_NULL;
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_lexer_t *lexer = mp_lexer_new_from_str_len(MP_QSTR_script, source, length, 0);
        qstr name = lexer->source_name;
        mp_parse_tree_t tree = mp_parse(lexer, MP_PARSE_FILE_INPUT);
        top = mp_compile(&tree, name, false);
        nlr_pop();
    } else {
        raised(MP_OBJ_FROM_PTR(nlr.ret_val), "compile");
    }
    if (top != MP_OBJ_NULL) {
        python_dev_started();
        if (guarded(top, MP_OBJ_NULL)) serve();
    }
}

void python_dev_vm_run(void *heap, size_t heap_bytes, const char *source, size_t length)
{
    /* The worker's stack for the stack check and the collector; the document's task gets its own back after. */
    char *saved_top = MP_STATE_THREAD(stack_top);
    size_t saved_limit = MP_STATE_THREAD(stack_limit);
    mp_stack_ctrl_init();
    mp_stack_set_limit(PYTHON_DEV_WORKER_STACK - PYTHON_DEV_STACK_MARGIN);
    nlr_buf_t outer;
    if (nlr_push(&outer) == 0) {
        python_run_enter(&outer);
        run_script(heap, heap_bytes, source, length);
        python_run_leave();
        nlr_pop();
    } else {
        python_run_leave();
        run_stopped(outer.ret_val);
    }
    s_live = false;
    MP_STATE_VM(dev_verbs) = MP_OBJ_NULL;
    MP_STATE_VM(dev_timers) = MP_OBJ_NULL;
    python_dev_stream_release_all();
    mp_deinit();
    MP_STATE_THREAD(stack_top) = saved_top;
    MP_STATE_THREAD(stack_limit) = saved_limit;
}
