#include "core/power.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/display_hw.h"
#include "audio/audio_engine.h"
#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "bog_power";

#define AXP2101_ADDR         0x34
#define AXP_REG_STATUS1      0x00
#define AXP_REG_STATUS2      0x01
#define AXP_REG_ADC_CTRL     0x30
#define AXP_REG_IRQ_EN1      0x41
#define AXP_REG_IRQ_STAT0    0x48
#define AXP_REG_IRQ_STAT1    0x49
#define AXP_REG_IRQ_STAT2    0x4A
#define AXP_REG_BAT_PCT      0xA4

#define IDLE_DIM_SEC         90.0f
#define IDLE_OFF_SEC         300.0f

static i2c_master_dev_handle_t s_axp = NULL;
static bog_power_status_t s_st;
static float s_idle_s = 0.0f;
static float s_poll_t = 0.0f;
static bool s_pok_pressed = false;
static bool s_full_notified = false;
static bool s_low_notified_this_wake = false;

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

    s_st.low_battery = s_st.battery_present && !s_st.charging && (s_st.battery_pct >= 0 && s_st.battery_pct < 15);
    if (s_st.charge_done && !s_full_notified) {
        s_st.just_charged_full = true;
        s_full_notified = true;
    } else if (!s_st.vbus_present) {
        s_full_notified = false;
    }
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
    }
}

void power_wake_now(void)
{
    bool was_sleeping = (s_st.sleep_state != PWR_ACTIVE);
    s_idle_s = 0.0f;
    if (was_sleeping) {
        s_st.sleep_state = PWR_ACTIVE;
        s_st.just_woke = true;
        s_low_notified_this_wake = false;
        display_request_brightness(storage_get()->brightness);
        ESP_LOGI(TAG, "Woke from sleep (bright=%u%%)", storage_get()->brightness);
    }
}

void power_tick(float dt, bool any_activity, bool face_down)
{
    s_st.just_woke = false;
    s_st.just_charged_full = false;
    s_st.low_batt_notify = false;

    s_poll_t += dt;
    if (s_poll_t >= 0.5f) {
        s_poll_t = 0.0f;
        poll_axp();
    }

    const bog_config_t *cfg = storage_get();
    float dim_sec = (cfg->sleep_mode == 1) ? 180.0f : IDLE_DIM_SEC;
    float off_sec = (cfg->sleep_mode == 1) ? 600.0f : IDLE_OFF_SEC;

    if (any_activity || s_pok_pressed || cfg->sleep_mode == 2) {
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

    if (s_st.battery_present && !s_st.charging && s_st.battery_pct >= 0 && s_st.battery_pct < 10) {
        haptics_stop();
    }

    if (s_st.low_battery && !s_low_notified_this_wake && s_st.sleep_state == PWR_ACTIVE) {
        s_st.low_batt_notify = true;
        s_low_notified_this_wake = true;
    }

    /* Auto-mute when manually muted, face-down, or display sleeping */
    audio_set_muted(cfg->muted || face_down || s_st.sleep_state == PWR_DISPLAY_OFF);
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
