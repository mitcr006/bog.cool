#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t display_hw_init(void);

void display_hw_blit_full(const uint16_t *fb);

void display_hw_set_brightness(int pct);
void display_hw_set_panel_sleep(bool sleep);
bool hw_i2c_lock(uint32_t timeout_ms);
void hw_i2c_unlock(void);

bool display_hw_read_touch(float *out_x, float *out_y);

uint32_t display_hw_get_te_count(void);
uint32_t display_hw_get_te_timeout_count(void);

typedef struct {
    uint32_t te_count;
    uint32_t te_timeouts;
    uint32_t blit_count;
    uint32_t blit_min_us;
    uint32_t blit_max_us;
    uint64_t blit_sum_us;
    uint32_t wait_max_us;
    uint64_t wait_sum_us;
} display_hw_diag_t;

void display_hw_consume_diag(display_hw_diag_t *out);

#ifdef __cplusplus
}
#endif
