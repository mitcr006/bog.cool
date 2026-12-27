#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EGG_ACT_NONE = 0,
    EGG_ACT_HATCHED
} egg_action_t;

void egg_enter(void);
egg_action_t egg_tick(float dt, const bog_input_t *in);
void egg_render(gfx_ctx_t *g);

#ifdef __cplusplus
}
#endif
