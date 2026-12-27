#include "core/input.h"
#include "core/power.h"
#include "core/display_hw.h"
#include "core/gfx.h"
#include "bsp/esp-bsp.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <math.h>
#include <string.h>

#ifdef M_PI
#undef M_PI
#endif
#include "qmi8658.h"

static const char *TAG = "bog_input";

#define BOOT_GPIO GPIO_NUM_0

static qmi8658_dev_t s_imu;
static bool s_imu_ok = false;

/* Touch tracking */
static bool s_prev_down = false;
static float s_prev_x = GFX_CX, s_prev_y = GFX_CY;
static float s_start_x = GFX_CX, s_start_y = GFX_CY;
static float s_hold_s = 0.0f;
static float s_max_dist = 0.0f;
static float s_vx = 0.0f, s_vy = 0.0f;
static float s_last_tap_age = 10.0f;
static float s_last_tap_x = 0.0f, s_last_tap_y = 0.0f;

/* IMU filtering & shake */
static float s_tilt_x = 0.0f, s_tilt_y = 0.0f;
static float s_prev_mag = 9.81f;
static float s_shake_cooldown = 0.0f;
static float s_shake_energy = 0.0f;
static float s_imu_timer = 0.0f;
static float s_ax = 0.0f, s_ay = 0.0f, s_az = 9.81f;

/* BOOT button (GPIO0) debouncer + single/double/long pattern detector */
#define BOOT_DEBOUNCE_MS    30LL
#define BOOT_DOUBLE_WIN_MS  350LL
#define BOOT_LONG_HOLD_MS   600LL

static bool    s_boot_raw_prev = false;
static int64_t s_boot_raw_change_ms = 0;
static bool    s_boot_stable = false;
static bool    s_boot_ignore_until_up = false;
static bool    s_boot_suppressed = false;
static int64_t s_boot_press_ms = 0;
static bool    s_boot_long_fired = false;
static bool    s_boot_pending_single = false;
static int64_t s_boot_pending_since_ms = 0;
static bool    s_boot_in_second_press = false;

void input_suppress_boot_press(void)
{
    s_boot_suppressed = true;
    s_boot_long_fired = true;
    s_boot_pending_single = false;
    s_boot_in_second_press = false;
}

void input_init(void)
{
    /* BOOT button (GPIO0, active low) */
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOOT_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    int64_t now_ms = esp_timer_get_time() / 1000LL;
    bool initial_down = (gpio_get_level(BOOT_GPIO) == 0);
    s_boot_raw_prev = initial_down;
    s_boot_stable = initial_down;
    s_boot_raw_change_ms = now_ms;
    s_boot_ignore_until_up = initial_down;
    s_boot_suppressed = false;
    s_boot_long_fired = false;
    s_boot_pending_single = false;
    s_boot_in_second_press = false;

    /* QMI8658 IMU on shared I2C bus (0x6B) */
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus && qmi8658_init(&s_imu, bus, QMI8658_ADDRESS_HIGH) == ESP_OK) {
        qmi8658_set_accel_range(&s_imu, QMI8658_ACCEL_RANGE_8G);
        qmi8658_set_accel_odr(&s_imu, QMI8658_ACCEL_ODR_250HZ);
        qmi8658_set_accel_unit_mps2(&s_imu, true);
        s_imu_ok = true;
        ESP_LOGI(TAG, "QMI8658 IMU initialized");
    } else {
        ESP_LOGW(TAG, "QMI8658 IMU not detected");
    }
}

void input_poll(float dt, bog_input_t *out)
{
    memset(out, 0, sizeof(*out));
    if (dt < 0.001f) dt = 0.016f;
    s_last_tap_age += dt;
    if (s_shake_cooldown > 0.0f) s_shake_cooldown -= dt;

    /* 1. Poll CST9217 touch + QMI8658 IMU serialized under shared I2C mutex */
    float tx = s_prev_x, ty = s_prev_y;
    bool down = display_hw_read_touch(&tx, &ty);

    s_imu_timer += dt;
    bool want_imu = (s_imu_ok && s_imu_timer >= 0.020f);
    qmi8658_data_t imu_d;
    bool got_imu = false;
    if (want_imu && hw_i2c_lock(15)) {
        s_imu_timer = 0.0f;
        got_imu = (qmi8658_read_sensor_data(&s_imu, &imu_d) == ESP_OK);
        hw_i2c_unlock();
    }

    if (tx < 0.0f) tx = 0.0f;
    if (tx >= GFX_W) tx = GFX_W - 1.0f;
    if (ty < 0.0f) ty = 0.0f;
    if (ty >= GFX_H) ty = GFX_H - 1.0f;

    out->touch_down = down;
    out->touch_just_pressed  = (down && !s_prev_down);
    out->touch_just_released = (!down && s_prev_down);
    out->touch_x = down ? tx : s_prev_x;
    out->touch_y = down ? ty : s_prev_y;

    if (out->touch_just_pressed) {
        s_start_x = tx;
        s_start_y = ty;
        s_prev_x  = tx;
        s_prev_y  = ty;
        s_hold_s  = 0.0f;
        s_max_dist = 0.0f;
        s_vx = 0.0f;
        s_vy = 0.0f;
        out->any_activity = true;
    } else if (down) {
        out->touch_dx = tx - s_prev_x;
        out->touch_dy = ty - s_prev_y;
        float ivx = out->touch_dx / dt;
        float ivy = out->touch_dy / dt;
        s_vx = s_vx * 0.55f + ivx * 0.45f;
        s_vy = s_vy * 0.55f + ivy * 0.45f;
        s_prev_x = tx;
        s_prev_y = ty;
        s_hold_s += dt;
        float dist_start = hypotf(tx - s_start_x, ty - s_start_y);
        if (dist_start > s_max_dist) s_max_dist = dist_start;
        out->any_activity = true;
    } else if (out->touch_just_released) {
        float total_dx = s_prev_x - s_start_x;
        float total_dy = s_prev_y - s_start_y;
        float total_dist = hypotf(total_dx, total_dy);

        if (total_dist < 26.0f && s_hold_s < 0.35f) {
            out->tap = true;
            if (s_last_tap_age < 0.36f && hypotf(s_prev_x - s_last_tap_x, s_prev_y - s_last_tap_y) < 75.0f) {
                out->double_tap = true;
                s_last_tap_age = 10.0f;
            } else {
                s_last_tap_age = 0.0f;
                s_last_tap_x = s_prev_x;
                s_last_tap_y = s_prev_y;
            }
        } else if (fabsf(total_dx) > 78.0f && fabsf(total_dx) > fabsf(total_dy) * 1.45f && s_hold_s < 0.55f) {
            if (total_dx < 0.0f) {
                out->swipe_left = true;
                if (s_start_x > GFX_W - 88.0f) out->edge_swipe_left = true;
            } else {
                out->swipe_right = true;
                if (s_start_x < 88.0f) out->edge_swipe_right = true;
            }
        } else if (fabsf(total_dy) > 76.0f && fabsf(total_dy) > fabsf(total_dx) * 1.45f && s_hold_s < 0.55f) {
            if (total_dy > 0.0f) {
                out->swipe_down = true;
            } else {
                out->swipe_up = true;
            }
        }
        out->any_activity = true;
    }

    out->touch_start_x = s_start_x;
    out->touch_start_y = s_start_y;
    out->touch_vx = s_vx;
    out->touch_vy = s_vy;
    out->touch_hold_s = s_hold_s;
    out->touch_max_dist = s_max_dist;
    s_prev_down = down;

    /* 2. Process QMI8658 IMU sample */
    if (got_imu) {
        qmi8658_data_t d = imu_d;
        {
            /* Waveshare 1.75C QMI8658 orientation: +X_chip=screen UP, +Y_chip=screen LEFT, +Z_chip=screen OUT.
             * Proper acceleration (-g) therefore gives: tilt RIGHT -> +d.accelY, tilt DOWN -> +d.accelX. */
            s_ax = d.accelY;
            s_ay = d.accelX;
            s_az = d.accelZ;

            float tx_n = s_ax / 9.81f;
            float ty_n = s_ay / 9.81f;
            if (tx_n < -1.0f) tx_n = -1.0f;
            if (tx_n >  1.0f) tx_n =  1.0f;
            if (ty_n < -1.0f) ty_n = -1.0f;
            if (ty_n >  1.0f) ty_n =  1.0f;
            s_tilt_x = s_tilt_x * 0.80f + tx_n * 0.20f;
            s_tilt_y = s_tilt_y * 0.80f + ty_n * 0.20f;

            float mag = sqrtf(s_ax * s_ax + s_ay * s_ay + s_az * s_az);
            float jerk = fabsf(mag - s_prev_mag);
            s_prev_mag = mag;

            if (jerk > 3.2f) {
                out->pickup_motion = true;
                out->any_activity = true;
            }

            if (jerk > 7.5f || mag > 22.5f) {
                s_shake_energy += 1.0f;
            } else {
                s_shake_energy *= 0.82f;
            }
            if (s_shake_energy >= 2.2f && s_shake_cooldown <= 0.0f) {
                out->shake_event = true;
                out->any_activity = true;
                s_shake_energy = 0.0f;
                s_shake_cooldown = 1.1f;
            }
        }
    }
    out->accel_x = s_ax;
    out->accel_y = s_ay;
    out->accel_z = s_az;
    out->tilt_x  = s_tilt_x;
    out->tilt_y  = s_tilt_y;
    out->face_down = (s_az < -7.6f);

    /* 3. BOOT button (GPIO0): 30 ms debounce + single (350 ms) / double / long (600 ms) detector */
    int64_t now_ms = esp_timer_get_time() / 1000LL;
    bool boot_raw = (gpio_get_level(BOOT_GPIO) == 0);
    if (boot_raw != s_boot_raw_prev) {
        s_boot_raw_prev = boot_raw;
        s_boot_raw_change_ms = now_ms;
    }

    bool boot_pressed_edge = false;
    bool boot_released_edge = false;
    if (boot_raw != s_boot_stable && (now_ms - s_boot_raw_change_ms) >= BOOT_DEBOUNCE_MS) {
        s_boot_stable = boot_raw;
        if (s_boot_stable) {
            boot_pressed_edge = true;
        } else {
            boot_released_edge = true;
        }
    }

    if (s_boot_ignore_until_up) {
        if (!s_boot_stable) {
            s_boot_ignore_until_up = false;
        }
    } else {
        if (boot_pressed_edge) {
            s_boot_suppressed = false;
            s_boot_press_ms = now_ms;
            s_boot_long_fired = false;
            out->boot_down_edge = true;
            out->any_activity = true;
            if (s_boot_pending_single) {
                /* Second press arrived within 350 ms window */
                s_boot_pending_single = false;
                s_boot_in_second_press = true;
            } else {
                s_boot_in_second_press = false;
            }
        }

        if (s_boot_stable) {
            out->boot_held = true;
            out->any_activity = true;
            if (!s_boot_suppressed && !s_boot_long_fired &&
                (now_ms - s_boot_press_ms) >= BOOT_LONG_HOLD_MS) {
                /* Fires immediately on reaching 600 ms, not on release */
                s_boot_long_fired = true;
                s_boot_pending_single = false;
                s_boot_in_second_press = false;
                out->boot_long_press = true;
            }
        } else if (boot_released_edge) {
            out->any_activity = true;
            if (!s_boot_suppressed && !s_boot_long_fired) {
                out->boot_short_press = true; /* legacy mode: immediate short-press release */
                if (s_boot_in_second_press) {
                    s_boot_in_second_press = false;
                    out->boot_double_press = true;
                } else {
                    s_boot_pending_single = true;
                    s_boot_pending_since_ms = now_ms;
                }
            }
            s_boot_suppressed = false;
            s_boot_long_fired = false;
            s_boot_in_second_press = false;
        }

        if (s_boot_pending_single && !s_boot_stable &&
            (now_ms - s_boot_pending_since_ms) >= BOOT_DOUBLE_WIN_MS) {
            s_boot_pending_single = false;
            out->boot_single_press = true;
        }
    }

    /* 4. AXP2101 power key (poll IRQ right before consuming so zero 1-frame lag) */
    power_poll_pok(dt);
    if (power_consume_pok_short_press()) {
        out->power_key_press = true;
        out->any_activity = true;
    }
}
