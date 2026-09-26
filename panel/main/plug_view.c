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

esp_err_t lumilang_render_view(const char *doc, const char *state_json, lumilang_report_t *rep)
{
    if (doc != plug_view_doc) return lumilang_render(doc == plug_view_keep ? NULL : doc, state_json, rep);
    uint64_t fp = 0;
    size_t len = 0;
    luminode_doc_t *tree = plug_view_tree(&fp, &len);
    return lumilang_render_doc(tree, fp, len, state_json, rep);
}
