#pragma once
/* @req PLG-21
 *
 * Scripting the world a plugin runs in.
 *
 * There is one fake per capability, in a file named for the capability's
 * component, and each one implements exactly the `exposes` list in that
 * capability's capability.json - no more and no less. That is not a
 * convention, it is checked: plugin/test/test_boundaries.py fails a fake that
 * has grown a function the capability does not publish, or lost one it does.
 *
 * The reason is the whole reason a boundary exists. A fake that quietly
 * offers a plugin something the real capability does not is a harness that
 * proves a plugin works against an API that will not be there, and the plugin
 * fails on the panel with a test suite that is green. The fakes are compiled
 * against the real headers, so a signature that drifts is a compile error;
 * the boundary test covers the other direction, where the *set* of functions
 * drifts.
 *
 * What each fake gives a test is below. The rule followed throughout: a fake
 * refuses by default. An unprogrammed HTTPS fetch fails, an unprogrammed TCP
 * port is closed, an unprogrammed discovery finds nothing. A test that means
 * to exercise a success path has to say so, which means the refusal paths -
 * the ones nobody writes a test for - are the ones running by default.
 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* Put every fake back to its refusing default. Call this between cases. */
void fake_reset_all(void);

/* ---------------------------------------------------------------- control */

/* Everything the plugin wrote to the console strip, in order. */
int         fake_control_note_count(void);
const char *fake_control_note_at(int i);
const char *fake_control_last_note(void);
/* Every prefix the plugin registered a handler for. */
int         fake_control_handler_count(void);
const char *fake_control_handler_at(int i);
/* Push a control line in, as the device's control channel would. Returns
 * whether a registered handler claimed it. */
bool        fake_control_feed(const char *line);

/* -------------------------------------------------------------------- tcp */

void fake_tcp_set_up(esp_err_t err);      /* ESP_OK, or the failure to report */
/* Declare a host:port reachable. Everything else is refused. */
void fake_tcp_listen(const char *host, int port);
int  fake_tcp_probe_count(void);
int  fake_tcp_connect_count(void);
int  fake_tcp_open_fds(void);             /* connects that were never closed */

/* ------------------------------------------------------------------ https */

/* Answer any URL containing `url_substr` with `body`. Later rules win, so a
 * test can set a general answer and then override one URL. */
void fake_https_reply(const char *url_substr, const char *body);
void fake_https_fail(const char *url_substr, esp_err_t err);
int  fake_https_get_count(void);
const char *fake_https_last_url(void);
const char *fake_https_last_post_body(void);

/* ------------------------------------------------------------------ store */

void fake_store_set_origin(const char *url);
void fake_store_set_channel(const char *channel);
void fake_store_set_set(const char *set_id);
/* Refuse the next follow with this reason, as store_url.c's rules would. */
void fake_store_refuse_follow(const char *why);
/* The URL the plugin asked this panel to follow, or NULL if it never did. */
const char *fake_store_followed(void);

/* ------------------------------------------------------------------- ssdp */

/* Every hit a search will report, in order. */
void fake_ssdp_add_hit(const char *location, const char *usn);
int  fake_ssdp_search_count(void);
const char *fake_ssdp_last_st(void);

/* -------------------------------------------------------------------- tls */

void fake_tls_allow(const char *host);
void fake_tls_feed(const char *bytes);    /* what a read() will return */
const char *fake_tls_written(void);       /* everything the plugin wrote */

/* ------------------------------------------------------------------- wasm */

void fake_wasm_set_up(esp_err_t err);
void fake_wasm_answer(const char *fn, int32_t result);
int  fake_wasm_call_count(void);
