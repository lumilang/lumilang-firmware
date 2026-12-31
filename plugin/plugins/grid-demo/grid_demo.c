/*
 * A keypad that states its column count.
 *
 * This plugin exists to be evidence, in the same way the first clock did: it is
 * the smallest thing that will put the document beside it on a booted panel,
 * so that `cols` has been seen doing its job on glass rather than only in a
 * tree dump on a laptop (CI-6).
 *
 * The document is the point and this file is not. It has fifteen keys, a
 * `cols: 4` on the row that holds them, a `span: 2` on the zero, and no width,
 * no `when` and no millimetre anywhere in a key except the row height, which
 * is a touch dimension and belongs in millimetres. What it looks like at each
 * geometry is lumilang/SPEC.md section 3's argument, rendered.
 *
 * It answers no verb. The keys emit, nothing listens, and the readout does not
 * move: a calculator that worked would be a second calculator in this tree,
 * and the one that is here is not this branch's to change.
 *
 * @req UI-16
 */
#include "plug.h"

extern const char grid_view_start[] asm("_binary_grid_lumi_json_start");

static const char *view(void)
{
    return grid_view_start;
}

const plug_api_t grid_demo_api = {
    .view = view,
};
