/* What the Python app host takes out of each file named, as a stored app's bytes: "<file> ok <sha256 of the document> <sha256 of the
 * script, - for none>" or "<file> refused <error>", then " missing:<entry>" for each name the log gives. test_plug_app.py builds the
 * files and holds each line to its reference. @req PLG-130 @req PLG-126 @req SEC-2 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lumibundle.h"
#include "plug.h"
#include "read_file.h"

extern const plug_api_t python_host_api;

/* The runtime's side of plug.h and the chip's heap, as far as an app's bytes reach them. */
esp_log_level_t host_log_level = ESP_LOG_WARN;
bool plug_loan_allowed(void) { return true; }
bool plug_loan_allow(void) { return true; }
const char *plug_loan_id(void) { return "app"; }
void plug_refresh(const char *state_json) { (void) state_json; }
bool plug_builtin(const char *name, plug_sink_fn sink, void *context) { (void) name, (void) sink, (void) context; return false; }
plug_doc_writer_t *plug_view_write_begin(void) { return NULL; }
bool plug_doc_write(plug_doc_writer_t *writer, const char *text) { (void) writer, (void) text; return false; }
bool plug_doc_write_text(plug_doc_writer_t *writer, const char *text) { (void) writer, (void) text; return false; }
const char *plug_view_written(plug_doc_writer_t *writer) { (void) writer; return NULL; }
size_t fake_heap_spiram_free;

static void print_digest(const char *text)
{
    uint8_t digest[LUMIBUNDLE_DIGEST];
    if (!text) {
        printf(" -");
        return;
    }
    lumibundle_port_ops()->sha256(text, strlen(text), digest);
    printf(" ");
    for (size_t at = 0; at < sizeof digest; at++) printf("%02x", digest[at]);
}

static bool no_value(const char *key, cap_python_value_t *out) { (void) key, (void) out; return false; }

int main(int count, char **paths)
{
    static const cap_python_host_t PYTHON = { .get = no_value };
    const plug_entry_t host = { .id = "python-host", .api = &python_host_api };
    cap_python_up(&PYTHON);
    setvbuf(stdout, NULL, _IONBF, 0);   /* in step with the log's lines on stderr */
    for (int path_index = 1; path_index < count; path_index++) {
        size_t length = 0;
        unsigned char *bytes = read_file(paths[path_index], &length);
        printf("@ %s\n", paths[path_index]);
        esp_err_t taken = python_host_api.reload(bytes, length);
        free(bytes);   /* the host keeps its own copy: a read of the lent bytes after this is a fault */
        if (taken == ESP_OK) {
            printf("ok");
            print_digest(python_host_api.view());
            print_digest(plug_app_script(&host));
            printf("\n");
        } else {
            printf("refused %s\n", taken == ESP_ERR_NOT_SUPPORTED ? "another-host" : "app");
        }
        python_host_api.reload(NULL, 0);
        if (plug_app_script(&host)) printf("kept\n");
    }
    return 0;
}
