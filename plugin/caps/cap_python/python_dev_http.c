/* lumilang.http for a session (dev or app): request(method, url, headers=None, body=None, auth=None, timeout_ms=15000) ->
 * Response, run on the session's http task through cap_https_request_stream(_from). Bodies pass through rings (4 KB
 * back, drained by Response.read(n); 2 KB out, filled from body.read(n)), never held whole. A job lives outside the
 * interpreter's heap; whichever of script and task lets go last frees it. Secrets are never logged or put in an
 * event. Compiled under CAP_PYTHON_SESSION. @req DEV-49 @req PLG-124 */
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
#include "python_url.h"
#include "python_lumilang_core.h"

#define HEADER_TEXT_MAX 2048u
#define JOBS_MAX 4u
#define ANSWER_HEADERS_MAX 4096u   /* api.github.com sends 1.4 to 2.6 KB of them */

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

static void response_close_job(response_t *self)
{
    if (!self->job) return;
    python_dev_lock();
    self->job->cancel = true;
    python_dev_unlock();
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
    python_dev_lock();
    size_t have = job->w - job->r, take = have < (size_t) wanted ? have : (size_t) wanted;
    for (size_t index = 0; index < take; index++) bytes[index] = job->ring[(job->r + index) % PYTHON_DEV_HTTP_RING];
    job->r += take;
    bool broke = !take && job->finished && job->result != ESP_OK;
    char why[sizeof job->why];
    memcpy(why, job->why, sizeof why);
    python_dev_unlock();
    if (broke) mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("http: %s"), why);
    return mp_obj_new_bytes(bytes, take);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(response_read_obj, 1, 2, response_read);

static mp_obj_t response_close(mp_obj_t self) {
    response_close_job(MP_OBJ_TO_PTR(self));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(response_close_obj, response_close);

/* Response.header(name): that header's value as a str, None when the answer has none. Any case of the name. @req PLG-187 */
static mp_obj_t response_header(mp_obj_t self_in, mp_obj_t name_in)
{
    response_t *self = MP_OBJ_TO_PTR(self_in);
    size_t length;
    const char *name = mp_obj_str_get_data(name_in, &length);
    const char *line = self->job ? self->job->answer_headers : "", *end;
    for (; (end = strchr(line, '\n')); line = end + 1) {   /* a trailer being written has no end yet: not read */
        size_t bytes = (size_t) (end - line);
        if (bytes >= length + 2 && !strncasecmp(line, name, length) && line[length] == ':')
            return python_device_text(line + length + 2, bytes - length - 2, false);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(response_header_obj, response_header);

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
        /* -1 when the server named none; a length past a small int (1 GB) is said as -1 too, not raised */
        long long length = self->job->reply.length;
        destination[0] = mp_obj_new_int(MP_SMALL_INT_FITS(length) ? (mp_int_t) length : -1);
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
    char probe[40];
    snprintf(probe, sizeof probe, "%.*s", (int) (name_length < 39 ? name_length : 39), name);
    for (size_t owned = 0; owned < sizeof OWNED / sizeof OWNED[0]; owned++)
        if (!strcasecmp(probe, OWNED[owned])) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("http: %s is cap_https's"), OWNED[owned]);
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

/* A new job, held by a new Response in a free slot; a transfer still running is ended first (one at a time), and its
 * Response raises once what it received is read. Slots all held: a collection closes the Responses the script dropped. */
static response_t *job_open(void)
{
    if (free_slot() == JOBS_MAX) gc_collect();
    for (size_t slot = 0; slot < JOBS_MAX; slot++)
        if (s_jobs[slot]) {
            python_dev_lock();
            s_jobs[slot]->cancel = true;
            python_dev_unlock();
        }
    response_t *response = mp_obj_malloc_with_finaliser(response_t, &response_type);   /* first: its MemoryError leaks no job */
    response->job = NULL;   /* the finaliser reads it if no job follows */
    job_t *job = python_dev_alloc(sizeof *job);
    if (!job) mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("http: no PSRAM for a request"));
    memset(job, 0, sizeof *job);
    job->refs = 1;
    response->job = job;   /* from here the Response owns it: close(), its collection or the session's end frees it */
    size_t slot = free_slot();
    if (slot == JOBS_MAX) {
        response_close_job(response);
        mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("http: 4 responses open is the bound; close() one"));
    }
    s_jobs[slot] = job;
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

/* A str or bytes body is copied whole; anything else is streamed from its read(), bound into `reader`. */
static void body_take(job_t *job, mp_obj_t body, mp_obj_t reader[2])
{
    if (body == mp_const_none) return;
    if (!mp_obj_is_str(body) && !mp_obj_is_type(body, &mp_type_bytes)) {
#if !PANEL_DEV_PYTHON
        mp_raise_TypeError(MP_ERROR_TEXT("http: an app's body is str or bytes; a streamed body is a dev session's"));
#endif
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
    python_dev_lock();
    bool failed = job->finished && job->result != ESP_OK && job->reply.status == 0;
    char why[sizeof job->why];
    memcpy(why, job->why, sizeof why);
    python_dev_unlock();
    if (failed) mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("http: %s"), why);
}

enum { METHOD, URL, HEADERS, BODY, AUTH, TIMEOUT };

/* The request into its job, the transfer started and its body sent, the answer's headers waited for; raises on any
 * refusal or failure, the caller closing the Response. */
static void request_send(job_t *job, const mp_arg_val_t *value)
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
    mp_obj_t reader[2] = {MP_OBJ_NULL, MP_OBJ_NULL};
    body_take(job, value[BODY].u_obj, reader);
    python_dev_waited(python_dev_wait(spawned, job, PYTHON_DEV_CALL_MS), "http.request() waiting for the last transfer to close");
#if PANEL_DEV_PYTHON
    upload_stream(job, reader);
#endif
    answer_wait(job, value[TIMEOUT].u_int);
}

static mp_obj_t http_request(size_t count, const mp_obj_t *arguments, mp_map_t *keywords)
{
    static const mp_arg_t allowed[] = {
        { MP_QSTR_method, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_url, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_headers, MP_ARG_OBJ, {.u_obj = mp_const_none} },
        { MP_QSTR_body, MP_ARG_OBJ, {.u_obj = mp_const_none} },
        { MP_QSTR_auth, MP_ARG_OBJ, {.u_obj = mp_const_none} },
        { MP_QSTR_timeout_ms, MP_ARG_INT, {.u_int = PYTHON_DEV_CALL_MS} },
    };
    mp_arg_val_t value[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all(count, arguments, keywords, MP_ARRAY_SIZE(allowed), allowed, value);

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

static const mp_rom_map_elem_t http_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_http) },
    { MP_ROM_QSTR(MP_QSTR_request), MP_ROM_PTR(&http_request_obj) },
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
        python_dev_lock();
        job->cancel = true;
        python_dev_unlock();
        job_release(job);   /* the Response's share: the heap it lived in is going */
    }
}
