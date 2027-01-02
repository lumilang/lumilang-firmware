/* lumilang.http for a session (dev or app): request(method, url, headers=None, body=None, auth=None, timeout_ms=15000) ->
 * Response, run on the session's http task through cap_https_request_stream(_from). Bodies pass through rings (4 KB
 * back, drained by Response.read(n); 2 KB out, filled from body.read(n)), never held whole. A job lives outside the
 * interpreter's heap; whichever of script and task lets go last frees it. Secrets are never logged or put in an
 * event. fetch() is the same request, awaited: they take turns on the one http task. Compiled under CAP_PYTHON_SESSION. @req DEV-49 @req PLG-124 @req PLG-191 */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "py/gc.h"
#include "py/obj.h"
#include "py/runtime.h"
#include "py/smallint.h"

#include "cap_https.h"
#include "cap_secret.h"
#include "python_dev.h"
#include "python_dev_async.h"
#include "python_dev_filter.h"
#include "python_json.h"
#include "python_url.h"
#include "python_lumilang_core.h"

#define HEADER_TEXT_MAX 2048u
#define JOBS_MAX 4u
#define ANSWER_HEADERS_MAX 4096u   /* api.github.com sends 1.4 to 2.6 KB of them */
#define ANSWER_BODY_MAX 16384u     /* text() and json(); a longer body is read with `async for` */

typedef struct {
    /* the request, owned by the job */
    char method[8];
    char url[PYTHON_URL_BYTES];
    char origin[CAP_SECRET_ORIGIN_BYTES];   /* url's `scheme://host[:port]`, as python_url_read() cut it; "" for one no secret can have */
    char text[HEADER_TEXT_MAX];   /* header names and values, NUL-separated */
    cap_https_header_t headers[CAP_HTTPS_REQUEST_HEADERS_MAX];
    size_t header_count;
    uint8_t *body;
    size_t body_length;
    bool streamed;
#if PANEL_DEV_PYTHON   /* an app's body is never streamed: body_take() */
    uint8_t upload[PYTHON_DEV_UPLOAD_RING];
    size_t up_w, up_r;   /* positions, modulo the ring */
    bool up_end;
#endif
    /* the answer */
    uint8_t ring[PYTHON_DEV_HTTP_RING];
    size_t w, r;
    cap_https_reply_t reply;
    char answer_headers[ANSWER_HEADERS_MAX];
    bool headers_known, finished, cancel, cut_short;   /* cut_short: a later request() ended the transfer */
    esp_err_t result;
    char why[96];
    int refs;   /* the script's Response and the task */
    uint32_t touched_ms;   /* the script's: it was started, answered or read */
    struct answer *answer;   /* the Answer that holds it; NULL for a Response */
} job_t;

static job_t *s_jobs[JOBS_MAX];   /* the session's, for the end: each still held by its Response */

static void job_release(job_t *job)
{
    python_dev_lock();
    bool last = --job->refs == 0;
    python_dev_unlock();
    if (last) {
        python_dev_free(job->body);
        memset(job->text, 0, sizeof job->text);   /* the credentials */
        python_dev_free(job);
    }
}

/* ------------------------------------------------------------------------------------- the http task -- */

static bool on_piece(const void *data, size_t length, void *context)
{
    job_t *job = context;
    const uint8_t *bytes = data;
    while (length) {
        python_dev_lock();
        job->headers_known = true;
        bool cancel = job->cancel;
        size_t room = PYTHON_DEV_HTTP_RING - (job->w - job->r), take = room < length ? room : length;
        for (size_t index = 0; index < take && !cancel; index++) job->ring[(job->w + index) % PYTHON_DEV_HTTP_RING] = bytes[index];
        if (!cancel) job->w += take;
        job->cut_short |= cancel;
        python_dev_unlock();
        if (cancel) return false;
        bytes += take;
        length -= take;
        if (length) python_dev_sleep_ms(2);   /* the script has not read yet: the far end waits with it */
    }
    return true;
}

#if PANEL_DEV_PYTHON
static long on_body(void *buffer, size_t room, void *context)
{
    job_t *job = context;
    for (;;) {
        python_dev_lock();
        size_t have = job->up_w - job->up_r;
        bool end = job->up_end, cancel = job->cancel;
        size_t take = have < room ? have : room;
        for (size_t index = 0; index < take; index++) ((uint8_t *) buffer)[index] = job->upload[(job->up_r + index) % PYTHON_DEV_UPLOAD_RING];
        job->up_r += take;
        python_dev_unlock();
        if (cancel) return -1;
        if (take || end) return (long) take;
        python_dev_sleep_ms(2);
    }
}
#endif

static void job_body(void *context)
{
    job_t *job = context;
    cap_https_request_t request = {
        .method = job->method, .url = job->url,
        .headers = job->header_count ? job->headers : NULL, .header_count = job->header_count,
        .body = job->body_length ? job->body : NULL, .body_length = job->body_length,
        .answer_headers = job->answer_headers, .answer_room = sizeof job->answer_headers,
    };
#if PANEL_DEV_PYTHON
    esp_err_t result = job->streamed ? cap_https_request_stream_from(&request, on_body, job, &job->reply, on_piece, job)
                                     : cap_https_request_stream(&request, &job->reply, on_piece, job);
#else
    esp_err_t result = cap_https_request_stream(&request, &job->reply, on_piece, job);   /* body_take refused a stream */
#endif
    python_dev_lock();
    /* cap_https says ESP_OK when the sink stops it: a body cut by a later request() must not read as whole */
    job->result = job->cut_short ? ESP_FAIL : result;
    if (job->cut_short)
        snprintf(job->why, sizeof job->why, "cut short by a later request() after %u bytes", (unsigned) job->w);
    else
        snprintf(job->why, sizeof job->why, "%s", result == ESP_OK ? "" : cap_https_why());
    job->finished = job->headers_known = true;
    python_dev_unlock();
    job_release(job);
}

/* ------------------------------------------------------------------------------------- Response -- */

typedef struct {
    mp_obj_base_t base;
    job_t *job;
} response_t;

static void job_cancel(job_t *job)
{
    python_dev_lock();
    job->cancel = true;
    python_dev_unlock();
}

static void response_close_job(response_t *self)
{
    if (!self->job) return;
    job_cancel(self->job);
    for (size_t slot = 0; slot < JOBS_MAX; slot++)
        if (s_jobs[slot] == self->job) s_jobs[slot] = NULL;
    job_release(self->job);
    self->job = NULL;
}

static bool readable(void *context)
{
    job_t *job = context;
    python_dev_lock();
    bool ready = job->w != job->r || job->finished;
    python_dev_unlock();
    return ready;
}

typedef enum { BODY_PIECE, BODY_WAIT, BODY_END, BODY_BROKE } body_t;

/* What the ring holds, `room` bytes at most, into `out`; with nothing in it, whether more can come. */
static body_t body_take_piece(job_t *job, uint8_t *out, size_t room, size_t *took)
{
    python_dev_lock();
    size_t have = job->w - job->r, take = have < room ? have : room;
    for (size_t index = 0; index < take; index++) out[index] = job->ring[(job->r + index) % PYTHON_DEV_HTTP_RING];
    job->r += take;
    body_t state = take ? BODY_PIECE : !job->finished ? BODY_WAIT : job->result == ESP_OK ? BODY_END : BODY_BROKE;
    python_dev_unlock();
    job->touched_ms = python_dev_now_ms();
    *took = take;
    return state;
}

/* Why a transfer seen finished broke; its words no longer change then. */
static mp_obj_t job_error(const job_t *job)
{
    return mp_obj_new_exception_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("http: %s"), job->why);
}

/* Response.read(n=1024): at most 1 KB, b"" at the end; OSError when the transfer broke. */
static mp_obj_t response_read(size_t count, const mp_obj_t *arguments)
{
    response_t *self = MP_OBJ_TO_PTR(arguments[0]);
    mp_int_t wanted = count > 1 ? mp_obj_get_int(arguments[1]) : (mp_int_t) PYTHON_DEV_READ_MAX;
    if (!self->job || wanted <= 0) return mp_obj_new_bytes((const uint8_t *) "", 0);
    if (wanted > (mp_int_t) PYTHON_DEV_READ_MAX) wanted = PYTHON_DEV_READ_MAX;
    job_t *job = self->job;
    python_dev_waited(python_dev_wait(readable, job, PYTHON_DEV_CALL_MS), "Response.read()");
    uint8_t bytes[PYTHON_DEV_READ_MAX];
    size_t take = 0;
    if (body_take_piece(job, bytes, (size_t) wanted, &take) == BODY_BROKE) nlr_raise(job_error(job));
    return mp_obj_new_bytes(bytes, take);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(response_read_obj, 1, 2, response_read);

static mp_obj_t response_close(mp_obj_t self) {
    response_close_job(MP_OBJ_TO_PTR(self));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(response_close_obj, response_close);

/* That header's value in `line`, one a line, as a str, None when it is not there. Any case of the name. @req PLG-187 */
static mp_obj_t header_of(const char *line, const char *name, size_t length)
{
    for (const char *end; (end = strchr(line, '\n')); line = end + 1) {   /* a trailer being written has no end yet: not read */
        size_t bytes = (size_t) (end - line);
        if (bytes >= length + 2 && !strncasecmp(line, name, length) && line[length] == ':')
            return python_device_text(line + length + 2, bytes - length - 2, false);
    }
    return mp_const_none;
}

/* Response.header(name). */
static mp_obj_t response_header(mp_obj_t self_in, mp_obj_t name_in)
{
    response_t *self = MP_OBJ_TO_PTR(self_in);
    size_t length;
    const char *name = mp_obj_str_get_data(name_in, &length);
    return header_of(self->job ? self->job->answer_headers : "", name, length);
}
static MP_DEFINE_CONST_FUN_OBJ_2(response_header_obj, response_header);

/* -1 when the server named none; a length past a small int (1 GB) is said as -1 too, not raised. */
static mp_obj_t answer_length(const job_t *job)
{
    long long length = job->reply.length;
    return MP_OBJ_NEW_SMALL_INT(MP_SMALL_INT_FITS(length) ? (mp_int_t) length : -1);
}

static void response_attr(mp_obj_t self_in, qstr attribute, mp_obj_t *destination)
{
    response_t *self = MP_OBJ_TO_PTR(self_in);
    if (destination[0] != MP_OBJ_NULL) return;   /* read only */
    if (attribute == MP_QSTR_read) {
        destination[0] = MP_OBJ_FROM_PTR(&response_read_obj);
        destination[1] = self_in;
    } else if (attribute == MP_QSTR_close || attribute == MP_QSTR___del__) {
        destination[0] = MP_OBJ_FROM_PTR(&response_close_obj);
        destination[1] = self_in;
    } else if (attribute == MP_QSTR_header) {
        destination[0] = MP_OBJ_FROM_PTR(&response_header_obj);
        destination[1] = self_in;
    } else if (self->job && attribute == MP_QSTR_status) {
        destination[0] = mp_obj_new_int(self->job->reply.status);
    } else if (self->job && attribute == MP_QSTR_length) {
        destination[0] = answer_length(self->job);
    } else if (self->job && attribute == MP_QSTR_content_type) {
        destination[0] = python_device_text(self->job->reply.content_type, strlen(self->job->reply.content_type), false);
    }
}

static MP_DEFINE_CONST_OBJ_TYPE(response_type, MP_QSTR_Response, MP_TYPE_FLAG_NONE, attr, response_attr);

/* ------------------------------------------------------------------------------------- secret() -- @req SEC-67 */

/* A stored secret by its name. The script holds this, never the characters: only request() reads them, into its job. */
typedef struct {
    mp_obj_base_t base;
    mp_obj_t name;
} secret_t;

static void secret_print(const mp_print_t *print, mp_obj_t self, mp_print_kind_t kind)
{
    (void) kind;
    mp_printf(print, "<secret %s>", mp_obj_str_get_str(((secret_t *) MP_OBJ_TO_PTR(self))->name));
}
static MP_DEFINE_CONST_OBJ_TYPE(secret_type, MP_QSTR_Secret, MP_TYPE_FLAG_NONE, print, secret_print);

/* The app's secret `name` for a request to `origin` into `out` (NULL: only whether there is one); raises what is wrong, naming no value. */
static void secret_read(mp_obj_t name, const char *origin, char *out, size_t room)
{
    const char *text = mp_obj_str_get_str(name);
    esp_err_t result = ESP_ERR_TIMEOUT;
    python_dev_waited(python_dev_secret(text, origin, out, room, &result), "lumilang.secret()");
    if (result == ESP_OK) return;
    bool elsewhere = result == ESP_ERR_NOT_ALLOWED;
    mp_raise_msg_varg(elsewhere ? &mp_type_ValueError : &mp_type_OSError,
                      elsewhere ? MP_ERROR_TEXT("secret: '%s' is stored for another address")
                      : result == ESP_ERR_NOT_SUPPORTED ? MP_ERROR_TEXT("secret: '%s' needs an app; a dev run names it with app=<id>")
                      : MP_ERROR_TEXT("secret: this app has no '%s'; a person stores it at the panel"), text);
}

/* lumilang.secret(name): what request() takes in place of a token, a password or a header's value. */
static mp_obj_t dev_secret(mp_obj_t name)
{
    secret_read(name, NULL, NULL, 0);
    secret_t *secret = mp_obj_malloc(secret_t, &secret_type);
    secret->name = name;
    return MP_OBJ_FROM_PTR(secret);
}
MP_DEFINE_CONST_FUN_OBJ_1(python_dev_secret_obj, dev_secret);

/* The text of a credential or a header's value: a str's own, or a secret's, read for where the job goes, into `held`. */
static const char *credential_text(const job_t *job, mp_obj_t value, char held[CAP_SECRET_VALUE_BYTES], size_t *length)
{
    if (!mp_obj_is_type(value, &secret_type)) return mp_obj_str_get_data(value, length);
    secret_read(((secret_t *) MP_OBJ_TO_PTR(value))->name, job->origin, held, CAP_SECRET_VALUE_BYTES);
    *length = strlen(held);
    return held;
}

/* ------------------------------------------------------------------------------------- request() -- */

static const char *text_of(job_t *job, size_t *used, const char *text, size_t length)
{
    if (*used + length + 1 > HEADER_TEXT_MAX) mp_raise_ValueError(MP_ERROR_TEXT("http: headers over 2048 bytes"));
    char *at = job->text + *used;
    memcpy(at, text, length);
    at[length] = '\0';
    *used += length + 1;
    return at;
}

static bool header_named(job_t *job, const char *name)
{
    for (size_t row = 0; row < job->header_count; row++)
        if (!strcasecmp(job->headers[row].name, name)) return true;
    return false;
}

static void header_add(job_t *job, size_t *used, const char *name, size_t name_length, const char *value, size_t value_length)
{
    static const char *const OWNED[] = {"Host", "Content-Length", "Transfer-Encoding", "Connection"};
    for (size_t owned = 0; owned < sizeof OWNED / sizeof OWNED[0]; owned++)
        if (name_length == strlen(OWNED[owned]) && !strncasecmp(name, OWNED[owned], name_length)) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("http: %s is cap_https's"), OWNED[owned]);
    if (job->header_count == CAP_HTTPS_REQUEST_HEADERS_MAX)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("http: %d headers is the bound, Authorization included"), (int) CAP_HTTPS_REQUEST_HEADERS_MAX);
    cap_https_header_t *header = &job->headers[job->header_count++];
    header->name = text_of(job, used, name, name_length);
    header->value = text_of(job, used, value, value_length);
}

/* "Basic " + base64(user:password) into `out`. */
static size_t basic_of(const char *user, size_t user_length, const char *password, size_t password_length, char *out, size_t room)
{
    uint8_t joined[300];
    if (user_length + password_length + 1 > sizeof joined) mp_raise_ValueError(MP_ERROR_TEXT("http: basic credentials over 300 bytes"));
    memcpy(joined, user, user_length);
    joined[user_length] = ':';
    memcpy(joined + user_length + 1, password, password_length);
    memcpy(out, "Basic ", 6);
    size_t chars = python_dev_base64_encode(joined, user_length + 1 + password_length, out + 6, room - 6);
    memset(joined, 0, sizeof joined);
    return chars + 6;
}

/* The URL's userinfo as Basic credentials. */
static void userinfo_take(job_t *job, size_t *used, const char *user, size_t length)
{
    const char *colon = memchr(user, ':', length), *end = user + length;
    char value[420];
    size_t chars = basic_of(user, (size_t) ((colon ? colon : end) - user), colon ? colon + 1 : end,
                            colon ? (size_t) (end - colon - 1) : 0, value, sizeof value);
    header_add(job, used, "Authorization", 13, value, chars);
    memset(value, 0, sizeof value);
}

/* The task's share is counted before it can run and given back if it was not started, so a wait that ends first
 * (a stop, the bound) leaves the script's share the only one. */
static bool spawned(void *context)
{
    job_t *job = context;
    job->refs = 2;
    if (python_dev_spawn(job_body, job)) return true;
    job->refs = 1;
    return false;
}

#if PANEL_DEV_PYTHON
static bool upload_room(void *context)
{
    job_t *job = context;
    python_dev_lock();
    bool room = job->up_w - job->up_r < PYTHON_DEV_UPLOAD_RING || job->finished;
    python_dev_unlock();
    return room;
}
#endif

static bool headers_known(void *context)
{
    job_t *job = context;
    python_dev_lock();
    bool known = job->headers_known;
    python_dev_unlock();
    return known;
}

static size_t free_slot(void)
{
    size_t slot = 0;
    while (slot < JOBS_MAX && s_jobs[slot]) slot++;
    return slot;
}

/* A new job for `holder` in a free slot, its script's share the holder's from here: close(), its collection or the session's
 * end frees it. */
static void job_give(response_t *holder)
{
    holder->job = NULL;   /* the finaliser reads it if no job follows */
    job_t *job = python_dev_alloc(sizeof *job);
    if (!job) mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("http: no PSRAM for a request"));
    memset(job, 0, sizeof *job);
    job->refs = 1;
    job->touched_ms = python_dev_now_ms();
    holder->job = job;
    size_t slot = free_slot();
    if (slot == JOBS_MAX) {
        response_close_job(holder);
        mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("http: 4 responses open is the bound; close() one"));
    }
    s_jobs[slot] = job;
}

/* A new job, held by a new Response; a transfer still running is ended first (one at a time), and its Response raises once
 * what it received is read. Slots all held: a collection closes the Responses the script dropped. */
static response_t *job_open(void)
{
    if (free_slot() == JOBS_MAX) gc_collect();
    for (size_t slot = 0; slot < JOBS_MAX; slot++)
        if (s_jobs[slot]) job_cancel(s_jobs[slot]);
    response_t *response = mp_obj_malloc_with_finaliser(response_t, &response_type);   /* first: its MemoryError leaks no job */
    job_give(response);
    return response;
}

static void headers_take(job_t *job, size_t *used, mp_obj_t headers)
{
    char held[CAP_SECRET_VALUE_BYTES];
    if (headers == mp_const_none) return;
    if (!mp_obj_is_dict_or_ordereddict(headers)) mp_raise_TypeError(MP_ERROR_TEXT("http: headers is a dict"));
    mp_map_t *map = mp_obj_dict_get_map(headers);
    for (size_t entry = 0; entry < map->alloc; entry++) {
        if (!mp_map_slot_is_filled(map, entry)) continue;
        size_t name_length = 0, text_length = 0;
        const char *name = mp_obj_str_get_data(map->table[entry].key, &name_length);
        const char *text = credential_text(job, map->table[entry].value, held, &text_length);
        header_add(job, used, name, name_length, text, text_length);
        memset(held, 0, sizeof held);
    }
}

/* auth=('bearer', token) or ('basic', user, password), either's last part a str or a lumilang.secret(), as an Authorization header; an explicit header wins. Whether
 * the request is authorized now. */
static bool auth_take(job_t *job, size_t *used, mp_obj_t auth)
{
    if (header_named(job, "Authorization")) return true;
    if (auth == mp_const_none) return false;
    size_t parts = 0;
    mp_obj_t *part = NULL;
    mp_obj_get_array(auth, &parts, &part);
    size_t kind_length = 0;
    const char *kind = parts ? mp_obj_str_get_data(part[0], &kind_length) : "";
    char header[420], held[CAP_SECRET_VALUE_BYTES];
    size_t chars = 0;
    if (parts == 2 && kind_length == 6 && !strncmp(kind, "bearer", 6)) {
        size_t token_length = 0;
        const char *token = credential_text(job, part[1], held, &token_length);
        if (token_length + 8 > sizeof header) mp_raise_ValueError(MP_ERROR_TEXT("http: a bearer token over 400 bytes"));
        chars = (size_t) snprintf(header, sizeof header, "Bearer %.*s", (int) token_length, token);
    } else if (parts == 3 && kind_length == 5 && !strncmp(kind, "basic", 5)) {
        size_t user_length = 0, password_length = 0;
        const char *user = mp_obj_str_get_data(part[1], &user_length);
        const char *password = credential_text(job, part[2], held, &password_length);
        chars = basic_of(user, user_length, password, password_length, header, sizeof header);
    } else {
        mp_raise_ValueError(MP_ERROR_TEXT("http: auth is ('bearer', token) or ('basic', user, password)"));
    }
    header_add(job, used, "Authorization", 13, header, chars);
    memset(header, 0, sizeof header);
    memset(held, 0, sizeof held);
    return true;
}

/* A str or bytes body is copied whole; anything else is streamed from its read(), bound into `reader` (NULL: a fetch(), which streams none). */
static void body_take(job_t *job, mp_obj_t body, mp_obj_t *reader)
{
    if (body == mp_const_none) return;
    if (!mp_obj_is_str(body) && !mp_obj_is_type(body, &mp_type_bytes)) {
#if !PANEL_DEV_PYTHON
        mp_raise_TypeError(MP_ERROR_TEXT("http: an app's body is str or bytes; a streamed body is a dev session's"));
#endif
        if (!reader) mp_raise_TypeError(MP_ERROR_TEXT("http: a fetch()'s body is str or bytes"));
        mp_load_method(body, MP_QSTR_read, reader);   /* AttributeError when it has none */
        job->streamed = true;
        return;
    }
    mp_buffer_info_t buffer;
    mp_get_buffer_raise(body, &buffer, MP_BUFFER_READ);
    job->body = python_dev_alloc(buffer.len ? buffer.len : 1);
    if (!job->body) mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("http: no PSRAM for the body"));
    memcpy(job->body, buffer.buf, buffer.len);
    job->body_length = buffer.len;
}

#if PANEL_DEV_PYTHON
/* One piece of a streamed body into the upload ring, as room frees; stops when the transfer is already over. */
static void upload_piece(job_t *job, const uint8_t *bytes, size_t length)
{
    while (length) {
        python_dev_waited(python_dev_wait(upload_room, job, PYTHON_DEV_CALL_MS), "http.request() sending its body");
        python_dev_lock();
        bool gone = job->finished;
        size_t room = PYTHON_DEV_UPLOAD_RING - (job->up_w - job->up_r), take = room < length ? room : length;
        for (size_t index = 0; index < take && !gone; index++) job->upload[(job->up_w + index) % PYTHON_DEV_UPLOAD_RING] = bytes[index];
        job->up_w += take;
        python_dev_unlock();
        if (gone) return;
        bytes += take;
        length -= take;
    }
}

/* A streamed body: the script reads its source here, the task sends it. */
static void upload_stream(job_t *job, const mp_obj_t reader[2])
{
    while (job->streamed) {
        mp_obj_t call[3] = {reader[0], reader[1], MP_OBJ_NEW_SMALL_INT(PYTHON_DEV_READ_MAX)};
        mp_obj_t piece = mp_call_method_n_kw(1, 0, call);
        mp_buffer_info_t buffer;
        mp_get_buffer_raise(piece, &buffer, MP_BUFFER_READ);
        if (!buffer.len) {
            python_dev_lock();
            job->up_end = true;
            python_dev_unlock();
            return;
        }
        upload_piece(job, buffer.buf, buffer.len);
        if (job->finished) return;
    }
}
#endif

/* The transfer ended before a status. */
static bool no_status(const job_t *job)
{
    python_dev_lock();
    bool failed = job->finished && job->result != ESP_OK && job->reply.status == 0;
    python_dev_unlock();
    return failed;
}

/* Waits for the answer's headers: OSError past timeout_ms (up to the per-call bound) or when the transfer failed
 * before a status. */
static void answer_wait(job_t *job, mp_int_t timeout)
{
    uint32_t bound = timeout <= 0 ? 1u : (uint32_t) timeout;
    if (bound > PYTHON_DEV_CALL_MS && python_app_holds()) bound = PYTHON_DEV_CALL_MS;   /* an app's ends in OSError */
    dev_wait_t known = python_dev_wait(headers_known, job, bound);
    if (known == DEV_BUDGET && bound <= PYTHON_DEV_CALL_MS)
        mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("http: no answer within timeout_ms=%d"), (int) timeout);
    python_dev_waited(known, "http.request() waiting for the answer's headers");
    if (no_status(job)) nlr_raise(job_error(job));
    job->touched_ms = python_dev_now_ms();
}

enum { METHOD, URL, HEADERS, BODY, AUTH, TIMEOUT, ARGUMENTS };

/* The request into its job; ValueError for what no request can be. `reader` as body_take()'s. */
static void request_fill(job_t *job, const mp_arg_val_t *value, mp_obj_t *reader)
{
    size_t method_length = 0, url_length = 0, used = 0;
    const char *method = mp_obj_str_get_data(value[METHOD].u_obj, &method_length);
    if (method_length >= sizeof job->method) mp_raise_ValueError(MP_ERROR_TEXT("http: GET, POST, PUT, DELETE or HEAD"));
    memcpy(job->method, method, method_length);
    const char *url = mp_obj_str_get_data(value[URL].u_obj, &url_length);
    const char *user;
    int user_length = python_url_read(url, url_length, job->url, job->origin, sizeof job->origin, &user);   /* first: a secret is read for where the job goes */
    if (user_length < 0) mp_raise_ValueError(MP_ERROR_TEXT("http: an http:// or https:// URL under 1024 bytes, no space or control"));
    headers_take(job, &used, value[HEADERS].u_obj);
    if (!auth_take(job, &used, value[AUTH].u_obj) && user_length) userinfo_take(job, &used, user, (size_t) user_length);
    body_take(job, value[BODY].u_obj, reader);
}

/* The request filled in, the transfer started and its body sent, the answer's headers waited for; raises on any
 * refusal or failure, the caller closing the Response. */
static void request_send(job_t *job, const mp_arg_val_t *value)
{
    mp_obj_t reader[2] = {MP_OBJ_NULL, MP_OBJ_NULL};
    request_fill(job, value, reader);
    python_dev_waited(python_dev_wait(spawned, job, PYTHON_DEV_CALL_MS), "http.request() waiting for the last transfer to close");
#if PANEL_DEV_PYTHON
    upload_stream(job, reader);
#endif
    answer_wait(job, value[TIMEOUT].u_int);
}

/* request()'s and fetch()'s. */
static void arguments_read(size_t count, const mp_obj_t *arguments, mp_map_t *keywords, mp_arg_val_t value[ARGUMENTS])
{
    static const mp_arg_t allowed[ARGUMENTS] = {
        { MP_QSTR_method, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_url, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_headers, MP_ARG_OBJ, {.u_obj = mp_const_none} },
        { MP_QSTR_body, MP_ARG_OBJ, {.u_obj = mp_const_none} },
        { MP_QSTR_auth, MP_ARG_OBJ, {.u_obj = mp_const_none} },
        { MP_QSTR_timeout_ms, MP_ARG_INT, {.u_int = PYTHON_DEV_CALL_MS} },
    };
    mp_arg_parse_all(count, arguments, keywords, ARGUMENTS, allowed, value);
}

static mp_obj_t http_request(size_t count, const mp_obj_t *arguments, mp_map_t *keywords)
{
    mp_arg_val_t value[ARGUMENTS];
    arguments_read(count, arguments, keywords, value);
    response_t *response = job_open();
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        request_send(response->job, value);
        nlr_pop();
        return MP_OBJ_FROM_PTR(response);
    }
    response_close_job(response);   /* a raise before the Response reaches the script: its slot and job go back */
    nlr_jump(nlr.ret_val);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(http_request_obj, 2, http_request);

/* ------------------------------------------------------------------------------------- fetch() -- @req PLG-191 */

/* What `await fetch()` gives. Its status, length and headers outlast close(), which reading to the end does by itself. */
typedef struct answer {
    response_t transfer;   /* first: a Response's own functions close it */
    int status;
    mp_obj_t length;
    char *headers;         /* the job's text once that is gone; NULL before, and when the heap had no room for it */
    struct wait *reader;   /* that reads its body now: one at a time */
    bool stood_still;      /* given up: a later read says so */
} answer_t;

/* What a task awaits: a request's turn and answer, or its body whole or by the piece. While its task sleeps it stands in the list. */
typedef enum { WAIT_ANSWER, WAIT_TEXT, WAIT_JSON, WAIT_PIECE, WAIT_RESULT, WAIT_READY, WAIT_OVER } wait_kind_t;
static const char *const WAIT_NAMES[] = {"fetch", "text", "json", "chunk", "each", "with", "fetch"};

/* What each(filter) loops over: the piece of the body that is being read, and the filter it goes through. @req PLG-193 */
typedef struct {
    mp_obj_base_t base;
    answer_t *answer;
    python_filter_t *filter;
    size_t length, at;
    bool ended;               /* the last result was given out */
    uint8_t piece[PYTHON_DEV_READ_MAX];
} each_t;

typedef struct wait {
    mp_obj_base_t base;
    uint8_t kind;
    bool listed;              /* its task sleeps */
    bool entered;             /* of `async with fetch()`, which closes its answer */
    uint32_t collected_ms;    /* when a collection was last tried for its turn; 0: never */
    struct wait *next;
    mp_obj_t task;            /* that awaits it; MP_OBJ_NULL before */
    mp_arg_val_t *request;    /* a WAIT_ANSWER's arguments */
    answer_t *answer;         /* NULL until the request's turn */
    each_t *each;             /* a WAIT_RESULT's */
    mp_obj_t refused;         /* raised by the request's start, for its task */
    mp_obj_t value;           /* a WAIT_READY's, and the answer of one `entered` */
    vstr_t body;
} wait_t;

MP_REGISTER_ROOT_POINTER(void *lumilang_waits);   /* wait_t, the oldest first */
#define WAITS ((wait_t *) MP_STATE_VM(lumilang_waits))

bool python_waits_any(void) { return WAITS != NULL; }

static MP_NORETURN void wait_twice(void)
{
    mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("http: await each fetch(), text() and json() once"));
}

static void wait_enlist(wait_t *wait)
{
    python_task_sleeps(MP_OBJ_FROM_PTR(wait));
    if (wait->listed || wait->kind == WAIT_OVER) wait_twice();   /* awaited or closed by the script's own queue, in that call */
    wait->next = NULL;
    wait->listed = true;
    if (wait->answer && wait->answer->transfer.job) wait->answer->transfer.job->touched_ms = python_dev_now_ms();
    wait_t *last = WAITS;
    while (last && last->next) last = last->next;
    if (last) last->next = wait;
    else MP_STATE_VM(lumilang_waits) = wait;
}

static void wait_delist(wait_t *wait)
{
    wait_t *before = WAITS == wait ? NULL : WAITS;
    while (before && before->next != wait) before = before->next;
    if (before) before->next = wait->next;
    else MP_STATE_VM(lumilang_waits) = wait->next;
    wait->next = NULL;
    wait->listed = false;
}

/* The transfer given back, the answer's words kept if they fit: the loop gives answers up too, where no task could take a MemoryError. */
static void answer_close(answer_t *answer)
{
    job_t *job = answer->transfer.job;
    if (!job) return;
    size_t length = strlen(job->answer_headers);
    answer->headers = m_new_maybe(char, length + 1);
    if (answer->headers) {
        memcpy(answer->headers, job->answer_headers, length);
        answer->headers[length] = '\0';   /* its own: a trailer may be on its way into the job's */
    }
    response_close_job(&answer->transfer);
}

/* It names its answer no more: the loop may hold the wait for long after, and a dropped answer is closed by the collector. */
static void wait_done(wait_t *wait)
{
    wait->kind = WAIT_OVER;
    if (wait->answer && wait->answer->reader == wait) wait->answer->reader = NULL;
    wait->answer = NULL;
    wait->each = NULL;
}

/* Nobody waits for it any more: a request still in its turn is not sent, its transfer is closed. An answer that it never began to read stays. */
static void wait_end(wait_t *wait)
{
    answer_t *answer = wait->answer;
    bool own = answer && (wait->kind == WAIT_ANSWER || answer->reader == wait);
    if (wait->listed) wait_delist(wait);
    wait_done(wait);
    if (own) answer_close(answer);
}

void python_wait_remove(mp_obj_t self)
{
    wait_t *wait = MP_OBJ_TO_PTR(self);
    if (wait->listed) wait_end(wait);
}

#define IDLE_MS 100u   /* an answer nobody touched for so long may be one the script dropped */

/* A transfer that has held the wire for the call bound with nobody reading, or a finished one that holds the last slot. */
static bool stands_still(job_t *job, uint32_t bound, bool wanted)
{
    if (python_dev_now_ms() - job->touched_ms < bound) return false;
    python_dev_lock();
    bool running = !job->finished;
    python_dev_unlock();
    return running || wanted;
}

/* What stands still is given up, so that no forgotten answer holds the next request. True: an answer stands that no task waits for. */
static bool give_up_still(const wait_t *next)
{
    bool full = free_slot() == JOBS_MAX, idle = false;
    for (size_t slot = 0; slot < JOBS_MAX; slot++) {
        job_t *job = s_jobs[slot];
        if (!job || (!job->answer && !next)) continue;
        uint32_t bound = PYTHON_DEV_CALL_MS;
        bool awaited = false;
        for (wait_t *wait = WAITS; wait; wait = wait->next) {
            if (!wait->answer || wait->answer->transfer.job != job) continue;
            awaited = true;
            if (wait->kind == WAIT_ANSWER) bound = (uint32_t) wait->request[TIMEOUT].u_int;
        }
        idle |= !awaited && python_dev_now_ms() - job->touched_ms >= IDLE_MS;
        if (!stands_still(job, bound, full && next)) continue;
        if (!job->answer) {
            job_cancel(job);   /* a Response of the blocking request(), which says "cut short" */
            continue;
        }
        job->answer->stood_still = true;
        answer_close(job->answer);
    }
    return idle;
}

/* Closes the answers the script dropped, which only a collection finds: once a second while `next` cannot start. */
static void collect_dropped(wait_t *next)
{
    uint32_t now = python_dev_now_ms();
    if (next->collected_ms && now - next->collected_ms < 1000u) return;
    next->collected_ms = now | 1u;
    gc_collect();
}

static const mp_obj_type_t answer_type;

/* The oldest request that waits for its turn started; what that raises is kept for its task. */
static void wait_start(wait_t *wait)
{
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        answer_t *answer = mp_obj_malloc_with_finaliser(answer_t, &answer_type);
        answer->transfer.job = NULL;
        answer->headers = NULL;
        answer->reader = NULL;
        answer->stood_still = false;
        wait->answer = answer;
        job_give(&answer->transfer);
        job_t *job = answer->transfer.job;
        job->answer = answer;
        request_fill(job, wait->request, NULL);
        spawned(job);   /* never refused: the caller saw the http task free, and only this task takes it */
        job->touched_ms = python_dev_now_ms();   /* after the secret was read: timeout_ms counts from here */
        nlr_pop();
        return;
    }
    wait->refused = MP_OBJ_FROM_PTR(nlr.ret_val);
    if (wait->answer) response_close_job(&wait->answer->transfer);
}

static bool wait_ready(const wait_t *wait)
{
    if (wait->refused != MP_OBJ_NULL) return true;
    if (!wait->answer) return false;
    job_t *job = wait->answer->transfer.job;
    return !job || (wait->kind == WAIT_ANSWER ? headers_known(job) : readable(job) || (wait->each && wait->each->at < wait->each->length));
}

/* @cost O(waiting tasks) per pass */
mp_obj_t python_waits_serve(void)
{
    wait_t *next = WAITS;
    while (next && (next->answer || next->refused != MP_OBJ_NULL)) next = next->next;
    bool idle = give_up_still(next);
    if (next && idle && (python_dev_transferring() || free_slot() == JOBS_MAX)) collect_dropped(next);
    if (next && !python_dev_transferring() && free_slot() < JOBS_MAX) wait_start(next);
    for (wait_t *wait = WAITS; wait; wait = wait->next) {
        if (!wait_ready(wait)) continue;
        wait_delist(wait);
        return MP_OBJ_FROM_PTR(wait);
    }
    return MP_OBJ_NULL;
}

static MP_NORETURN void wait_fail(wait_t *wait, mp_obj_t exception)
{
    wait_end(wait);
    nlr_raise(exception);
}

static MP_NORETURN void wait_broke(wait_t *wait, const char *why)
{
    wait_fail(wait, mp_obj_new_exception_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("http: %s"), why));
}

static MP_NORETURN void body_too_long(wait_t *wait)
{
    wait_fail(wait, mp_obj_new_exception_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("http: a body over %d bytes: read it with 'async for one in r.each(filter)'"), (int) ANSWER_BODY_MAX));
}

/* The answer's body so far into `wait`; true once it is whole. */
static bool body_gather(wait_t *wait)
{
    if (MP_OBJ_SMALL_INT_VALUE(wait->answer->length) > (mp_int_t) ANSWER_BODY_MAX) body_too_long(wait);
    uint8_t bytes[PYTHON_DEV_READ_MAX];
    for (;;) {
        size_t took = 0;
        body_t state = body_take_piece(wait->answer->transfer.job, bytes, sizeof bytes, &took);
        if (state == BODY_WAIT || state == BODY_END) return state == BODY_END;
        if (state == BODY_BROKE) wait_fail(wait, job_error(wait->answer->transfer.job));
        if (wait->body.len + took > ANSWER_BODY_MAX) body_too_long(wait);
        vstr_add_strn(&wait->body, (const char *) bytes, took);
    }
}

/* The body's next piece; StopAsyncIteration after the last. */
static mp_obj_t body_piece(wait_t *wait)
{
    uint8_t bytes[PYTHON_DEV_READ_MAX];
    size_t took = 0;
    body_t state = body_take_piece(wait->answer->transfer.job, bytes, sizeof bytes, &took);
    if (state == BODY_BROKE) wait_fail(wait, job_error(wait->answer->transfer.job));
    if (state == BODY_END) wait_fail(wait, mp_obj_new_exception(&mp_type_StopAsyncIteration));
    return state == BODY_PIECE ? mp_obj_new_bytes(bytes, took) : MP_OBJ_NULL;
}

/* The body's next piece for each(), unless the last one is not through yet. */
static body_t each_piece(each_t *each)
{
    if (each->at < each->length) return BODY_PIECE;
    each->at = 0;
    return body_take_piece(each->answer->transfer.job, each->piece, sizeof each->piece, &each->length);
}

/* The filter's next result. A piece without one ends the turn, so that a long body lets taps in; the body's end ends the loop. */
static mp_obj_t each_result(wait_t *wait)
{
    each_t *each = wait->each;
    const body_t state = each_piece(each);
    if (state == BODY_BROKE) wait_fail(wait, job_error(each->answer->transfer.job));
    nlr_buf_t jump;
    if (nlr_push(&jump)) wait_fail(wait, MP_OBJ_FROM_PTR(jump.ret_val));
    mp_obj_t result = MP_OBJ_NULL;
    if (state == BODY_PIECE) {
        size_t used = 0;
        result = python_filter_feed(each->filter, (const char *) each->piece + each->at, each->length - each->at, &used);
        each->at += used;
    } else if (state == BODY_END) {
        result = each->ended ? MP_OBJ_NULL : python_filter_end(each->filter);
        each->ended = true;
        if (result == MP_OBJ_NULL) mp_raise_type(&mp_type_StopAsyncIteration);
    }
    nlr_pop();
    return result;
}

/* What the wait was for, once its task was woken; MP_OBJ_NULL: not yet whole, the task sleeps on. */
static mp_obj_t wait_result(wait_t *wait)
{
    if (wait->refused != MP_OBJ_NULL) wait_fail(wait, wait->refused);
    if (!wait->answer) return MP_OBJ_NULL;
    answer_t *answer = wait->answer;
    job_t *job = answer->transfer.job;
    if (!job && wait->kind == WAIT_ANSWER && answer->stood_still)
        wait_fail(wait, mp_obj_new_exception_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("http: no answer within timeout_ms=%d"), (int) wait->request[TIMEOUT].u_int));
    if (!job) wait_broke(wait, answer->stood_still ? "the answer stood still for 15 s, so it was closed" : "the answer was closed");
    if (wait->kind == WAIT_PIECE) return body_piece(wait);
    if (wait->kind == WAIT_RESULT) return each_result(wait);
    if (wait->kind == WAIT_ANSWER) {
        if (no_status(job)) wait_fail(wait, job_error(job));
        job->touched_ms = python_dev_now_ms();
        answer->status = job->reply.status;
        answer->length = answer_length(job);
        if (wait->entered) wait->value = MP_OBJ_FROM_PTR(answer);
        return MP_OBJ_FROM_PTR(answer);
    }
    if (!body_gather(wait)) return MP_OBJ_NULL;
    bool text = wait->kind == WAIT_TEXT;
    wait_done(wait);
    answer_close(answer);
    return text ? python_device_text(wait->body.buf, wait->body.len, false) : (mp_obj_t) python_json_read(wait->body.buf, wait->body.len);
}

/* The wait's first turn in `task`. */
static void wait_begin(wait_t *wait, mp_obj_t task)
{
    answer_t *answer = wait->answer;
    if (answer && answer->reader) mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("http: another task reads this answer"));
    if (answer) answer->reader = wait;
    wait->task = task;
}

/* `await`: the task sleeps at least once, so that a body which comes faster than it is read lets taps and timers in. Listed or
 * another's, it is awaited a second time while the first goes on, which keeps it. */
static mp_obj_t wait_iternext(mp_obj_t self)
{
    wait_t *wait = MP_OBJ_TO_PTR(self);
    mp_obj_t task = python_task_current(), result = MP_OBJ_NULL;
    if (wait->kind == WAIT_READY) {
        wait->kind = WAIT_OVER;
        return mp_make_stop_iteration(wait->value);
    }
    if (wait->kind == WAIT_OVER || wait->listed || (wait->task != MP_OBJ_NULL && wait->task != task)) wait_twice();
    if (wait->task == MP_OBJ_NULL) wait_begin(wait, task);
    else result = wait_result(wait);
    if (result != MP_OBJ_NULL) {
        wait_done(wait);
        return mp_make_stop_iteration(result);
    }
    wait_enlist(wait);
    return mp_const_none;
}

/* As a task's coroutine, which wait_for(), gather() and create_task() make of it. */
static mp_obj_t wait_send(mp_obj_t self, mp_obj_t value)
{
    (void) value;
    mp_obj_t result = wait_iternext(self);
    if (result == MP_OBJ_STOP_ITERATION) mp_raise_StopIteration(MP_STATE_THREAD(stop_iteration_arg));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_2(wait_send_obj, wait_send);

static mp_obj_t wait_throw(mp_obj_t self, mp_obj_t exception) { wait_fail(MP_OBJ_TO_PTR(self), mp_make_raise_obj(exception)); }
static MP_DEFINE_CONST_FUN_OBJ_2(wait_throw_obj, wait_throw);

/* A coroutine that is closed closes what it awaits. */
static mp_obj_t wait_close(mp_obj_t self)
{
    wait_t *wait = MP_OBJ_TO_PTR(self);
    if (wait->listed) python_task_gives_up(wait->task);
    wait_end(wait);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(wait_close_obj, wait_close);

static const mp_obj_fun_builtin_fixed_t wait_enter_obj;
static const mp_obj_fun_builtin_var_t wait_leave_obj;

static const mp_rom_map_elem_t wait_methods_table[] = {
    { MP_ROM_QSTR(MP_QSTR_send), MP_ROM_PTR(&wait_send_obj) },
    { MP_ROM_QSTR(MP_QSTR_throw), MP_ROM_PTR(&wait_throw_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&wait_close_obj) },
    { MP_ROM_QSTR(MP_QSTR___aenter__), MP_ROM_PTR(&wait_enter_obj) },
    { MP_ROM_QSTR(MP_QSTR___aexit__), MP_ROM_PTR(&wait_leave_obj) },
};
static MP_DEFINE_CONST_DICT(wait_methods, wait_methods_table);

static void wait_print(const mp_print_t *print, mp_obj_t self, mp_print_kind_t kind)
{
    (void) kind;
    mp_printf(print, "<'%s' to await>", WAIT_NAMES[((wait_t *) MP_OBJ_TO_PTR(self))->kind]);
}
MP_DEFINE_CONST_OBJ_TYPE(python_wait_type, MP_QSTR_fetch, MP_TYPE_FLAG_ITER_IS_ITERNEXT, print, wait_print, iter, wait_iternext, locals_dict, &wait_methods);

static mp_obj_t wait_new(wait_kind_t kind, answer_t *answer)
{
    if (kind != WAIT_ANSWER && !answer->transfer.job && !answer->stood_still)
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("http: this answer's body was read already, or closed"));
    wait_t *wait = m_new0(wait_t, 1);
    wait->base.type = &python_wait_type;
    wait->kind = (uint8_t) kind;
    wait->answer = answer;
    if (kind == WAIT_TEXT || kind == WAIT_JSON) {
        mp_int_t length = MP_OBJ_SMALL_INT_VALUE(answer->length);
        vstr_init(&wait->body, length > 0 && length < (mp_int_t) ANSWER_BODY_MAX ? (size_t) length + 1 : 256);
    }
    return MP_OBJ_FROM_PTR(wait);
}

static mp_obj_t answer_text(mp_obj_t self) { return wait_new(WAIT_TEXT, MP_OBJ_TO_PTR(self)); }
static MP_DEFINE_CONST_FUN_OBJ_1(answer_text_obj, answer_text);
static mp_obj_t answer_json(mp_obj_t self) { return wait_new(WAIT_JSON, MP_OBJ_TO_PTR(self)); }
static MP_DEFINE_CONST_FUN_OBJ_1(answer_json_obj, answer_json);
static mp_obj_t answer_anext(mp_obj_t self) { return wait_new(WAIT_PIECE, MP_OBJ_TO_PTR(self)); }
static MP_DEFINE_CONST_FUN_OBJ_1(answer_anext_obj, answer_anext);
static mp_obj_t answer_aiter(mp_obj_t self) { return self; }
static MP_DEFINE_CONST_FUN_OBJ_1(answer_aiter_obj, answer_aiter);

static mp_obj_t each_anext(mp_obj_t self)
{
    each_t *each = MP_OBJ_TO_PTR(self);
    wait_t *wait = MP_OBJ_TO_PTR(wait_new(WAIT_RESULT, each->answer));
    wait->each = each;
    return MP_OBJ_FROM_PTR(wait);
}
static MP_DEFINE_CONST_FUN_OBJ_1(each_anext_obj, each_anext);

static const mp_rom_map_elem_t each_methods_table[] = {
    { MP_ROM_QSTR(MP_QSTR___aiter__), MP_ROM_PTR(&answer_aiter_obj) },
    { MP_ROM_QSTR(MP_QSTR___anext__), MP_ROM_PTR(&each_anext_obj) },
};
static MP_DEFINE_CONST_DICT(each_methods, each_methods_table);
static MP_DEFINE_CONST_OBJ_TYPE(each_type, MP_QSTR_each, MP_TYPE_FLAG_NONE, locals_dict, &each_methods);

/* each(filter): the results of a jq filter over the body, one at a time. @req PLG-193 */
static mp_obj_t answer_each(mp_obj_t self, mp_obj_t text)
{
    python_filter_t *filter = python_filter_new(text);
    each_t *each = mp_obj_malloc(each_t, &each_type);
    each->answer = MP_OBJ_TO_PTR(self);
    each->filter = filter;
    each->length = each->at = 0;
    each->ended = false;
    return MP_OBJ_FROM_PTR(each);
}
static MP_DEFINE_CONST_FUN_OBJ_2(answer_each_obj, answer_each);

static mp_obj_t answer_closed(mp_obj_t self)
{
    answer_close(MP_OBJ_TO_PTR(self));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(answer_closed_obj, answer_closed);

/* What `async with` awaits before and after its block: done at once. @req PLG-205 */
static mp_obj_t ready(mp_obj_t value)
{
    wait_t *wait = m_new0(wait_t, 1);
    wait->base.type = &python_wait_type;
    wait->kind = WAIT_READY;
    wait->value = value;
    return MP_OBJ_FROM_PTR(wait);
}

/* `async with await fetch(...) as r`, and a second block over the same answer. */
static mp_obj_t answer_enter(mp_obj_t self) { return ready(self); }
static MP_DEFINE_CONST_FUN_OBJ_1(answer_enter_obj, answer_enter);

static mp_obj_t answer_leave(size_t count, const mp_obj_t *arguments)
{
    (void) count;
    answer_close(MP_OBJ_TO_PTR(arguments[0]));
    return ready(mp_const_none);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(answer_leave_obj, 4, 4, answer_leave);

/* `async with fetch(...) as r`: the request itself is what is awaited, and it knows the answer to close. */
static mp_obj_t wait_enter(mp_obj_t self)
{
    wait_t *wait = MP_OBJ_TO_PTR(self);
    if (wait->kind != WAIT_ANSWER) mp_raise_TypeError(MP_ERROR_TEXT("http: 'async with' takes a fetch() or its answer"));
    wait->entered = true;
    return self;
}
static MP_DEFINE_CONST_FUN_OBJ_1(wait_enter_obj, wait_enter);

static mp_obj_t wait_leave(size_t count, const mp_obj_t *arguments)
{
    (void) count;
    wait_t *wait = MP_OBJ_TO_PTR(arguments[0]);
    if (wait->value != MP_OBJ_NULL) answer_close(MP_OBJ_TO_PTR(wait->value));
    return ready(mp_const_none);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(wait_leave_obj, 4, 4, wait_leave);

/* http.Error(404): an OSError, so what an app catches today still catches it. `status` is its argument, a whole number or what a script gave. */
static void error_print(const mp_print_t *print, mp_obj_t self, mp_print_kind_t kind)
{
    if ((kind & ~PRINT_EXC_SUBCLASS) == PRINT_REPR) {
        mp_obj_exception_print(print, self, kind);
        return;
    }
    mp_print_str(print, kind == PRINT_EXC ? "http.Error: HTTP " : "HTTP ");
    mp_obj_print_helper(print, mp_obj_exception_get_value(self), PRINT_STR);
}

static void error_attr(mp_obj_t self, qstr attribute, mp_obj_t *destination)
{
    mp_obj_exception_attr(self, attribute == MP_QSTR_status && destination[0] == MP_OBJ_NULL ? MP_QSTR_value : attribute, destination);
}
static MP_DEFINE_CONST_OBJ_TYPE(error_type, MP_QSTR_Error, MP_TYPE_FLAG_NONE, make_new, mp_obj_exception_make_new, print, error_print, attr, error_attr, parent, &mp_type_OSError);

static mp_obj_t answer_raise(mp_obj_t self)
{
    mp_int_t status = ((answer_t *) MP_OBJ_TO_PTR(self))->status;
    if (status >= 400) nlr_raise(mp_obj_new_exception_arg1(&error_type, MP_OBJ_NEW_SMALL_INT(status)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(answer_raise_obj, answer_raise);

static const char *answer_lines(const answer_t *answer)
{
    if (answer->transfer.job) return answer->transfer.job->answer_headers;
    return answer->headers ? answer->headers : "";
}

static mp_obj_t answer_header(mp_obj_t self, mp_obj_t name_in)
{
    size_t length;
    const char *name = mp_obj_str_get_data(name_in, &length);
    return header_of(answer_lines(MP_OBJ_TO_PTR(self)), name, length);
}
static MP_DEFINE_CONST_FUN_OBJ_2(answer_header_obj, answer_header);

static const mp_rom_map_elem_t answer_methods_table[] = {
    { MP_ROM_QSTR(MP_QSTR_text), MP_ROM_PTR(&answer_text_obj) },
    { MP_ROM_QSTR(MP_QSTR_json), MP_ROM_PTR(&answer_json_obj) },
    { MP_ROM_QSTR(MP_QSTR_each), MP_ROM_PTR(&answer_each_obj) },
    { MP_ROM_QSTR(MP_QSTR_header), MP_ROM_PTR(&answer_header_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&answer_closed_obj) },
    { MP_ROM_QSTR(MP_QSTR_raise_for_status), MP_ROM_PTR(&answer_raise_obj) },
    { MP_ROM_QSTR(MP_QSTR___aenter__), MP_ROM_PTR(&answer_enter_obj) },
    { MP_ROM_QSTR(MP_QSTR___aexit__), MP_ROM_PTR(&answer_leave_obj) },
    { MP_ROM_QSTR(MP_QSTR___aiter__), MP_ROM_PTR(&answer_aiter_obj) },
    { MP_ROM_QSTR(MP_QSTR___anext__), MP_ROM_PTR(&answer_anext_obj) },
    { MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&response_close_obj) },   /* in a collection: keeps nothing, allocates nothing */
};
static MP_DEFINE_CONST_DICT(answer_methods, answer_methods_table);

static void answer_attr(mp_obj_t self_in, qstr attribute, mp_obj_t *destination)
{
    answer_t *self = MP_OBJ_TO_PTR(self_in);
    if (destination[0] != MP_OBJ_NULL) return;   /* read only */
    if (attribute == MP_QSTR_status) destination[0] = MP_OBJ_NEW_SMALL_INT(self->status);
    else if (attribute == MP_QSTR_length) destination[0] = self->length;
    else if (attribute == MP_QSTR_content_type) {
        mp_obj_t type = header_of(answer_lines(self), "Content-Type", 12);
        destination[0] = type == mp_const_none ? MP_OBJ_NEW_QSTR(MP_QSTR_) : type;
    } else destination[1] = MP_OBJ_SENTINEL;   /* the methods */
}
static MP_DEFINE_CONST_OBJ_TYPE(answer_type, MP_QSTR_Answer, MP_TYPE_FLAG_NONE, attr, answer_attr, locals_dict, &answer_methods);

/* lumilang.http.fetch(...): request()'s arguments, for `await`. */
static mp_obj_t http_fetch(size_t count, const mp_obj_t *arguments, mp_map_t *keywords)
{
    mp_arg_val_t *value = m_new(mp_arg_val_t, ARGUMENTS);
    arguments_read(count, arguments, keywords, value);
    if (value[TIMEOUT].u_int < 1) value[TIMEOUT].u_int = 1;
    wait_t *wait = MP_OBJ_TO_PTR(wait_new(WAIT_ANSWER, NULL));
    wait->request = value;
    return MP_OBJ_FROM_PTR(wait);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(http_fetch_obj, 2, http_fetch);

static const mp_rom_map_elem_t http_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_http) },
    { MP_ROM_QSTR(MP_QSTR_request), MP_ROM_PTR(&http_request_obj) },
    { MP_ROM_QSTR(MP_QSTR_fetch), MP_ROM_PTR(&http_fetch_obj) },
    { MP_ROM_QSTR(MP_QSTR_Error), MP_ROM_PTR(&error_type) },
};
static MP_DEFINE_CONST_DICT(http_globals, http_globals_table);
const mp_obj_module_t python_dev_http_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &http_globals };

void python_dev_http_stuck_locked(void)
{
    for (size_t slot = 0; slot < JOBS_MAX; slot++)
        if (s_jobs[slot]) s_jobs[slot]->cancel = true;
}

void python_dev_http_cancel_all(void)
{
    for (size_t slot = 0; slot < JOBS_MAX; slot++) {
        job_t *job = s_jobs[slot];
        if (!job) continue;
        s_jobs[slot] = NULL;
        job_cancel(job);
        job_release(job);   /* the Response's share: the heap it lived in is going */
    }
}
