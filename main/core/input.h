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

    bool boot_short_press;
    bool power_key_press;

    bool any_activity;
} bog_input_t;

void input_init(void);
void input_poll(float dt, bog_input_t *out);

#ifdef __cplusplus
}
#endif
