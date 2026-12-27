#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* QR Code Version 2, Error Correction Level M (25x25 modules, up to 26 UTF-8/ASCII bytes) */
#define BOG_QR_SIZE 25

typedef struct {
    uint8_t modules[BOG_QR_SIZE * BOG_QR_SIZE]; /* 0 = light, 1 = dark */
} bog_qr_t;

/* Encodes text (1..26 bytes, e.g. "http://bog-3ab0.local") into a Version 2-M QR matrix.
 * Returns true on success. */
bool bog_qr_encode(const char *text, bog_qr_t *out);

static inline bool bog_qr_get(const bog_qr_t *qr, int x, int y)
{
    if (!qr || x < 0 || y < 0 || x >= BOG_QR_SIZE || y >= BOG_QR_SIZE) return false;
    return qr->modules[y * BOG_QR_SIZE + x] != 0;
}

#ifdef __cplusplus
}
#endif
