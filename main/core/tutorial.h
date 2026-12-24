#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TUT_ACT_NONE = 0,
    TUT_ACT_DONE,       /* completed tour -> mark device_tour_done = 1 & return to Face */
    TUT_ACT_SKIPPED     /* explicitly skipped -> mark device_tour_done = 1 & return to Face */
} tutorial_action_t;

void tutorial_enter(void);
void tutorial_exit(void);
bool tutorial_is_active(void);
int  tutorial_get_step(void);

tutorial_action_t tutorial_tick(float dt, const bog_input_t *in);
void tutorial_render(gfx_ctx_t *g);

#ifdef __cplusplus
}
#endif
