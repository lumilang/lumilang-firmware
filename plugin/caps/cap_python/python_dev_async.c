/* asyncio for an app: MicroPython's own files, unchanged and frozen (freeze_asyncio.py), on the session's worker. Their loop
 * (core.py's run_until_complete()) runs in serve() (python_dev_vm.c) while a task is left. What they import is made here: the
 * clock, and a select.poll() whose one wait is where the panel stops the run, runs timers and taps, and tells which request
 * moved. Nothing of it is loaded, and no heap spent, before `import asyncio` or the first coroutine. Compiled under
 * CAP_PYTHON_SESSION. @req PLG-191 */
#include <stdio.h>
#include <string.h>

#include "py/builtin.h"
#include "py/emitglue.h"
#include "py/frozenmod.h"
#include "py/mphal.h"
#include "py/obj.h"
#include "py/objexcept.h"
#include "py/objmodule.h"
#include "py/objtype.h"
#include "py/runtime.h"

#include "python_dev.h"
#include "python_dev_async.h"
#include "python_vm.h"

#define PASS_MS (python_waits_any() ? 2 : 5)   /* between two looks at taps, timers and answers: as a blocking request's, else as serve()'s */
#define TICKS_MASK (MICROPY_PY_TIME_TICKS_PERIOD - 1)

MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_asyncio);   /* the module, its parts under their names in it; MP_OBJ_NULL until it is needed */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_core);      /* core.py's */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_loop);      /* its run_until_complete() */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_task);      /* its Task */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_moved);     /* a request whose task can go on, until poll_next() gives it: a script may drop it from the IOQueue */
MP_REGISTER_ROOT_POINTER(mp_obj_t lumilang_tasks);     /* a registration -> the task its handler last started; made with the first */

static bool s_loading;   /* the frozen files run, the one importer of each other and of `_panel` */
static bool s_serves;    /* the top level is over */
static bool s_async;     /* the script's text has the word `async`, without which it can make no coroutine */
/* Whose turn it is. The frozen loop alone waits, steps and reports, in that order: a script finds the three by name, and a
 * handler or a step that called one would start its own bound anew. */
static enum { LOOP_NONE, LOOP_RUNS, LOOP_WAITS, LOOP_WAITED, LOOP_STEPS, LOOP_STEPPED } s_loop;

mp_uint_t mp_hal_ticks_ms(void) { return python_dev_now_ms(); }   // namecheck: ok py/mphal.h's name

void python_tasks_reset(const char *source, size_t length)
{
    s_async = memmem(source, length, "async", 5) != NULL;
    MP_STATE_VM(lumilang_asyncio) = MP_STATE_VM(lumilang_core) = MP_STATE_VM(lumilang_loop) = MP_STATE_VM(lumilang_task) = MP_STATE_VM(lumilang_tasks) = MP_OBJ_NULL;
    MP_STATE_VM(lumilang_waits) = NULL;
    s_loading = s_serves = false;
    s_loop = LOOP_NONE;
    MP_STATE_VM(lumilang_moved) = MP_OBJ_NULL;
}

/* ---------------------------------------------------------------- the module -- */

static mp_obj_t name_of(mp_obj_t module, qstr name) { return mp_obj_dict_get(MP_OBJ_FROM_PTR(mp_obj_module_get_globals(module)), MP_OBJ_NEW_QSTR(name)); }
static mp_obj_t asyncio_module(void);

/* A frozen file run as a module, entered first as `*into` or into asyncio itself: they import each other in a ring. */
static mp_obj_t part_load(qstr name, mp_obj_t *into)
{
    char file[16];
    int kind;
    void *found;
    snprintf(file, sizeof file, "%s.py", qstr_str(name));
    if (mp_find_frozen_module(file, &kind, &found) != MP_IMPORT_STAT_FILE) mp_raise_type(&mp_type_ImportError);
    const mp_frozen_module_t *frozen = found;
    mp_module_context_t *context = m_new_obj(mp_module_context_t);
    context->module.base.type = &mp_type_module;
    context->module.globals = MP_OBJ_TO_PTR(mp_obj_new_dict(MICROPY_MODULE_DICT_SIZE));
    context->constants = frozen->constants;
    mp_obj_dict_store(MP_OBJ_FROM_PTR(context->module.globals), MP_OBJ_NEW_QSTR(MP_QSTR___name__), MP_OBJ_NEW_QSTR(name));
    if (into) *into = MP_OBJ_FROM_PTR(context);
    else mp_obj_dict_store(MP_OBJ_FROM_PTR(mp_obj_module_get_globals(MP_STATE_VM(lumilang_asyncio))), MP_OBJ_NEW_QSTR(name), MP_OBJ_FROM_PTR(context));
    nlr_jump_callback_node_globals_locals_t caller = { .globals = mp_globals_get(), .locals = mp_locals_get() };
    mp_globals_set(context->module.globals);
    mp_locals_set(context->module.globals);
    nlr_push_jump_callback(&caller.callback, mp_globals_locals_set_from_nlr_jump_callback);
    mp_call_function_0(mp_make_function_from_proto_fun(frozen->proto_fun, context, NULL));
    nlr_pop_jump_callback(true);
    return MP_OBJ_FROM_PTR(context);
}

/* `from .name import ...`, or `from . import name` with the name still to come (the import's list). */
static mp_obj_t part_import(qstr name, mp_obj_t list)
{
    mp_obj_t whole = MP_STATE_VM(lumilang_asyncio);
    bool bare = name == MP_QSTR_;
    if (bare) name = mp_obj_str_get_qstr(mp_obj_subscr(list, MP_OBJ_NEW_SMALL_INT(0), MP_OBJ_SENTINEL));
    mp_map_elem_t *there = mp_map_lookup(&mp_obj_module_get_globals(whole)->map, MP_OBJ_NEW_QSTR(name), MP_MAP_LOOKUP);
    mp_obj_t part = there ? there->value : part_load(name, NULL);
    return bare ? whole : part;
}

static void load_failed(void *unused)
{
    (void) unused;
    s_loading = false;
    MP_STATE_VM(lumilang_asyncio) = MP_OBJ_NULL;   /* what it made is garbage */
}

static mp_obj_t asyncio_module(void)
{
    if (MP_STATE_VM(lumilang_asyncio) != MP_OBJ_NULL) return MP_STATE_VM(lumilang_asyncio);
    nlr_jump_callback_node_t failed;
    nlr_push_jump_callback(&failed, load_failed);
    s_loading = true;
    mp_obj_t module = part_load(MP_QSTR_asyncio, &MP_STATE_VM(lumilang_asyncio));
    MP_STATE_VM(lumilang_core) = name_of(module, MP_QSTR_core);
    MP_STATE_VM(lumilang_task) = name_of(MP_STATE_VM(lumilang_core), MP_QSTR_Task);
    mp_obj_dict_store(MP_OBJ_FROM_PTR(&MP_STATE_VM(mp_loaded_modules_dict)), MP_OBJ_NEW_QSTR(MP_QSTR_asyncio), module);
    nlr_pop_jump_callback(false);
    s_loading = false;
    return module;
}

static mp_obj_t core_name(qstr name)
{
    asyncio_module();
    return name_of(MP_STATE_VM(lumilang_core), name);
}

static const mp_obj_module_t panel_module;

/* What only a session has; MP_OBJ_NULL: `name` is none of it. */
static mp_obj_t session_module(qstr name)
{
    if (name != MP_QSTR_asyncio && name != MP_QSTR_time && name != MP_QSTR_calendar && name != MP_QSTR_datetime) return MP_OBJ_NULL;
    if (!python_dev_owns_vm()) mp_raise_msg_varg(&mp_type_ImportError, MP_ERROR_TEXT("%q needs the network allowed"), name == MP_QSTR_asyncio ? MP_QSTR_async : name);
    if (name == MP_QSTR_asyncio) return asyncio_module();
    return MP_OBJ_FROM_PTR(name == MP_QSTR_time ? &python_time_module : name == MP_QSTR_calendar ? &python_calendar_module : &python_datetime_module);
}

/* `import`: a session's asyncio, time and calendar; a document's script is told what they need. A module
 * MicroPython gains is not importable before it is listed here, and what asyncio's files import is theirs alone. */
mp_obj_t python_import(size_t count, const mp_obj_t *arguments)
{
    static const qstr_short_t PUBLIC[] = {MP_QSTR_lumilang, MP_QSTR_math, MP_QSTR_json, MP_QSTR_struct, MP_QSTR_errno, MP_QSTR_builtins};
    qstr name = mp_obj_str_get_qstr(arguments[0]);
    if (s_loading) {
        if (count > 4 && arguments[4] == MP_OBJ_NEW_SMALL_INT(1)) return part_import(name, arguments[3]);
        if (name == MP_QSTR_time || name == MP_QSTR_sys || name == MP_QSTR_select || name == MP_QSTR__panel) return MP_OBJ_FROM_PTR(&panel_module);
    } else {
        mp_obj_t module = session_module(name);
        if (module != MP_OBJ_NULL) return module;
    }
    bool known = false;
    for (size_t at = 0; at < MP_ARRAY_SIZE(PUBLIC); at++) known |= name == PUBLIC[at];
    if (!known) mp_raise_msg_varg(&mp_type_ImportError, MP_ERROR_TEXT("no module named '%q'"), name);
    return mp_builtin___import___default(count, arguments);
}

/* ---------------------------------------------------------------- the registrations' tasks -- */

static mp_obj_t queue_head(void)
{
    mp_obj_t peek[2];
    mp_load_method(core_name(MP_QSTR__task_queue), MP_QSTR_peek, peek);
    return mp_call_method_n_kw(0, 0, peek);
}

bool python_tasks_run(void)
{
    s_serves = true;
    if (!python_vm_running() || MP_STATE_VM(lumilang_asyncio) == MP_OBJ_NULL) return true;
    python_dev_call_begin(false);   /* the loop returns when no task is left; the queue it asks may be the script's */
    s_loop = LOOP_RUNS;
    bool lives = python_vm_loop(MP_STATE_VM(lumilang_loop));
    s_loop = LOOP_NONE;
    return lives;
}

static void run_over(void *unused)
{
    (void) unused;
    s_loop = LOOP_NONE;
}

/* asyncio.run()'s loop, for the script's top level: a handler's would hold up what called it. */
static mp_obj_t panel_run(size_t count, const mp_obj_t *task)
{
    if (s_loading || s_serves || s_loop != LOOP_NONE) mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("asyncio.run() is for the script's top level: use asyncio.create_task(...)"));
    if (!count) return mp_const_none;   /* asked before run() makes its task */
    nlr_jump_callback_node_t over;
    nlr_push_jump_callback(&over, run_over);
    s_loop = LOOP_RUNS;
    mp_obj_t result = mp_call_function_1(MP_STATE_VM(lumilang_loop), *task);
    nlr_pop_jump_callback(true);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(panel_run_obj, 0, 1, panel_run);   // namecheck: ok MicroPython's macro

/* core.py's own loop for serve(); what asyncio.run() and the loop object call instead. */
static mp_obj_t panel_top_level(mp_obj_t loop)
{
    if (s_loading) MP_STATE_VM(lumilang_loop) = loop;
    return MP_OBJ_FROM_PTR(&panel_run_obj);
}
static MP_DEFINE_CONST_FUN_OBJ_1(panel_top_level_obj, panel_top_level);   // namecheck: ok MicroPython's macro

bool python_task_busy(mp_obj_t registration)
{
    if (MP_STATE_VM(lumilang_tasks) == MP_OBJ_NULL) return false;
    mp_map_elem_t *entry = mp_map_lookup(mp_obj_dict_get_map(MP_STATE_VM(lumilang_tasks)), registration, MP_MAP_LOOKUP);
    if (!entry) return false;
    /* Task.done(), read: this runs outside the bounds, where nothing a script can replace may be called */
    mp_map_elem_t *state = mp_map_lookup(&((mp_obj_instance_t *) MP_OBJ_TO_PTR(entry->value))->members, MP_OBJ_NEW_QSTR(MP_QSTR_state), MP_MAP_LOOKUP);
    return state && state->value != mp_const_none && state->value != mp_const_false;
}

void python_task_forget(mp_obj_t registration)
{
    if (MP_STATE_VM(lumilang_tasks) != MP_OBJ_NULL)
        mp_map_lookup(mp_obj_dict_get_map(MP_STATE_VM(lumilang_tasks)), registration, MP_MAP_LOOKUP_REMOVE_IF_FOUND);
}

void python_task_take(mp_obj_t returned, mp_obj_t registration)
{
    bool coroutine = s_async && mp_obj_is_type(returned, &mp_type_gen_instance);   /* else a plain generator, which is left alone like any result */
    if (!coroutine && !mp_obj_is_type(returned, &python_wait_type)) return;
    if (!python_dev_owns_vm()) mp_raise_TypeError(MP_ERROR_TEXT("async needs the network allowed"));
    mp_obj_t task = mp_call_function_1(name_of(asyncio_module(), MP_QSTR_create_task), returned);
    if (MP_OBJ_FROM_PTR(mp_obj_get_type(task)) != MP_STATE_VM(lumilang_task)) mp_raise_TypeError(MP_ERROR_TEXT("create_task() gives a task"));
    if (registration == MP_OBJ_NULL) return;
    if (MP_STATE_VM(lumilang_tasks) == MP_OBJ_NULL) MP_STATE_VM(lumilang_tasks) = mp_obj_new_dict(1);
    mp_obj_dict_store(MP_STATE_VM(lumilang_tasks), registration, task);
}

/* ---------------------------------------------------------------- what core.py imports -- */

mp_obj_t python_task_current(void)
{
    mp_obj_t task = core_name(MP_QSTR_cur_task);
    if (task == mp_const_none) mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("await works inside an async function that runs as a task"));
    return task;
}

static void io_queue_call(qstr method, mp_obj_t argument)
{
    mp_obj_t call[3];
    mp_load_method(core_name(MP_QSTR__io_queue), method, call);
    call[2] = argument;
    mp_call_method_n_kw(1, 0, call);
}

/* As a task that waits to read a socket: core.py's IOQueue registers it below, and its remove() ends the wait. */
void python_task_sleeps(mp_obj_t wait) { io_queue_call(MP_QSTR_queue_read, wait); }
void python_task_gives_up(mp_obj_t task) { io_queue_call(MP_QSTR_remove, task); }

static bool never(void *unused)
{
    (void) unused;
    return false;
}

static void pause_ms(uint32_t bound)
{
    if (python_dev_wait(never, NULL, bound) == DEV_STOP) python_dev_vm_abort();
}

static void require_loop(bool turn)
{
    if (!turn) mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("the panel runs the loop"));
}

typedef struct { mp_obj_base_t base; mp_obj_t pair; } poll_t;   /* `pair`: the one tuple it hands out, so that the loop needs no heap */

/* The loop's wait before every step: `limit` ms at most, 0 not at all, -1 until a task can run. It is its own iterator. */
static mp_obj_t poll_wait(mp_obj_t self, mp_obj_t limit)
{
    require_loop(s_loop == LOOP_RUNS || s_loop == LOOP_WAITED || s_loop == LOOP_STEPPED);
    s_loop = LOOP_WAITS;
    mp_int_t left = MP_OBJ_SMALL_INT_VALUE(limit);
    mp_obj_dict_store(MP_OBJ_FROM_PTR(mp_obj_module_get_globals(MP_STATE_VM(lumilang_core))), MP_OBJ_NEW_QSTR(MP_QSTR_cur_task), mp_const_none);
    for (;;) {
        pause_ms(0);   /* a stop, which no pass may miss */
        python_dev_handlers_run();
        if (!python_vm_running()) python_dev_vm_abort();   /* one of them failed: the app is over */
        python_dev_call_begin(false);
        MP_STATE_VM(lumilang_moved) = python_waits_serve();
        if (!left || MP_STATE_VM(lumilang_moved) != MP_OBJ_NULL || (left < 0 && queue_head() != mp_const_none)) break;
        mp_int_t pass = PASS_MS;
        pause_ms((uint32_t) (left > 0 && left < pass ? left : pass));
        if (left > 0) break;   /* the loop reckons anew */
    }
    s_loop = LOOP_WAITED;
    python_dev_call_begin(false);
    return self;
}
static MP_DEFINE_CONST_FUN_OBJ_2(poll_wait_obj, poll_wait);   // namecheck: ok MicroPython's macro

/* (request, POLLIN) for each whose task can go on. */
static mp_obj_t poll_next(mp_obj_t self)
{
    poll_t *poll = MP_OBJ_TO_PTR(self);
    mp_obj_t moved = MP_STATE_VM(lumilang_moved);
    if (moved == MP_OBJ_NULL) return MP_OBJ_STOP_ITERATION;
    ((mp_obj_tuple_t *) MP_OBJ_TO_PTR(poll->pair))->items[0] = moved;   /* first: a collection may run in the next call */
    MP_STATE_VM(lumilang_moved) = python_waits_serve();
    return poll->pair;
}

static mp_obj_t poll_register(size_t count, const mp_obj_t *arguments)
{
    (void) count;
    if (!mp_obj_is_type(arguments[1], &python_wait_type)) mp_raise_TypeError(MP_ERROR_TEXT("a request"));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(poll_register_obj, 3, 3, poll_register);   // namecheck: ok MicroPython's macro

static mp_obj_t poll_unregister(mp_obj_t self, mp_obj_t wait)
{
    (void) self;
    if (mp_obj_is_type(wait, &python_wait_type)) python_wait_remove(wait);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(poll_unregister_obj, poll_unregister);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t poll_methods_table[] = {
    { MP_ROM_QSTR(MP_QSTR_register), MP_ROM_PTR(&poll_register_obj) },
    { MP_ROM_QSTR(MP_QSTR_unregister), MP_ROM_PTR(&poll_unregister_obj) },
    { MP_ROM_QSTR(MP_QSTR_ipoll), MP_ROM_PTR(&poll_wait_obj) },
};
static MP_DEFINE_CONST_DICT(poll_methods, poll_methods_table);   // namecheck: ok MicroPython's macro
static MP_DEFINE_CONST_OBJ_TYPE(poll_type, MP_QSTR_poll, MP_TYPE_FLAG_ITER_IS_ITERNEXT, iter, poll_next, locals_dict, &poll_methods);

static mp_obj_t panel_poll(void)
{
    const mp_obj_t pair[] = { mp_const_none, MP_OBJ_NEW_SMALL_INT(1) };
    poll_t *poll = mp_obj_malloc(poll_t, &poll_type);
    poll->pair = mp_obj_new_tuple(2, pair);
    return MP_OBJ_FROM_PTR(poll);
}
static MP_DEFINE_CONST_FUN_OBJ_0(panel_poll_obj, panel_poll);   // namecheck: ok MicroPython's macro

static mp_obj_t panel_ticks(void) { return MP_OBJ_NEW_SMALL_INT(mp_hal_ticks_ms() & TICKS_MASK); }
MP_DEFINE_CONST_FUN_OBJ_0(python_ticks_obj, panel_ticks);   // namecheck: ok MicroPython's macro

static mp_obj_t panel_ticks_diff(mp_obj_t end, mp_obj_t start)
{
    mp_uint_t apart = (mp_uint_t) mp_obj_get_int(end) - (mp_uint_t) mp_obj_get_int(start) + MICROPY_PY_TIME_TICKS_PERIOD / 2;
    return MP_OBJ_NEW_SMALL_INT((mp_int_t) (apart & TICKS_MASK) - MICROPY_PY_TIME_TICKS_PERIOD / 2);
}
MP_DEFINE_CONST_FUN_OBJ_2(python_ticks_diff_obj, panel_ticks_diff);   // namecheck: ok MicroPython's macro

static mp_obj_t panel_ticks_add(mp_obj_t ticks, mp_obj_t milliseconds)
{
    mp_int_t later = mp_obj_get_int(milliseconds);
    if (later >= MICROPY_PY_TIME_TICKS_PERIOD / 2) mp_raise_msg(&mp_type_OverflowError, MP_ERROR_TEXT("sleep: 6 days is the bound"));
    return MP_OBJ_NEW_SMALL_INT(((mp_uint_t) mp_obj_get_int(ticks) + (mp_uint_t) later) & TICKS_MASK);
}
MP_DEFINE_CONST_FUN_OBJ_2(python_ticks_add_obj, panel_ticks_add);   // namecheck: ok MicroPython's macro

static void step_over(void *unused)
{
    (void) unused;
    s_loop = LOOP_STEPPED;
    python_dev_call_begin(false);
}

/* A task's coroutine as core.py steps it. Only in here is an overrun the task's: the loop around it is never told of one. */
typedef struct { mp_obj_base_t base; mp_obj_t coro; } bounded_t;

/* A task that waits has `data`, or a new key in the loop's queue: the mark is a past that no sleep gives, and cancel() reads it as one. */
static mp_obj_t step_mark(void) { return MP_OBJ_NEW_SMALL_INT((mp_hal_ticks_ms() - MICROPY_PY_TIME_TICKS_PERIOD / 4) & TICKS_MASK); }
static bool waits(mp_obj_t task, mp_obj_t mark) { return mp_load_attr(task, MP_QSTR_ph_key) != mark || mp_load_attr(task, MP_QSTR_data) != mp_const_none; }

/* A yield that no queue holds, which nothing would ever wake: it raises in the coroutine, which may handle it and wait, or end with its
 * locks released and its line told. One that yields so again ends there: to close it would run its `finally`, which may wait. */
static void yield_refused(mp_obj_t coro, mp_obj_t task, mp_obj_t mark)
{
    mp_obj_t call[3], error = mp_obj_new_exception_msg(&mp_type_TypeError, MP_ERROR_TEXT("a task waits with await, not with yield"));
    mp_load_method(coro, MP_QSTR_throw, call);
    call[2] = error;
    if (mp_call_method_n_kw(1, 0, call) == mp_const_none && waits(task, mark)) return;
    nlr_raise(error);
}

static mp_obj_t bounded_step(mp_obj_t self, mp_obj_t argument, qstr method)
{
    require_loop(s_loop == LOOP_WAITED);
    s_loop = LOOP_STEPS;
    mp_obj_t call[3];
    nlr_jump_callback_node_t over;
    nlr_push_jump_callback(&over, step_over);
    mp_obj_t coro = ((bounded_t *) MP_OBJ_TO_PTR(self))->coro;
    mp_load_method(coro, method, call);
    call[2] = argument;
    mp_obj_t task = python_task_current(), mark = step_mark();
    mp_store_attr(task, MP_QSTR_ph_key, mark);
    python_dev_call_begin(true);
    if (mp_call_method_n_kw(1, 0, call) != mp_const_none || !waits(task, mark)) yield_refused(coro, task, mark);
    nlr_pop_jump_callback(true);
    return mp_const_none;
}
static mp_obj_t bounded_send(mp_obj_t self, mp_obj_t value) { return bounded_step(self, value, MP_QSTR_send); }
static MP_DEFINE_CONST_FUN_OBJ_2(bounded_send_obj, bounded_send);   // namecheck: ok MicroPython's macro
static mp_obj_t bounded_throw(mp_obj_t self, mp_obj_t exception) { return bounded_step(self, exception, MP_QSTR_throw); }
static MP_DEFINE_CONST_FUN_OBJ_2(bounded_throw_obj, bounded_throw);   // namecheck: ok MicroPython's macro
static const mp_rom_map_elem_t bounded_methods_table[] = { { MP_ROM_QSTR(MP_QSTR_send), MP_ROM_PTR(&bounded_send_obj) }, { MP_ROM_QSTR(MP_QSTR_throw), MP_ROM_PTR(&bounded_throw_obj) } };
static MP_DEFINE_CONST_DICT(bounded_methods, bounded_methods_table);   // namecheck: ok MicroPython's macro
static MP_DEFINE_CONST_OBJ_TYPE(bounded_type, MP_QSTR_coroutine, MP_TYPE_FLAG_NONE, locals_dict, &bounded_methods);

static mp_obj_t panel_bounded(mp_obj_t coro)
{
    mp_obj_t send[2];
    mp_load_method_maybe(coro, MP_QSTR_send, send);
    if (send[0] == MP_OBJ_NULL) mp_raise_TypeError(MP_ERROR_TEXT("coroutine expected"));
    bounded_t *bounded = mp_obj_malloc(bounded_t, &bounded_type);
    bounded->coro = coro;
    return MP_OBJ_FROM_PTR(bounded);
}
static MP_DEFINE_CONST_FUN_OBJ_1(panel_bounded_obj, panel_bounded);   // namecheck: ok MicroPython's macro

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
    mp_obj_t coro = mp_load_attr(task, MP_QSTR_coro);
    if (mp_obj_is_type(coro, &bounded_type)) coro = ((bounded_t *) MP_OBJ_TO_PTR(coro))->coro;
    mp_obj_print_helper(&print, coro, PRINT_REPR);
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

/* core.py's exception handler: the task ended by the exception and nobody awaited it. The app ends, as after a plain handler's; a step that
 * ran too long ends its task alone. */
static mp_obj_t panel_task_failed(mp_obj_t loop, mp_obj_t context)
{
    (void) loop;
    require_loop(s_loop == LOOP_STEPPED && mp_obj_is_dict_or_ordereddict(context));
    mp_obj_t task = mp_obj_dict_get(context, MP_OBJ_NEW_QSTR(MP_QSTR_future)), exception = mp_obj_dict_get(context, MP_OBJ_NEW_QSTR(MP_QSTR_exception));
    s_loop = LOOP_RUNS;
    if (!mp_obj_is_exception_instance(exception)) mp_raise_TypeError(MP_ERROR_TEXT("an exception"));
    mp_obj_t kept[2];
    mp_load_method_maybe(task, MP_QSTR_kept, kept);
    bool alone = kept[0] != MP_OBJ_NULL || mp_obj_is_exact_type(exception, &overrun_type);
    char name[40], error[96], line[20] = "", text[160];   /* the end's words keep its first 119 bytes */
    python_dev_call_begin(false);   /* its text is the script's: writing it has a bound of its own, as a handler's has */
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

static const mp_rom_map_elem_t panel_globals_table[] = {   /* `time`, `select`, `sys` and `_panel` in one */
    { MP_ROM_QSTR(MP_QSTR_ticks_ms), MP_ROM_PTR(&python_ticks_obj) },
    { MP_ROM_QSTR(MP_QSTR_ticks_diff), MP_ROM_PTR(&python_ticks_diff_obj) },
    { MP_ROM_QSTR(MP_QSTR_ticks_add), MP_ROM_PTR(&python_ticks_add_obj) },
    { MP_ROM_QSTR(MP_QSTR_poll), MP_ROM_PTR(&panel_poll_obj) },
    { MP_ROM_QSTR(MP_QSTR_POLLIN), MP_ROM_INT(1) },
    { MP_ROM_QSTR(MP_QSTR_POLLOUT), MP_ROM_INT(4) },
    { MP_ROM_QSTR(MP_QSTR_bounded), MP_ROM_PTR(&panel_bounded_obj) },
    { MP_ROM_QSTR(MP_QSTR_top_level), MP_ROM_PTR(&panel_top_level_obj) },
    { MP_ROM_QSTR(MP_QSTR_task_failed), MP_ROM_PTR(&panel_task_failed_obj) },
};
static MP_DEFINE_CONST_DICT(panel_globals, panel_globals_table);   // namecheck: ok MicroPython's macro
static const mp_obj_module_t panel_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &panel_globals };
