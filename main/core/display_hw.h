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

#ifdef __cplusplus
}
#endif
