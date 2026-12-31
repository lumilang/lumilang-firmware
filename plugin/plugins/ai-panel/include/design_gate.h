#pragma once
/* @req SEC-44. What a design from an AI may hold, judged on the panel as its text arrives: lumilang-interfaces
 * mcp-panel/values.json, `design`, and CONTRACT.md, "What a design may hold". The service judges it before it sends;
 * neither relies on the other. */
#include <stdbool.h>
#include <stddef.h>

typedef struct design_gate design_gate_t;

/* One document; NULL on no memory. */
design_gate_t *design_gate_open(void);
/* The next bytes of it; false once it is refused, and on every call after. */
bool design_gate_feed(design_gate_t *gate, const char *text, size_t length);
/* Ends and frees it: true for a whole document in which nothing is refused. */
bool design_gate_close(design_gate_t *gate);
