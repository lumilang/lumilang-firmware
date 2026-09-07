/* @req PLG-38
 *
 * PLG-38's task-owned bridge for a capability call with no useful bound -
 * https, websocket. See cap_wasm_async.h for the shape and why it exists.
 *
 * One file, not one per tier: everything here is pthreads plus cap_wasm.h's
 * own public API (cap_wasm_track/untrack/current_app), and both are already
 * identical on the device (ESP-IDF's pthread component, which cap_wasm.c's
 * own worker thread already uses) and on the host build this is compiled
 * into for plugin/test/wasm_conformance.c. Mirroring it the way cap_wasm.c
 * and real_cap_wasm.c mirror each other would just be two copies of the same
 * ownership argument below to keep in sync.
 *
 * The ownership argument
 * -----------------------
 * `work` runs on its own detached task and this file never joins it, so a
 * job struct's lifetime has two independent ends: the task, which touches it
 * until it calls cap_wasm_async_done(), and the app, which can release it at
 * any point in between (a trap, or the module's own close) through
 * release_cb(). Both ends have to agree on who frees it, without a lock held
 * across the free.
 *
 * The rule: whichever of {release_cb(), cap_wasm_async_done()} runs *second*
 * frees the job. Each one takes the lock, reads and updates `state`, and
 * only frees after releasing it - release_cb() sees JOB_RUNNING and knows
 * `done()` has not happened yet, so it marks JOB_ABANDONED and leaves the
 * struct for `done()` to free; `done()` sees JOB_ABANDONED and knows
 * release_cb() already ran (and already released the native resource) and
 * frees the struct itself. Whichever one finds the *other* state (a
 * release_cb() that finds the job already DONE, or a done() that finds
 * nothing abandoned) is first, and does not free anything - it either
 * releases the resource and leaves the struct for later polling
 * (release_cb() finding it not yet abandoned never happens by construction:
 * release_cb() is the only writer of ABANDONED) or just records the result
 * for a poll that has not happened yet.
 */
#include "cap_wasm_async.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    JOB_RUNNING,
    JOB_DONE_OK,
    JOB_DONE_ERR,
    JOB_ABANDONED,
} job_state_t;

struct cap_wasm_async {
    pthread_mutex_t         lock;
    job_state_t             state;
    void                   *resource;
    cap_wasm_release_fn     release;
    cap_wasm_async_work_fn  work;
    void                   *ctx;
    char                    result[CAP_WASM_ASYNC_RESULT_MAX];
};

/* The resource-registry release callback for a job: cap_wasm_track()'s
 * `resource` is the job itself, and this is its `release`. See the header
 * comment above for the ownership argument this implements. */
static void release_cb(void *p)
{
    cap_wasm_async_t *job = p;
    pthread_mutex_lock(&job->lock);
    bool still_running = (job->state == JOB_RUNNING);
    if (still_running) {
        job->state = JOB_ABANDONED;
    }
    void *resource = job->resource;
    cap_wasm_release_fn release = job->release;
    job->resource = NULL;
    job->release = NULL;
    pthread_mutex_unlock(&job->lock);

    if (release && resource) {
        release(resource);
    }
    if (!still_running) {
        /* `work` already called done() and is not touching `job` again -
         * nobody else holds this pointer now. */
        pthread_mutex_destroy(&job->lock);
        free(job);
    }
    /* Still running: `work` owns the struct until its own call to done()
     * reads JOB_ABANDONED back and frees it there. */
}

static void *run(void *arg)
{
    cap_wasm_async_t *job = arg;
    job->work(job, job->ctx);
    return NULL;
}

cap_wasm_async_t *cap_wasm_async_start(cap_wasm_app_t *app,
                                       cap_wasm_async_work_fn work, void *ctx,
                                       void *resource, cap_wasm_release_fn release,
                                       uint32_t stack_bytes)
{
    if (!app || !work) {
        return NULL;
    }
    cap_wasm_async_t *job = calloc(1, sizeof(*job));
    if (!job) {
        return NULL;
    }
    pthread_mutex_init(&job->lock, NULL);
    job->state = JOB_RUNNING;
    job->resource = resource;
    job->release = release;
    job->work = work;
    job->ctx = ctx;

    /* Tracked before the task exists: if this refuses (the app already holds
     * CAP_WASM_MAX_RESOURCES), nothing has been started and the caller still
     * owns `resource`. */
    if (cap_wasm_track(app, job, release_cb) != ESP_OK) {
        pthread_mutex_destroy(&job->lock);
        free(job);
        return NULL;
    }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_bytes);
    pthread_t tid;
    int err = pthread_create(&tid, &attr, run, job);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        cap_wasm_untrack(app, job);
        pthread_mutex_destroy(&job->lock);
        free(job);
        return NULL;
    }
    pthread_detach(tid);
    return job;
}

void cap_wasm_async_done(cap_wasm_async_t *job, bool ok, const char *result)
{
    if (!job) {
        return;
    }
    pthread_mutex_lock(&job->lock);
    bool abandoned = (job->state == JOB_ABANDONED);
    if (!abandoned) {
        job->state = ok ? JOB_DONE_OK : JOB_DONE_ERR;
        snprintf(job->result, sizeof job->result, "%s", result ? result : "");
    }
    pthread_mutex_unlock(&job->lock);
    if (abandoned) {
        /* release_cb() already released the resource and left this struct
         * for us; we are the last one touching it. */
        pthread_mutex_destroy(&job->lock);
        free(job);
    }
}

int32_t cap_wasm_async_poll(const cap_wasm_async_t *job)
{
    if (!job) {
        return -1;
    }
    cap_wasm_async_t *j = (cap_wasm_async_t *) job;
    pthread_mutex_lock(&j->lock);
    job_state_t state = j->state;
    pthread_mutex_unlock(&j->lock);
    return state == JOB_DONE_OK ? 1 : state == JOB_RUNNING ? 0 : -1;
}

int32_t cap_wasm_async_result(const cap_wasm_async_t *job, char *buf, uint32_t cap)
{
    if (!job || !buf || cap == 0) {
        return 0;
    }
    cap_wasm_async_t *j = (cap_wasm_async_t *) job;
    pthread_mutex_lock(&j->lock);
    size_t n = strlen(j->result);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(buf, j->result, n);
    pthread_mutex_unlock(&j->lock);
    buf[n] = '\0';
    return (int32_t) n;
}

void cap_wasm_async_close(cap_wasm_app_t *app, cap_wasm_async_t *job)
{
    if (!job) {
        return;
    }
    cap_wasm_untrack(app, job);
    release_cb(job);
}
