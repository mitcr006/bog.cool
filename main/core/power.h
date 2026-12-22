#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PWR_ACTIVE = 0,
    PWR_DIM_SLEEPY,  /* idle >= 90 s: 15% brightness + sleepy face */
    PWR_DISPLAY_OFF  /* idle >= 300 s: display off + audio muted */
} pwr_sleep_state_t;

typedef struct {
    int battery_pct;        /* 0..100, or -1 if no battery */
    bool battery_present;
    bool vbus_present;
    bool charging;
    bool charge_done;
    bool low_battery;       /* < 15% and not charging */
    pwr_sleep_state_t sleep_state;
    bool just_woke;
    bool just_charged_full;
    bool low_batt_notify;   /* true once per wake when < 15% */
} bog_power_status_t;

void power_init(void);
void power_tick(float dt, bool any_activity, bool face_down);
bool power_consume_pok_short_press(void);
const bog_power_status_t *power_get_status(void);
void power_wake_now(void);

/* Thread-safe brightness setter (queued to Core 0 SPI presenter task) */
void display_request_brightness(int pct);

#ifdef __cplusplus
}
#endif
