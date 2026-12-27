#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Strictly validate & atomically import a bog_design_version 2 JSON buffer.
 * Defence-in-depth parity with the off-device validator (size, depth, budgets,
 * closed enums, ranged numbers, cross-references, anti-scripting, anti-game,
 * anti-identity). Leaves device state untouched on any failure. */
bool design_v2_import_json(const char *json, size_t len,
                           char *err_msg, size_t err_sz,
                           int *out_custom_count, int *out_enabled_count);

#ifdef __cplusplus
}
#endif
