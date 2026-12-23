#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GRID_ACT_NONE = 0,
    GRID_ACT_CLOSE_PREV,     /* BOOT short-press: return to previous screen */
    GRID_ACT_CLOSE_FACE,     /* Face bubble launched or 20s idle timeout */
    GRID_ACT_LAUNCH_FIDGET,  /* Launch canonical fidget ID in out_id */
    GRID_ACT_OPEN_SETTINGS   /* Settings bubble launched */
} grid_action_t;

void bubble_grid_open(bool wait_touch_release);
void bubble_grid_close(void);
void bubble_grid_invalidate(void); /* rebuild sprites if Studio edits fidgets while open */

grid_action_t bubble_grid_tick(float dt, const bog_input_t *in, int *out_fidget_id);
void bubble_grid_render(gfx_ctx_t *g);

#ifdef __cplusplus
}
#endif
