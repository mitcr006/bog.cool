#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {

    bool touch_down;
    bool touch_just_pressed;
    bool touch_just_released;
    float touch_x;
    float touch_y;
    float touch_start_x;
    float touch_start_y;
    float touch_dx;
    float touch_dy;
    float touch_vx;
    float touch_vy;
    float touch_hold_s;
    float touch_max_dist;    /* peak px distance from touch_start during current press */

    bool tap;
    bool double_tap;
    bool swipe_left;
    bool swipe_right;
    bool swipe_down;
    bool swipe_up;
    bool edge_swipe_left;
    bool edge_swipe_right;

    /* IMU (QMI8658) */
    float accel_x;        /* m/s^2 in screen coords */
    float accel_y;
    float accel_z;
    float tilt_x;         /* normalized -1..+1 smoothed */
    float tilt_y;
    bool shake_event;
    bool face_down;
    bool pickup_motion;

    bool boot_down_edge;     /* debounced press-down edge (instant haptic ack) */
    bool boot_held;          /* debounced bottom button currently held down */
    bool boot_short_press;   /* legacy short release (< 600 ms) */
    bool boot_single_press;  /* single press resolved (no 2nd press within 350 ms) */
    bool boot_double_press;  /* two presses within 350 ms */
    bool boot_long_press;    /* held >= 600 ms (fires at 600 ms, not on release) */
    bool power_key_press;

    bool any_activity;
} bog_input_t;

void input_init(void);
void input_poll(float dt, bog_input_t *out);
void input_suppress_boot_press(void);

#ifdef __cplusplus
}
#endif
