#include "core/power.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/display_hw.h"
#include "audio/audio_engine.h"
#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_sleep.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <sys/time.h>
#include <time.h>
#include <string.h>

static const char *TAG = "bog_power";

#define AXP2101_ADDR         0x34
#define PCF85063_ADDR        0x51
#define PCF_REG_SECONDS      0x04
#define AXP_REG_STATUS1      0x00
#define AXP_REG_STATUS2      0x01
#define AXP_REG_COMMON_CFG   0x10
#define AXP_REG_ADC_CTRL     0x30
#define AXP_REG_IRQ_EN1      0x41
#define AXP_REG_IRQ_STAT0    0x48
#define AXP_REG_IRQ_STAT1    0x49
#define AXP_REG_IRQ_STAT2    0x4A
#define AXP_REG_BAT_PCT      0xA4

#define IDLE_DIM_SEC         90.0f
#define IDLE_OFF_SEC         300.0f
#define CRIT_GOODBYE_SEC     3.5f

static i2c_master_dev_handle_t s_axp = NULL;
static i2c_master_dev_handle_t s_rtc = NULL;
static bog_power_status_t s_st;
static float s_idle_s = 0.0f;
static float s_poll_t = 0.0f;
static bool s_pok_pressed = false;
static bool s_full_notified = false;
static bool s_low20_notified_cycle = false;
static bool s_low5_chirped_cycle = false;
static int  s_crit_confirm_polls = 0;
static volatile bool s_find_active = false;

static bool axp_read(uint8_t reg, uint8_t *val)
{
    if (!s_axp) return false;
    return i2c_master_transmit_receive(s_axp, &reg, 1, val, 1, 20) == ESP_OK;
}

static bool axp_write(uint8_t reg, uint8_t val)
{
    if (!s_axp) return false;
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_axp, buf, 2, 20) == ESP_OK;
}

static void poll_axp(void)
{
    if (!s_axp) return;
    /* Serialize with CST9217 touch & QMI8658 IMU on the shared I2C bus */
    if (!hw_i2c_lock(15)) return;
    uint8_t st1 = 0, st2 = 0, pct = 0, irq1 = 0;

    if (axp_read(AXP_REG_STATUS1, &st1)) {
        s_st.vbus_present    = ((st1 >> 5) & 1) != 0;
        s_st.battery_present = ((st1 >> 3) & 1) != 0;
    }
    if (axp_read(AXP_REG_STATUS2, &st2)) {
        uint8_t chg_dir = (st2 >> 5) & 0x03;
        uint8_t chg_st  = st2 & 0x07;
        s_st.charging    = (chg_dir == 0x01);
        s_st.charge_done = (chg_st == 0x04) || (s_st.vbus_present && !s_st.charging && s_st.battery_pct >= 99);
    }
    if (axp_read(AXP_REG_BAT_PCT, &pct)) {
        if (pct <= 100) s_st.battery_pct = (int)pct;
    }
    if (axp_read(AXP_REG_IRQ_STAT1, &irq1)) {
        if (irq1 & (1 << 3)) { /* POK short press */
            s_pok_pressed = true;
        }
        if (irq1) axp_write(AXP_REG_IRQ_STAT1, irq1);
    }
    hw_i2c_unlock();

    s_st.plugged_charging = s_st.battery_present && (s_st.charging || s_st.vbus_present);
    bool discharging_batt = s_st.battery_present && !s_st.plugged_charging && s_st.battery_pct >= 0;
    s_st.low_battery = discharging_batt && (s_st.battery_pct <= 20);
    s_st.low_batt_5  = discharging_batt && (s_st.battery_pct <= 5);

    if (s_st.plugged_charging) {
        /* Reset per-charge-cycle threshold latches & cancel any pending low-batt shutdown */
        s_low20_notified_cycle = false;
        s_low5_chirped_cycle   = false;
        s_crit_confirm_polls   = 0;
        s_st.crit_shutdown_active = false;
        s_st.crit_shutdown_rem_s  = 0.0f;
    } else if (discharging_batt && s_st.battery_pct <= 2) {
        if (!s_st.crit_shutdown_active) {
            if (++s_crit_confirm_polls >= 2) {
                s_st.crit_shutdown_active = true;
                s_st.crit_shutdown_rem_s  = CRIT_GOODBYE_SEC;
                ESP_LOGW(TAG, "Critical battery (%d%%) — starting clean goodbye shutdown", s_st.battery_pct);
            }
        }
    } else {
        s_crit_confirm_polls = 0;
    }

    if (s_st.charge_done && !s_full_notified) {
        s_st.just_charged_full = true;
        s_full_notified = true;
    } else if (!s_st.vbus_present) {
        s_full_notified = false;
    }
}

static uint8_t bcd2dec(uint8_t b) { return (uint8_t)(((b >> 4) * 10) + (b & 0x0F)); }
static uint8_t dec2bcd(uint8_t d) { return (uint8_t)(((d / 10) << 4) | (d % 10)); }

static void rtc_load_system_time(void)
{
    if (!s_rtc || !hw_i2c_lock(25)) return;
    uint8_t reg = PCF_REG_SECONDS;
    uint8_t b[7] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_rtc, &reg, 1, b, 7, 25);
    hw_i2c_unlock();
    if (err != ESP_OK || (b[0] & 0x80)) {
        /* Oscillator stop flag set or RTC not responding -> ignore */
        return;
    }
    struct tm t = {0};
    t.tm_sec  = bcd2dec(b[0] & 0x7F);
    t.tm_min  = bcd2dec(b[1] & 0x7F);
    t.tm_hour = bcd2dec(b[2] & 0x3F);
    t.tm_mday = bcd2dec(b[3] & 0x3F);
    t.tm_wday = b[4] & 0x07;
    t.tm_mon  = (int)bcd2dec(b[5] & 0x1F) - 1;
    t.tm_year = (int)bcd2dec(b[6]) + 100; /* 2000 + YY -> years since 1900 */
    if (t.tm_year >= 123 && t.tm_year <= 199 && t.tm_mon >= 0 && t.tm_mon <= 11 &&
        t.tm_mday >= 1 && t.tm_mday <= 31) {
        time_t epoch = mktime(&t);
        if (epoch >= 1700000000) {
            struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
            settimeofday(&tv, NULL);
            ESP_LOGI(TAG, "Loaded calendar date from PCF85063 RTC (%04d-%02d-%02d)",
                     t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
        }
    }
}

void power_sync_rtc_from_system(void)
{
    if (!s_rtc) return;
    time_t now = time(NULL);
    if (now < 1700000000) return;
    struct tm t = {0};
    gmtime_r(&now, &t);
    if (t.tm_year < 100 || t.tm_year > 199) return;
    uint8_t buf[8] = {
        PCF_REG_SECONDS,
        dec2bcd((uint8_t)t.tm_sec),
        dec2bcd((uint8_t)t.tm_min),
        dec2bcd((uint8_t)t.tm_hour),
        dec2bcd((uint8_t)t.tm_mday),
        (uint8_t)(t.tm_wday & 0x07),
        dec2bcd((uint8_t)(t.tm_mon + 1)),
        dec2bcd((uint8_t)(t.tm_year - 100)),
    };
    if (hw_i2c_lock(25)) {
        i2c_master_transmit(s_rtc, buf, sizeof(buf), 25);
        hw_i2c_unlock();
    }
}

uint32_t power_get_current_day(void)
{
    time_t now = time(NULL);
    if (now >= 1700000000) {
        return (uint32_t)(now / 86400);
    }
    /* Offline fallback before first SNTP/RTC sync: credit Day 1 once */
    if (storage_get()->last_used_day == 0) {
        return 1U;
    }
    return storage_get()->last_used_day;
}

void power_init(void)
{
    memset(&s_st, 0, sizeof(s_st));
    s_st.battery_pct = 100;
    s_st.sleep_state = PWR_ACTIVE;

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus) {
        i2c_device_config_t cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = AXP2101_ADDR,
            .scl_speed_hz = 400000,
        };
        if (i2c_master_bus_add_device(bus, &cfg, &s_axp) == ESP_OK) {
            /* Enable battery ADC & clear pending IRQs */
            uint8_t adc = 0;
            if (axp_read(AXP_REG_ADC_CTRL, &adc)) {
                axp_write(AXP_REG_ADC_CTRL, adc | 0x01);
            }
            axp_write(AXP_REG_IRQ_STAT0, 0xFF);
            axp_write(AXP_REG_IRQ_STAT1, 0xFF);
            axp_write(AXP_REG_IRQ_STAT2, 0xFF);
            poll_axp();
            ESP_LOGI(TAG, "AXP2101 ready: batt=%d%% present=%d vbus=%d chg=%d",
                     s_st.battery_pct, s_st.battery_present, s_st.vbus_present, s_st.charging);
        } else {
            ESP_LOGW(TAG, "AXP2101 attach failed");
        }

        i2c_device_config_t rcfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = PCF85063_ADDR,
            .scl_speed_hz = 400000,
        };
        if (i2c_master_bus_add_device(bus, &rcfg, &s_rtc) == ESP_OK) {
            rtc_load_system_time();
        }
    }
}

void power_wake_now(void)
{
    bool was_sleeping = (s_st.sleep_state != PWR_ACTIVE);
    s_idle_s = 0.0f;
    if (was_sleeping) {
        s_st.sleep_state = PWR_ACTIVE;
        s_st.just_woke = true;
        display_request_brightness(s_find_active ? 100 : storage_get()->brightness);
        ESP_LOGI(TAG, "Woke from sleep (bright=%u%%)", s_find_active ? 100 : storage_get()->brightness);
    }
}

void power_set_find_active(bool active)
{
    s_find_active = active;
    if (active) {
        power_wake_now();
        display_request_brightness(100);
    } else {
        display_request_brightness(storage_get()->brightness);
    }
}

void power_shutdown_now(void)
{
    ESP_LOGW(TAG, "Executing clean low-battery shutdown");
    storage_flush_stats();
    haptics_stop();
    audio_set_muted(true);
    display_request_brightness(0);
    vTaskDelay(pdMS_TO_TICKS(100));

    if (s_axp && hw_i2c_lock(50)) {
        uint8_t cfg = 0;
        if (axp_read(AXP_REG_COMMON_CFG, &cfg)) {
            axp_write(AXP_REG_COMMON_CFG, cfg | 0x01); /* AXP2101 software power off */
        }
        hw_i2c_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(150));
    /* Safe fallback if PMIC power-off is held up */
    esp_deep_sleep_start();
}

void power_tick(float dt, bool any_activity, bool face_down)
{
    s_st.just_woke = false;
    s_st.just_charged_full = false;
    s_st.low_batt_notify = false;
    s_st.low_batt_5_chirp = false;

    s_poll_t += dt;
    if (s_poll_t >= 0.5f) {
        s_poll_t = 0.0f;
        poll_axp();
    }

    const bog_config_t *cfg = storage_get();
    float dim_sec = (cfg->sleep_mode == 1) ? 180.0f : IDLE_DIM_SEC;
    float off_sec = (cfg->sleep_mode == 1) ? 600.0f : IDLE_OFF_SEC;

    if (s_st.crit_shutdown_active) {
        /* Keep screen dimly visible for the brief goodbye Zzz before powering off */
        if (s_st.sleep_state == PWR_DISPLAY_OFF) {
            s_st.sleep_state = PWR_ACTIVE;
            display_request_brightness(cfg->brightness < 40 ? cfg->brightness : 40);
        }
        s_st.crit_shutdown_rem_s -= dt;
        if (s_st.crit_shutdown_rem_s <= 0.0f) {
            s_st.crit_shutdown_rem_s = 0.0f;
            power_shutdown_now();
            return;
        }
    } else if (s_find_active || any_activity || s_pok_pressed || cfg->sleep_mode == 2) {
        power_wake_now();
    } else {
        s_idle_s += dt;
        if (s_idle_s >= off_sec && s_st.sleep_state != PWR_DISPLAY_OFF) {
            s_st.sleep_state = PWR_DISPLAY_OFF;
            display_request_brightness(0);
            haptics_stop();
            ESP_LOGI(TAG, "Idle -> display off");
        } else if (s_idle_s >= dim_sec && s_st.sleep_state == PWR_ACTIVE) {
            s_st.sleep_state = PWR_DIM_SLEEPY;
            int dim = cfg->brightness < 15 ? cfg->brightness : 15;
            display_request_brightness(dim);
            haptics_stop();
            ESP_LOGI(TAG, "Idle -> dim sleepy (%d%%)", dim);
        }
    }

    if (s_st.battery_present && !s_st.plugged_charging && s_st.battery_pct >= 0 && s_st.battery_pct < 10) {
        haptics_stop();
    }

    if (s_st.low_battery && !s_low20_notified_cycle && s_st.sleep_state != PWR_DISPLAY_OFF) {
        s_st.low_batt_notify = true;
        s_low20_notified_cycle = true;
    }
    if (s_st.low_batt_5 && !s_low5_chirped_cycle && s_st.sleep_state != PWR_DISPLAY_OFF) {
        s_st.low_batt_5_chirp = true;
        s_low5_chirped_cycle = true;
    }

    /* Auto-mute when manually muted, display sleeping, or face-down (ignore face-down during Find-my-Bog) */
    bool mute = cfg->muted ||
                (s_st.sleep_state == PWR_DISPLAY_OFF) ||
                (!s_find_active && face_down);
    audio_set_muted(mute);
}

bool power_consume_pok_short_press(void)
{
    bool v = s_pok_pressed;
    s_pok_pressed = false;
    return v;
}

const bog_power_status_t *power_get_status(void)
{
    return &s_st;
}
