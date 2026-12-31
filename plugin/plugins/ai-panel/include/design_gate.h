#pragma once
/* @req SEC-44. What a design from an AI may hold, judged on the panel in the very tree it will draw: lumilang-interfaces
 * mcp-panel/values.json, `design`, and CONTRACT.md, "What a design may hold". The service judges the text before it sends;
 * neither relies on the other. The reader has refused repeated members and text that is no JSON before (SEC-7). */
#include <stdbool.h>

#include "luminode.h"

bool design_gate(const luminode_doc_t *design);
