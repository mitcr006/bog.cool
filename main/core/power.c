#include "core/power.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/display_hw.h"
#include "audio/audio_engine.h"
#include "bsp/esp-bsp.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_sleep.h"
#include "esp_timer.h"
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
#define AXP_REG_BATFET_CTRL  0x12
#define AXP_REG_PWROFF_EN    0x22
#define AXP_REG_KEY_TIMING   0x27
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
static float s_irq_poll_t = 0.0f;
static bool s_pok_pressed = false;
static bool s_pok_down = false;
static bool s_pok_long_fired = false;
static bool s_pok_fired_for_press = false;
static int64_t s_pok_down_us = 0;
static int64_t s_pok_last_fire_us = 0;
static bool s_full_notified = false;
static bool s_low20_notified_cycle = false;
static bool s_low5_chirped_cycle = false;
static int  s_crit_confirm_polls = 0;
static volatile bool s_find_active = false;
static uint32_t s_axp_err_cnt = 0;

static bool axp_read(uint8_t reg, uint8_t *val)
{
    if (!s_axp) return false;
    esp_err_t err = i2c_master_transmit_receive(s_axp, &reg, 1, val, 1, 20);
    if (err != ESP_OK) {
        s_axp_err_cnt++;
        ESP_LOGW(TAG, "axp_read(0x%02X) err=%s (cnt=%lu)", reg, esp_err_to_name(err), (unsigned long)s_axp_err_cnt);
        return false;
    }
    return true;
}

static bool axp_write(uint8_t reg, uint8_t val)
{
    if (!s_axp) return false;
    uint8_t buf[2] = { reg, val };
    esp_err_t err = i2c_master_transmit(s_axp, buf, 2, 20);
    if (err != ESP_OK) {
        s_axp_err_cnt++;
        ESP_LOGW(TAG, "axp_write(0x%02X=0x%02X) err=%s (cnt=%lu)", reg, val, esp_err_to_name(err), (unsigned long)s_axp_err_cnt);
        return false;
    }
    return true;
}

/* AXP2101 IRQ_STAT1 (0x49) / IRQ_EN1 (0x41) Power Key bits:
 *   bit 0 (0x01): PKEY_POS_IRQ   - rising edge (button released)
 *   bit 1 (0x02): PKEY_NEG_IRQ   - falling edge (button pressed down)
 *   bit 2 (0x04): PKEY_LONG_IRQ  - held >= IRQLEVEL (1.5 s)
 *   bit 3 (0x08): PKEY_SHORT_IRQ - held ONLEVEL (128 ms) <= T < IRQLEVEL (1.5 s)
 *
 * Handling NEG/POS edges alongside SHORT/LONG catches crisp quick clicks (< 128 ms)
 * that AXP2101's ONLEVEL floor otherwise drops silently, while never double-firing
 * and never triggering on a long-press / power-off release. */
#define AXP_IRQ1_PKEY_POS   (1U << 0)
#define AXP_IRQ1_PKEY_NEG   (1U << 1)
#define AXP_IRQ1_PKEY_LONG  (1U << 2)
#define AXP_IRQ1_PKEY_SHORT (1U << 3)
#define AXP_IRQ1_PKEY_MASK  (AXP_IRQ1_PKEY_POS | AXP_IRQ1_PKEY_NEG | AXP_IRQ1_PKEY_LONG | AXP_IRQ1_PKEY_SHORT)

static void fire_pok_short_press(int64_t now_us, const char *src, uint8_t irq1)
{
    if (s_pok_last_fire_us > 0 && (now_us - s_pok_last_fire_us) < 150000LL) {
        return; /* 150 ms dedup guard against SHORT+POS split across polls or bounce */
    }
    s_pok_pressed = true;
    s_pok_fired_for_press = true;
    s_pok_last_fire_us = now_us;
    ESP_LOGI(TAG, "POK press (%s, irq1=0x%02X)", src, irq1);
}

static void process_axp_irq1(uint8_t irq1)
{
    int64_t now_us = esp_timer_get_time();

    bool neg_edge = (irq1 & AXP_IRQ1_PKEY_NEG) != 0;
    bool pos_edge = (irq1 & AXP_IRQ1_PKEY_POS) != 0;
    bool is_long  = (irq1 & AXP_IRQ1_PKEY_LONG) != 0;
    bool is_short = (irq1 & AXP_IRQ1_PKEY_SHORT) != 0;

    if (neg_edge) {
        s_pok_down = true;
        s_pok_down_us = now_us;
        s_pok_long_fired = false;
        s_pok_fired_for_press = false;
    }
    if (is_long) {
        s_pok_long_fired = true;
    }
    if (is_short) {
        fire_pok_short_press(now_us, "short", irq1);
        s_pok_down = false;
    } else if (pos_edge) {
        bool valid_quick_tap = s_pok_down && !s_pok_long_fired && !s_pok_fired_for_press &&
                               ((now_us - s_pok_down_us) < 1300000LL);
        if (valid_quick_tap) {
            fire_pok_short_press(now_us, "quick_edge", irq1);
        }
        s_pok_down = false;
        s_pok_long_fired = false;
        s_pok_fired_for_press = false;
    } else if (s_pok_down && (now_us - s_pok_down_us) > 8000000LL) {
        /* Failsafe reset if a release edge was ever missed */
        s_pok_down = false;
        s_pok_long_fired = false;
        s_pok_fired_for_press = false;
    }
}

static bool poll_axp_irq(void)
{
    if (!s_axp) return false;
    if (!hw_i2c_lock(15)) {
        ESP_LOGW(TAG, "poll_axp_irq I2C lock timeout");
        return false;
    }
    uint8_t irq1 = 0;
    bool ok = axp_read(AXP_REG_IRQ_STAT1, &irq1);
    if (ok && irq1) {
        axp_write(AXP_REG_IRQ_STAT1, irq1);
    }
    hw_i2c_unlock();

    if (ok && irq1) {
        process_axp_irq1(irq1);
    }
    return ok;
}

static void poll_axp(void)
{
    if (!s_axp) return;
    /* Serialize with CST9217 touch & QMI8658 IMU on the shared I2C bus */
    if (!hw_i2c_lock(15)) {
        ESP_LOGW(TAG, "poll_axp I2C lock timeout");
        return;
    }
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
    bool got_irq = axp_read(AXP_REG_IRQ_STAT1, &irq1);
    if (got_irq && irq1) {
        axp_write(AXP_REG_IRQ_STAT1, irq1);
    }
    hw_i2c_unlock();

    if (got_irq && irq1) {
        process_axp_irq1(irq1);
    }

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
            /* Configure AXP2101 for true low-drain hardware power-off + responsive short-press IRQ:
             * - REG 0x10: internal off-discharge (bit 5) + PWRON shuts PMIC (bit 2)
             * - REG 0x12: clear bit 3 (BATFET_CTRL) so BATFET opens during power-off on battery,
             *             disconnecting VSYS from VBAT (<20-40 uA off-current instead of feeding VSYS loads)
             * - REG 0x22: enable PWRON > OFFLEVEL shutdown (bit 1) + PowerOFF mode (bit 0 = 0, not restart)
             * - REG 0x27: keep ONLEVEL[1:0]=00 (128 ms)! On AXP2101, PKEY_SHORT_IRQ (REG 0x49 bit 3)
             *             only triggers for ONLEVEL <= T_press < IRQLEVEL, so setting ONLEVEL=1.0s
             *             causes all normal quick button clicks (<1s) to be ignored by hardware!
             * - REG 0x41: ensure PKEY_SHORT_IRQ_EN (bit 3) is enabled. */
            uint8_t v = 0;
            if (axp_read(AXP_REG_COMMON_CFG, &v)) {
                axp_write(AXP_REG_COMMON_CFG, (uint8_t)(v | 0x24));
            }
            if (axp_read(AXP_REG_BATFET_CTRL, &v)) {
                axp_write(AXP_REG_BATFET_CTRL, (uint8_t)(v & ~0x08));
            }
            if (axp_read(AXP_REG_PWROFF_EN, &v)) {
                axp_write(AXP_REG_PWROFF_EN, (uint8_t)((v | 0x06) & ~0x01));
            }
            if (axp_read(AXP_REG_KEY_TIMING, &v)) {
                /* Preserve IRQLEVEL[5:4] (1.5s) & OFFLEVEL[3:2] (4s), set ONLEVEL[1:0]=00 (128ms) */
                axp_write(AXP_REG_KEY_TIMING, (uint8_t)(v & 0xFC));
            }
            if (axp_read(AXP_REG_IRQ_EN1, &v)) {
                /* Enable POS, NEG, LONG, and SHORT POK IRQs (bits 0..3) so fast taps (<128ms)
                 * as well as standard short presses (128ms..1.5s) are all reliably detected. */
                axp_write(AXP_REG_IRQ_EN1, (uint8_t)(v | AXP_IRQ1_PKEY_MASK));
            }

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
            power_dump_axp_regs();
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
    gpio_set_level(BSP_POWER_AMP_IO, 0);
    display_request_brightness(0);
    vTaskDelay(pdMS_TO_TICKS(80));
    display_hw_set_panel_sleep(true);
    vTaskDelay(pdMS_TO_TICKS(40));

    if (s_axp && hw_i2c_lock(50)) {
        uint8_t bf = 0;
        if (axp_read(AXP_REG_BATFET_CTRL, &bf)) {
            axp_write(AXP_REG_BATFET_CTRL, (uint8_t)(bf & ~0x08)); /* Open BATFET on power-off */
        }
        uint8_t cfg = 0;
        if (axp_read(AXP_REG_COMMON_CFG, &cfg)) {
            axp_write(AXP_REG_COMMON_CFG, (uint8_t)(cfg | 0x21)); /* Off-discharge + AXP2101 software power off */
        }
        hw_i2c_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(150));
    /* Safe fallback if PMIC power-off is held up (e.g. VBUS attached) */
    esp_deep_sleep_start();
}

void power_poll_pok(float dt)
{
    s_irq_poll_t += dt;
    if (s_irq_poll_t >= 0.03f) {
        if (poll_axp_irq()) {
            s_irq_poll_t = 0.0f;
        }
        /* If lock timed out or I2C errored, leave s_irq_poll_t >= 0.03f to retry immediately next frame */
    }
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
        s_irq_poll_t = 0.0f;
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

void power_dump_axp_regs(void)
{
    if (!s_axp || !hw_i2c_lock(50)) {
        printf("AXP_DUMP unavailable\n");
        return;
    }
    static const uint8_t regs[] = {
        0x00, 0x01, 0x03,
        0x10, 0x12, 0x18,
        0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
        0x30, 0x34, 0x35, 0x38, 0x39, 0x3A, 0x3B,
        0x40, 0x41, 0x42,
        0x68, 0x69,
        0x80, 0x90, 0x91, 0xA4
    };
    uint8_t vals[sizeof(regs)];
    memset(vals, 0xFF, sizeof(vals));
    for (size_t i = 0; i < sizeof(regs); i++) {
        axp_read(regs[i], &vals[i]);
    }
    hw_i2c_unlock();

    printf("AXP_DUMP:");
    for (size_t i = 0; i < sizeof(regs); i++) {
        printf(" %02X=%02X", regs[i], vals[i]);
    }
    printf("\n");
    ESP_LOGI(TAG, "AXP CFG: 10=%02X 12=%02X 20=%02X 21=%02X 22=%02X 26=%02X 27=%02X 30=%02X 80=%02X 90=%02X 91=%02X A4=%02X",
             vals[3], vals[4], vals[6], vals[7], vals[8], vals[12], vals[13], vals[14],
             vals[26], vals[27], vals[28], vals[29]);
}
