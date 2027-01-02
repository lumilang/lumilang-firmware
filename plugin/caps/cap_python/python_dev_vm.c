/* The session's interpreter: its own heap, the worker's stack, and a `lumilang` of its own - the document's core
 * (python_vm.c) routed through the UI task, plus write, stdin, http, json, xml, network, ssdp and, in a dev
 * session, i2c and (in a set with cap_ble) ble. print() and tracebacks go to the dev session's output ring, an app's
 * to the log (MP_PLAT_PRINT_STRN, port/mpconfigport.h). Scanned and compiled under CAP_PYTHON_SESSION. @req DEV-49 @req PLG-124 */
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

#if PANEL_DEV_PYTHON
#include "cap_i2c_python.h"
#endif
#include "cap_network_python.h"
#include "cap_ssdp_python.h"
#if CAP_PYTHON_BLE
#include "cap_ble_python.h"
#endif
#include "python_lumilang_core.h"
#include "python_dev.h"
#include "python_dev_async.h"
#include "python_json.h"
#include "python_vm.h"

extern const mp_obj_module_t python_dev_http_module;
extern const mp_obj_base_t python_storage_obj;   /* python_dev_store.c */
extern const mp_obj_fun_builtin_fixed_t python_dev_secret_obj;   // namecheck: ok MicroPython's MP_DEFINE_CONST_FUN_OBJ names its objects _obj
extern const mp_obj_module_t json_stream_module;
extern const mp_obj_module_t xml_stream_module;
static bool s_live;   /* this file's interpreter is up: print() goes to the ring */

void python_dev_print(const char *text, size_t length)
{
    if (!s_live || !python_dev_owns_vm()) {
        python_document_print(text, length);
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
        python_json_write((void *) value, text, bound);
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
    mp_obj_t value = (mp_obj_t) python_json_read(text.block, (size_t) length);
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

#ifdef CAP_PYTHON_SURFACES_PART
#include CAP_PYTHON_SURFACES_PART   /* @req DEV-63: the Android app's build alone names one */
#else
#define PYTHON_RENDER_OBJECT dev_render_obj
#define PYTHON_SURFACE_ENTRIES
#endif

static const mp_rom_map_elem_t dev_globals_table[] = {
    PYTHON_LUMILANG_CORE_ENTRIES
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&dev_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_render), MP_ROM_PTR(&PYTHON_RENDER_OBJECT) },
    PYTHON_SURFACE_ENTRIES
    { MP_ROM_QSTR(MP_QSTR_document), MP_ROM_PTR(&dev_document_obj) },
    { MP_ROM_QSTR(MP_QSTR_stdin), MP_ROM_PTR(&stdin_module) },
    { MP_ROM_QSTR(MP_QSTR_http), MP_ROM_PTR(&python_dev_http_module) },
    { MP_ROM_QSTR(MP_QSTR_secret), MP_ROM_PTR(&python_dev_secret_obj) },
    { MP_ROM_QSTR(MP_QSTR_storage), MP_ROM_PTR(&python_storage_obj) },
    { MP_ROM_QSTR(MP_QSTR_json), MP_ROM_PTR(&json_stream_module) },
    { MP_ROM_QSTR(MP_QSTR_xml), MP_ROM_PTR(&xml_stream_module) },
#if PANEL_DEV_PYTHON
    { MP_ROM_QSTR(MP_QSTR_i2c), MP_ROM_PTR(&i2c_python_module) },   /* only a dev session takes an I2C grant */
#endif
    { MP_ROM_QSTR(MP_QSTR_network), MP_ROM_PTR(&network_python_module) },
    { MP_ROM_QSTR(MP_QSTR_ssdp), MP_ROM_PTR(&ssdp_python_module) },
#if CAP_PYTHON_BLE
    { MP_ROM_QSTR(MP_QSTR_ble), MP_ROM_PTR(&ble_python_module) },
#endif
};
static MP_DEFINE_CONST_DICT(dev_globals, dev_globals_table);
static const mp_obj_module_t dev_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &dev_globals };

/* ------------------------------------------------------------------------------------------- running -- */

/* lumilang.get through the UI task. */
static bool session_read(const char *key, cap_python_value_t *out)
{
    bool found = false;
    python_dev_waited(python_dev_get(key, out, &found), "lumilang.get()");
    return found;
}

static void session_begin(uint32_t budget_ms)
{
    (void) budget_ms;   /* an app's own per-call bound, and a dev run's whole-run one, are the session's */
    python_dev_call_begin(false);
}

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

void python_dev_last_line(void *exception, char *out, size_t room)
{
    out[0] = '\0';
    tail_t tail = { out, 0, room };
    mp_print_t print = { &tail, tail_write };
    mp_obj_print_exception(&print, MP_OBJ_FROM_PTR(exception));
}

static void session_failed(void *exception, const char *what, uint32_t budget_ms)
{
    (void) budget_ms;
    if (!exception) {
        python_dev_end(DEV_STOP, "stopped");   /* the reason was set first, which this does not overwrite */
        return;
    }
    mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(exception));
    char last[120];
    python_dev_last_line(exception, last, sizeof last);
    python_dev_error(what ? "run" : "compile", last);
    python_dev_end(DEV_ERROR, last);
}

/* A floored every(): said where the script's print() goes. */
static void session_say(const char *text) { mp_printf(&mp_plat_print, "%s\n", text); }

static const python_route_t SESSION_ROUTE = {
    session_read, python_dev_queue_write, python_dev_queue_emit, python_dev_now_ms, session_begin, session_failed,
    session_say, &dev_module, NULL, python_dev_batch,
};

static bool never(void *unused)
{
    (void) unused;
    return false;
}

/* @cost O(timers) per pass */
void python_dev_handlers_run(void)
{
    python_vm_tick(python_dev_now_ms());
    char verb[CAP_PYTHON_VERB_BYTES];
    while (python_vm_running() && python_dev_take_verb(verb, sizeof verb)) python_vm_verb(verb);
}

/* every(), on() and the tasks after the top level, on the worker, until the session ends. While a task is left asyncio's
 * loop runs, whose wait serves the handlers too (python_dev_async.c). */
static void serve(void)
{
    for (;;) {
        if (!python_tasks_run()) return;
        if (!python_vm_serving() || python_dev_wait(never, NULL, 5) == DEV_STOP) return;
        python_dev_handlers_run();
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

/* Kept a frame below the stack top: a root above it (the parse tree mid-compile) is freed by a collection (#4831). */
static __attribute__((noinline)) void run_on_heap(void *heap, size_t heap_bytes, const char *source, size_t length)
{
    python_doc_interpreter_release();
    s_live = true;
    if (python_vm_start(heap, heap_bytes, source, length, &SESSION_ROUTE, python_dev_started)) serve();
}

void python_dev_vm_run(void *heap, size_t heap_bytes, const char *source, size_t length)
{
    /* The worker's stack for the stack check and the collector; the document's task gets its own back after. */
    char *saved_top = MP_STATE_THREAD(stack_top);
    size_t saved_limit = MP_STATE_THREAD(stack_limit);
    volatile int top_marker = 0;
    mp_stack_set_top((void *) &top_marker);
    mp_stack_set_limit(PYTHON_DEV_WORKER_STACK - PYTHON_DEV_STACK_MARGIN);
    nlr_buf_t outer;
    if (nlr_push(&outer) == 0) {
        python_run_enter(&outer);
        run_on_heap(heap, heap_bytes, source, length);
        python_run_leave();
        nlr_pop();
    } else {
        python_run_leave();
        run_stopped(outer.ret_val);
    }
    s_live = false;
    python_dev_stream_release_all();
    python_dev_filter_release_all();
    python_vm_stop();
    MP_STATE_THREAD(stack_top) = saved_top;
    MP_STATE_THREAD(stack_limit) = saved_limit;
}
