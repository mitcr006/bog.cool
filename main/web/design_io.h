#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOG_DESIGN_VERSION   1
#define BOG_DESIGN_MAX_BYTES (256 * 1024)

/* Build export JSON into dst (never includes Wi-Fi or credentials). Returns bytes written, or -1 on error. */
int design_io_export_json(char *dst, size_t dst_sz);

/* Strictly validate & atomically import a v1 design JSON buffer.
 * On error, leaves current device layout/settings untouched and writes a plain message to err_msg. */
bool design_io_import_json(const char *json, size_t len,
                           char *err_msg, size_t err_sz,
                           int *out_custom_count, int *out_enabled_count);

#ifdef __cplusplus
}
#endif
