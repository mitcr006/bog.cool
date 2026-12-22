#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;
    const char *icon_glyph; /* 1-2 char symbolic tag or procedural icon key */
    uint32_t accent_hex;
    void (*create)(void);
    void (*tick)(float dt, const bog_input_t *input);
    void (*render)(gfx_ctx_t *g);
    void (*destroy)(void);
} fidget_desc_t;

#ifdef __cplusplus
}
#endif
