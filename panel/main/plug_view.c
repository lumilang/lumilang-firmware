/*
 * plug_view - a view as view() returned it, onto the glass: text, the
 * document already up, or a tree read as it arrived.
 *
 * @req CAP-6
 */
#include "lumilang.h"
#include "plug.h"
#include "plug_doc.h"

luminode_doc_t *plug_view_tree(uint64_t *fp, size_t *len)
{
    plug_doc_t *doc = plug_view_take();
    return doc ? plug_doc_unwrap(doc, fp, len) : NULL;
}

/* A state as the render hook got it, as the renderer takes it. */
static const char *state_in(const char *state_json)
{
    if (state_json != plug_state_doc) return state_json;
    plug_doc_t *doc = plug_state_take();   /* NULL: already given, by a patch that fell back */
    uint64_t fp;
    size_t len;
    if (doc) lumilang_state_give(plug_doc_unwrap(doc, &fp, &len));
    return lumilang_state_tree;
}

static esp_err_t view_in(const char *doc, const char *state_json, lumilang_report_t *rep)
{
    if (doc != plug_view_doc) return lumilang_render(doc == plug_view_keep ? NULL : doc, state_json, rep);
    uint64_t fp = 0;
    size_t len = 0;
    luminode_doc_t *tree = plug_view_tree(&fp, &len);
    return lumilang_render_doc(tree, fp, len, state_json, rep);
}

esp_err_t lumilang_render_view(const char *doc, const char *state_json, lumilang_report_t *rep)
{
    esp_err_t err = view_in(doc, state_in(state_json), rep);
    lumilang_state_give(NULL);   /* a refusal before the state was read */
    return err;
}

esp_err_t lumilang_patch_view(const char *state_json, lumilang_report_t *rep)
{
    esp_err_t err = lumilang_patch_state(state_in(state_json), rep);
    if (err != ESP_ERR_INVALID_STATE) lumilang_state_give(NULL);   /* kept for the render that follows */
    return err;
}
