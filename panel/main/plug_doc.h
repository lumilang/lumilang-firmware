/* The core's side of plug.h's parsed documents. @req CAP-6 */
#ifndef PLUG_DOC_H
#define PLUG_DOC_H
#include <stdint.h>
#include "luminode.h"
#include "plug.h"

extern const plug_doc_ops_t plug_doc_luminode_ops;

/* lumilang.c's stamp rule for a document's `shared` keys (PRO-7); a build without the renderer links plug_doc.c's weak
 * ones, which apply and stamp nothing. */
bool lumilang_stamp_admit(const struct luminode_doc *msg);
unsigned lumilang_stamp_emit(const char *from, char *origin);

/* The parsed tree inside `doc`, with its fingerprint and text length; frees
 * the wrapper, the tree is the caller's. */
luminode_doc_t *plug_doc_unwrap(plug_doc_t *doc, uint64_t *fp, size_t *len);
/* `doc`'s text fingerprint, as lumilang_doc_id() will name it on the glass; 0 for NULL. @req SEC-22 */
uint64_t plug_doc_fingerprint(const plug_doc_t *doc);
/* The tree plug_view_parsed() handed over, unwrapped; NULL when none
 * (panel/main/plug_view.c). */
luminode_doc_t *plug_view_tree(uint64_t *fp, size_t *len);
#endif
