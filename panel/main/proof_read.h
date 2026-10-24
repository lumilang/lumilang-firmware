#pragma once
#include "bfp_qr.h"

/* dn/setup/proof's JSON into `proof`: NULL, or why the body is refused. */
const char *proof_read(const char *json, bfp_proof_t *proof);
