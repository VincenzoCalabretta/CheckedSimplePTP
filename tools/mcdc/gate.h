#ifndef SAFE_PTP_TOOLS_MCDC_GATE_H
#define SAFE_PTP_TOOLS_MCDC_GATE_H

#include <stddef.h>
#include <stdio.h>

/*
 * Check llvm-cov export JSON against a manifest (one source path per line).
 * Every manifest item must appear exactly once and have no missed functions,
 * regions, branches, or MC/DC conditions.
 *
 * Returns 0 when complete, 1 when coverage is incomplete, -1 on input error.
 */
int mcdc_gate_check(const char *json, size_t json_len, const char *manifest,
                    FILE *report);

#endif
