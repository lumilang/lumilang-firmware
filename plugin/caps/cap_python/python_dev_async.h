/* The session's tasks: python_dev_async.c (asyncio on the worker) and python_dev_http.c (what a task can wait for). MicroPython-facing. @req PLG-191 */
#pragma once

#include "py/obj.h"

bool python_tasks_run(void);               /* asyncio's loop, while a task is left to run or waits for a request; false: the run is over */
mp_obj_t python_task_current(void);        /* the task that runs; RuntimeError outside one */
void python_task_sleeps(mp_obj_t wait);    /* it waits for this request */
void python_task_gives_up(mp_obj_t task);  /* its wait was closed by hand */

/* python_dev_http.c */
extern const mp_obj_type_t python_wait_type;   /* what fetch(), text() and json() return: to be awaited, or a task of its own */
bool python_waits_any(void);               /* a task waits for a request */
mp_obj_t python_waits_serve(void);         /* the next request started, answers that stand still given up; one whose task can go on, or MP_OBJ_NULL */
void python_wait_remove(mp_obj_t wait);    /* its task is cancelled: its request is closed, unless it was served */

/* python_dev_time.c @req PLG-192 */
extern const mp_obj_module_t python_time_module, python_calendar_module, python_datetime_module;
extern const mp_obj_fun_builtin_fixed_t python_ticks_obj, python_ticks_diff_obj, python_ticks_add_obj;   /* time's, and the loop's */
