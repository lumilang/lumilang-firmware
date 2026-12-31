/* The session's tasks: python_dev_async.c (asyncio on the worker) and python_dev_http.c (what a task can wait for). MicroPython-facing. @req PLG-191 */
#pragma once

#include "py/obj.h"

mp_obj_t python_tasks_loop(void);          /* asyncio's loop while a task is left to run or waits for a request; MP_OBJ_NULL: none */
mp_obj_t python_task_current(void);        /* the task that runs; RuntimeError outside one */
void python_task_sleeps(mp_obj_t task);    /* it stands in the panel's waits, where its cancel() finds it */
void python_task_wake(mp_obj_t task);

/* python_dev_http.c */
extern const mp_obj_type_t python_wait_type;   /* what fetch(), text() and json() return: to be awaited, or a task of its own */
bool python_waits_any(void);               /* a task waits for a request */
bool python_waits_serve(void);             /* the next request started, answers that stand still given up, tasks woken; whether one was */
void python_wait_remove(mp_obj_t task);    /* that task is cancelled: its request is closed */

/* python_dev_time.c @req PLG-192 */
extern const mp_obj_module_t python_time_module, python_calendar_module;
