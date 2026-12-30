/* asyncio for an app: MicroPython's own scheduler (py/modasyncio.c and the frozen half, freeze_asyncio.py) on the session's
 * worker. serve() (python_dev_vm.c) runs its loop while a task is left; the loop's one wait, io_wait() below, is where the
 * panel stops the run, runs timers and taps, and wakes a task whose request moved. Nothing of it is loaded, and no heap
 * spent, before `import asyncio` or the first coroutine. Compiled under CAP_PYTHON_SESSION. @req PLG-191 */
#include <stdio.h>
#include <string.h>

#include "py/builtin.h"
#include "py/emitglue.h"
#include "py/frozenmod.h"
#include "py/mphal.h"
#include "py/obj.h"
#include "py/objexcept.h"
#include "py/objmodule.h"
#include "py/runtime.h"

#include "python_dev.h"
#include "python_dev_async.h"
#include "python_vm.h"

#define PASS_MS (python_waits_any() ? 2 : 5)   /* between two looks at taps, timers and answers: as a blocking request's, else as serve()'s */
#define TICKS_MASK (MICROPY_PY_TIME_TICKS_PERIOD - 1)

MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_asyncio);   /* the module; MP_OBJ_NULL until it is needed */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_tasks);     /* a registration -> the task its handler last started; made with the first */

extern mp_obj_t mp_asyncio_context;   /* py/modasyncio.c: the module's globals, kept in a C static across interpreters */
extern const mp_frozen_module_t *const mp_frozen_mpy_content[];   /* py/frozen_asyncio.c: the one module */

mp_uint_t mp_hal_ticks_ms(void) { return python_dev_now_ms(); }   // namecheck: ok py/mphal.h's name

void python_tasks_reset(void)
{
    MP_STATE_VM(lumilang_asyncio) = MP_STATE_VM(lumilang_tasks) = MP_OBJ_NULL;
    MP_STATE_VM(lumilang_waits) = NULL;
    mp_asyncio_context = MP_OBJ_NULL;
}

/* ---------------------------------------------------------------- the module -- */

/* The frozen half run once as `asyncio`; registered only when it ran to its end. */
static mp_obj_t asyncio_module(void)
{
    if (MP_STATE_VM(lumilang_asyncio) != MP_OBJ_NULL) return MP_STATE_VM(lumilang_asyncio);
    const mp_frozen_module_t *frozen = mp_frozen_mpy_content[0];
    mp_module_context_t *context = m_new_obj(mp_module_context_t);
    context->module.base.type = &mp_type_module;
    context->module.globals = MP_OBJ_TO_PTR(mp_obj_new_dict(MICROPY_MODULE_DICT_SIZE));
    context->constants = frozen->constants;
    mp_obj_dict_store(MP_OBJ_FROM_PTR(context->module.globals), MP_OBJ_NEW_QSTR(MP_QSTR___name__), MP_OBJ_NEW_QSTR(MP_QSTR_asyncio));
    nlr_jump_callback_node_globals_locals_t caller = { .globals = mp_globals_get(), .locals = mp_locals_get() };
    mp_globals_set(context->module.globals);
    mp_locals_set(context->module.globals);
    nlr_push_jump_callback(&caller.callback, mp_globals_locals_set_from_nlr_jump_callback);
    mp_call_function_0(mp_make_function_from_proto_fun(frozen->proto_fun, context, NULL));
    nlr_pop_jump_callback(true);
    MP_STATE_VM(lumilang_asyncio) = MP_OBJ_FROM_PTR(context);
    mp_obj_dict_store(MP_OBJ_FROM_PTR(&MP_STATE_VM(mp_loaded_modules_dict)), MP_OBJ_NEW_QSTR(MP_QSTR_asyncio), MP_OBJ_FROM_PTR(context));
    return MP_OBJ_FROM_PTR(context);
}

static mp_obj_t asyncio_name(qstr name)
{
    return mp_obj_dict_get(MP_OBJ_FROM_PTR(mp_obj_module_get_globals(asyncio_module())), MP_OBJ_NEW_QSTR(name));
}

static const mp_obj_module_t panel_module;

/* `import`: a session's asyncio, time and calendar; a document's script finds none of them. */
mp_obj_t python_import(size_t count, const mp_obj_t *arguments)
{
    qstr name = python_dev_owns_vm() ? mp_obj_str_get_qstr(arguments[0]) : MP_QSTRnull;
    if (name == MP_QSTR_asyncio) return asyncio_module();
    if (name == MP_QSTR_time) return MP_OBJ_FROM_PTR(&python_time_module);
    if (name == MP_QSTR_calendar) return MP_OBJ_FROM_PTR(&python_calendar_module);
    if (name == MP_QSTR__panel) return MP_OBJ_FROM_PTR(&panel_module);
    return mp_builtin___import___default(count, arguments);
}

/* ---------------------------------------------------------------- the registrations' tasks -- */

static mp_obj_t queue_head(void)
{
    mp_obj_t peek[2];
    mp_load_method(asyncio_name(MP_QSTR__task_queue), MP_QSTR_peek, peek);
    return mp_call_method_n_kw(0, 0, peek);
}

mp_obj_t python_tasks_loop(void)
{
    if (!python_vm_running() || MP_STATE_VM(lumilang_asyncio) == MP_OBJ_NULL) return MP_OBJ_NULL;
    return queue_head() != mp_const_none || python_waits_any() ? asyncio_name(MP_QSTR__loop) : MP_OBJ_NULL;
}

bool python_task_busy(mp_obj_t registration)
{
    if (MP_STATE_VM(lumilang_tasks) == MP_OBJ_NULL) return false;
    mp_map_elem_t *entry = mp_map_lookup(mp_obj_dict_get_map(MP_STATE_VM(lumilang_tasks)), registration, MP_MAP_LOOKUP);
    if (!entry) return false;
    mp_obj_t done[2];
    mp_load_method(entry->value, MP_QSTR_done, done);
    return !mp_obj_is_true(mp_call_method_n_kw(0, 0, done));
}

void python_task_forget(mp_obj_t registration)
{
    if (MP_STATE_VM(lumilang_tasks) != MP_OBJ_NULL)
        mp_map_lookup(mp_obj_dict_get_map(MP_STATE_VM(lumilang_tasks)), registration, MP_MAP_LOOKUP_REMOVE_IF_FOUND);
}

void python_task_take(mp_obj_t returned, mp_obj_t registration)
{
    if (!mp_obj_is_type(returned, &mp_type_gen_instance) && !mp_obj_is_type(returned, &python_wait_type)) return;
    if (!python_dev_owns_vm()) mp_raise_TypeError(MP_ERROR_TEXT("async needs the network allowed"));
    mp_obj_t task = mp_call_function_1(asyncio_name(MP_QSTR_create_task), returned);
    if (registration == MP_OBJ_NULL) return;
    if (MP_STATE_VM(lumilang_tasks) == MP_OBJ_NULL) MP_STATE_VM(lumilang_tasks) = mp_obj_new_dict(1);
    mp_obj_dict_store(MP_STATE_VM(lumilang_tasks), registration, task);
}

/* ---------------------------------------------------------------- `_panel`, for the frozen half -- */

static const mp_obj_base_t io_queue;

mp_obj_t python_task_current(void)
{
    mp_obj_t task = asyncio_name(MP_QSTR_cur_task);
    if (task == mp_const_none) mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("await works inside an async function that runs as a task"));
    return task;
}

/* Task.cancel() finds remove() through it. */
void python_task_sleeps(mp_obj_t task) { mp_store_attr(task, MP_QSTR_data, MP_OBJ_FROM_PTR(&io_queue)); }

void python_task_wake(mp_obj_t task)
{
    mp_obj_t push[3];
    mp_load_method(asyncio_name(MP_QSTR__task_queue), MP_QSTR_push, push);
    push[2] = task;
    mp_call_method_n_kw(1, 0, push);
}

static bool never(void *unused)
{
    (void) unused;
    return false;
}

static void pause_ms(uint32_t bound)
{
    if (python_dev_wait(never, NULL, bound) == DEV_STOP) python_dev_vm_abort();
}

/* The loop's wait before every step: `limit` ms at most, 0 not at all, -1 until a task can run (the loop then takes one). */
static mp_obj_t io_wait(mp_obj_t self, mp_obj_t limit)
{
    (void) self;
    mp_int_t left = MP_OBJ_SMALL_INT_VALUE(limit);
    mp_obj_dict_store(MP_OBJ_FROM_PTR(mp_obj_module_get_globals(asyncio_module())), MP_OBJ_NEW_QSTR(MP_QSTR_cur_task), mp_const_none);
    for (;;) {
        pause_ms(0);   /* a stop, which no pass may miss */
        python_dev_handlers_run();
        if (!python_vm_running()) python_dev_vm_abort();   /* one of them failed: the app is over */
        bool woken = python_waits_serve();
        if (!left || woken || (left < 0 && queue_head() != mp_const_none)) break;
        mp_int_t pass = PASS_MS;
        pause_ms((uint32_t) (left > 0 && left < pass ? left : pass));
        if (left > 0) break;   /* the loop reckons anew */
    }
    python_dev_call_begin(false);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(io_wait_obj, io_wait);   // namecheck: ok MicroPython's macro

static mp_obj_t io_remove(mp_obj_t self, mp_obj_t task)
{
    (void) self;
    python_wait_remove(task);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(io_remove_obj, io_remove);   // namecheck: ok MicroPython's macro

/* What core.py asks of its IOQueue: `map` (does anyone wait), wait_io_event() and, for Task.cancel(), remove(). */
static void io_attr(mp_obj_t self, qstr attribute, mp_obj_t *destination)
{
    if (destination[0] != MP_OBJ_NULL) return;
    if (attribute == MP_QSTR_map) {
        destination[0] = mp_obj_new_bool(python_waits_any());
    } else if (attribute == MP_QSTR_wait_io_event || attribute == MP_QSTR_remove) {
        destination[0] = attribute == MP_QSTR_remove ? MP_OBJ_FROM_PTR(&io_remove_obj) : MP_OBJ_FROM_PTR(&io_wait_obj);
        destination[1] = self;
    }
}
static MP_DEFINE_CONST_OBJ_TYPE(io_queue_type, MP_QSTR_io_queue, MP_TYPE_FLAG_NONE, attr, io_attr);
static const mp_obj_base_t io_queue = { &io_queue_type };

static mp_obj_t panel_ticks(void) { return MP_OBJ_NEW_SMALL_INT(mp_hal_ticks_ms() & TICKS_MASK); }
static MP_DEFINE_CONST_FUN_OBJ_0(panel_ticks_obj, panel_ticks);   // namecheck: ok MicroPython's macro

static mp_obj_t panel_ticks_diff(mp_obj_t end, mp_obj_t start)
{
    mp_uint_t apart = (mp_uint_t) (MP_OBJ_SMALL_INT_VALUE(end) - MP_OBJ_SMALL_INT_VALUE(start)) + MICROPY_PY_TIME_TICKS_PERIOD / 2;
    return MP_OBJ_NEW_SMALL_INT((mp_int_t) (apart & TICKS_MASK) - MICROPY_PY_TIME_TICKS_PERIOD / 2);
}
static MP_DEFINE_CONST_FUN_OBJ_2(panel_ticks_diff_obj, panel_ticks_diff);   // namecheck: ok MicroPython's macro

static mp_obj_t panel_ticks_add(mp_obj_t ticks, mp_obj_t milliseconds)
{
    mp_int_t later = mp_obj_get_int(milliseconds);
    if (later >= MICROPY_PY_TIME_TICKS_PERIOD / 2) mp_raise_msg(&mp_type_OverflowError, MP_ERROR_TEXT("sleep: 6 days is the bound"));
    return MP_OBJ_NEW_SMALL_INT((MP_OBJ_SMALL_INT_VALUE(ticks) + later) & TICKS_MASK);
}
static MP_DEFINE_CONST_FUN_OBJ_2(panel_ticks_add_obj, panel_ticks_add);   // namecheck: ok MicroPython's macro

static void step_over(void *unused)
{
    (void) unused;
    python_dev_call_begin(false);
}

/* From core.py: `task`'s next step, `exception` thrown into it unless it is None. Only in here is an overrun the task's: the
 * loop around it is never told of one. */
static mp_obj_t panel_step(mp_obj_t task, mp_obj_t exception)
{
    mp_obj_t call[3];
    mp_load_method(mp_load_attr(task, MP_QSTR_coro), exception == mp_const_none ? MP_QSTR_send : MP_QSTR_throw, call);
    call[2] = exception;
    nlr_jump_callback_node_t over;
    nlr_push_jump_callback(&over, step_over);
    python_dev_call_begin(true);
    mp_call_method_n_kw(1, 0, call);
    nlr_pop_jump_callback(true);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(panel_step_obj, panel_step);   // namecheck: ok MicroPython's macro

/* ---------------------------------------------------------------- a task that failed -- */

/* What a step that ran too long raises: a RuntimeError to the script, told from its own by the type. */
static MP_DEFINE_CONST_OBJ_TYPE(overrun_type, MP_QSTR_RuntimeError, MP_TYPE_FLAG_NONE, make_new, mp_obj_exception_make_new,
                                print, mp_obj_exception_print, attr, mp_obj_exception_attr, parent, &mp_type_RuntimeError);

void python_dev_step_overran(void)
{
    mp_sched_exception(mp_obj_new_exception_msg_varg(&overrun_type, MP_ERROR_TEXT("ran %d s without an await"), (int) (PYTHON_APP_CALL_CPU_MS / 1000u)));
}

typedef struct { char *text; size_t used, room; } name_t;
static void name_write(void *data, const char *text, size_t length)
{
    name_t *name = data;
    for (size_t index = 0; index < length && name->used + 1 < name->room; index++) name->text[name->used++] = text[index];
    name->text[name->used] = '\0';
}

/* on("verb"), every(period) or `task name`, by whose handler started it, else by its coroutine. */
static void task_name(mp_obj_t task, char *out, size_t room)
{
    mp_map_t *started = MP_STATE_VM(lumilang_tasks) == MP_OBJ_NULL ? NULL : mp_obj_dict_get_map(MP_STATE_VM(lumilang_tasks));
    for (size_t slot = 0; started && slot < started->alloc; slot++) {
        if (!mp_map_slot_is_filled(started, slot) || started->table[slot].value != task) continue;
        mp_obj_t registration = started->table[slot].key;
        if (mp_obj_is_small_int(registration)) snprintf(out, room, "every(%u)", (unsigned) python_vm_period((unsigned) MP_OBJ_SMALL_INT_VALUE(registration)));
        else snprintf(out, room, "on(\"%s\")", mp_obj_str_get_str(registration));
        return;
    }
    char printed[72] = "";   /* <generator object 'name' at 0x...>: the name has no other public way out */
    name_t name = { printed, 0, sizeof printed };
    mp_print_t print = { &name, name_write };
    mp_obj_print_helper(&print, mp_load_attr(task, MP_QSTR_coro), PRINT_REPR);
    char *from = strchr(printed, '\''), *to = from ? strchr(from + 1, '\'') : NULL;
    if (to) *to = '\0';
    snprintf(out, room, "task %s", to ? from + 1 : "");
}

/* The line of the script itself nearest to where it was raised; 0: none. */
static unsigned script_line(mp_obj_t exception)
{
    size_t count, *frames;
    mp_obj_exception_get_traceback(exception, &count, &frames);
    for (size_t at = 0; at + 2 < count; at += 3)
        if (frames[at] == MP_QSTR_script) return (unsigned) frames[at + 1];
    return 0;
}

/* From core.py: `task` ended by `exception` and nobody awaited it. The app ends, as after a plain handler's; a step that
 * ran too long ends its task alone. */
static mp_obj_t panel_task_failed(mp_obj_t task, mp_obj_t exception)
{
    bool alone = mp_obj_is_exact_type(exception, &overrun_type);
    char name[40], error[96], line[20] = "", text[160];   /* the end's words keep its first 119 bytes */
    mp_obj_print_exception(&mp_plat_print, exception);
    python_dev_last_line(MP_OBJ_TO_PTR(exception), error, sizeof error);
    task_name(task, name, sizeof name);
    unsigned at = script_line(exception);
    if (at) snprintf(line, sizeof line, ", line %u", at);
    snprintf(text, sizeof text, "%s%s: %s", name, line, error);
    python_dev_task_failed(text, alone);
    if (alone) return mp_const_none;
    python_dev_end(DEV_ERROR, text);
    python_dev_vm_abort();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(panel_task_failed_obj, panel_task_failed);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t panel_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR_ticks), MP_ROM_PTR(&panel_ticks_obj) },
    { MP_ROM_QSTR(MP_QSTR_ticks_diff), MP_ROM_PTR(&panel_ticks_diff_obj) },
    { MP_ROM_QSTR(MP_QSTR_ticks_add), MP_ROM_PTR(&panel_ticks_add_obj) },
    { MP_ROM_QSTR(MP_QSTR_io_queue), MP_ROM_PTR(&io_queue) },
    { MP_ROM_QSTR(MP_QSTR_step), MP_ROM_PTR(&panel_step_obj) },
    { MP_ROM_QSTR(MP_QSTR_task_failed), MP_ROM_PTR(&panel_task_failed_obj) },
};
static MP_DEFINE_CONST_DICT(panel_globals, panel_globals_table);   // namecheck: ok MicroPython's macro
static const mp_obj_module_t panel_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &panel_globals };
