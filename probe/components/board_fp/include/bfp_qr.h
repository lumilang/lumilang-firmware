/* @req HW-39
 * The screen proof's geometry (probe/FINGERPRINT.md §5.6), as plain C: what the panel draws and
 * what the host test paints and decodes are the same rectangles. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BFP_QR_VMAX     10    /* 57 modules; a BFP_PROOF_URL_MAX URL fits at ECC M */
#define BFP_QR_BYTES    ((((BFP_QR_VMAX) * 4 + 17) * ((BFP_QR_VMAX) * 4 + 17) + 7) / 8 + 1)
#define BFP_QR_QUIET    4     /* modules of white on every side */
#define BFP_QR_MIN_PX   2     /* the smallest module drawn; below it the panel shows text */
#define BFP_PROOF_URL_MAX 160

/* What arrives on the console (`proof <URL|-> <digits> [colours]`) or on dn/setup/proof. */
typedef struct bfp_proof_s {
    char url[BFP_PROOF_URL_MAX + 1];   /* "" on the pick-from-the-list path: digits and arrow */
    char digits[3];
    char colours[4];                   /* a permutation of "rgb", or "" */
} bfp_proof_t;

/* NULL on success, else why the line was refused. */
const char *bfp_proof_parse_line(const char *args, bfp_proof_t *out);
const char *bfp_proof_check(bfp_proof_t *p);   /* the same rules for fields set one by one */

/* The code for `text` at ECC M; returns its size in modules, 0 when it does not fit. */
int bfp_qr_encode(const char *text, uint8_t qr[BFP_QR_BYTES]);
bool bfp_qr_module(const uint8_t *qr, int x, int y);

typedef struct {
    int  w, h;          /* the drawable panel, px */
    bool round;         /* only the inscribed square is used */
    int  footer_h;      /* px kept under the code for the digits and the arrow */
} bfp_qr_screen_t;

typedef struct {
    int  ax, ay, aw, ah;   /* the drawable region: the panel, or its inscribed square */
    bool code;             /* false: the module would be < BFP_QR_MIN_PX, show text instead */
    int  modules, scale;   /* code size without the quiet zone; px per module */
    int  x, y, side;       /* the code with its quiet zone, a whole number of modules */
    int  footer_y;         /* the row under the code */
} bfp_qr_layout_t;

void bfp_qr_layout(const bfp_qr_screen_t *s, int modules, bfp_qr_layout_t *out);

/* The footer under the code: a row of digits, arrow and squares, then "this way up". */
#define BFP_QR_PAD 4
int bfp_qr_footer_h(int digits_line_h, int caption_line_h);

/* The largest of `n` font line heights (descending) that is at most a fifth of `region_h`;
 * the last when none is. Index into the caller's list. */
int bfp_qr_pick_font(int region_h, const int *line_h, int n);

/* Every black run of every row, as whole-pixel rectangles in panel coordinates. */
typedef void (*bfp_rect_fn)(void *ctx, int x, int y, int w, int h);
void bfp_qr_rects(const uint8_t *qr, const bfp_qr_layout_t *l, bfp_rect_fn fn, void *ctx);
/* A stepped, solid triangle pointing up, `h` px tall with its apex at (cx, top). */
void bfp_arrow_rects(int cx, int top, int h, bfp_rect_fn fn, void *ctx);
