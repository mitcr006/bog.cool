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
    int battery_pct;          /* 0..100, or -1 if no battery */
    bool battery_present;
    bool vbus_present;
    bool charging;
    bool charge_done;
    bool plugged_charging;    /* battery present + plugged in / charging */
    bool low_battery;         /* <= 20% and not plugged in */
    bool low_batt_5;          /* <= 5% and not plugged in */
    bool low_batt_5_chirp;    /* one-shot true once per charge cycle when crossing <= 5% */
    bool crit_shutdown_active;/* <= 2% clean goodbye sequence in progress */
    float crit_shutdown_rem_s;
    pwr_sleep_state_t sleep_state;
    bool just_woke;
    bool just_charged_full;
    bool low_batt_notify;     /* one-shot true once per charge cycle when crossing <= 20% */
} bog_power_status_t;

void power_init(void);
void power_tick(float dt, bool any_activity, bool face_down);
void power_poll_pok(float dt);
bool power_consume_pok_short_press(void);
const bog_power_status_t *power_get_status(void);
void power_wake_now(void);
void power_set_find_active(bool active);
void power_shutdown_now(void);
void power_dump_axp_regs(void);
uint32_t power_get_current_day(void);
void power_sync_rtc_from_system(void);

/* Thread-safe brightness setter (queued to Core 0 SPI presenter task) */
void display_request_brightness(int pct);

#ifdef __cplusplus
}
#endif
