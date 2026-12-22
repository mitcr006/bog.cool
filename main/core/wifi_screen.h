#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void wifi_screen_enter(bool force_setup_view);
/* Returns false when user dismisses (SKIP/DONE/swipe-up/PWR). */
bool wifi_screen_tick(float dt, const bog_input_t *in);
void wifi_screen_render(gfx_ctx_t *g);

#ifdef __cplusplus
}
#endif
