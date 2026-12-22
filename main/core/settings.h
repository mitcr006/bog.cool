#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void settings_enter(void);

/* Returns false when user closes settings (DONE button / swipe up / PWR) */
bool settings_tick(float dt, const bog_input_t *in);
void settings_render(gfx_ctx_t *g);

#ifdef __cplusplus
}
#endif
