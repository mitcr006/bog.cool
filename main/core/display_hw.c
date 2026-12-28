#include "core/display_hw.h"
#include "core/gfx.h"
#include "bsp/esp-bsp.h"
#include "bsp/touch.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_touch.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <limits.h>
#include <string.h>

static const char *TAG = "bog_disp";

#define DISPLAY_TE_GPIO   GPIO_NUM_13
#define DISPLAY_X_GAP     0x06
#define DISPLAY_Y_GAP     0x00

/*
 * Pipelined ping-pong internal DMA buffers.
 * 20 rows = 18,640 bytes per buffer (37.3 KB total internal DMA SRAM; falls back
 * to 16 rows if internal heap is tight), leaving ~19 KB free internal DRAM after
 * Wi-Fi + BLE + voice_init(). At 80 MHz QSPI (40 MB/s), each 20-row strip takes
 * ~466 us on the wire, completely hiding PSRAM memcpy jitter and locking blit
 * duration to 11.4-11.6 ms (~5.3 ms margin under the 16.9 ms panel period).
 */
#define STRIP_H_PRIMARY   20
#define STRIP_H_FALLBACK  16
#define STRIP_BYTES_MAX   (GFX_W * STRIP_H_PRIMARY * 2)

static const co5300_lcd_init_cmd_t s_co5300_init_cmds[] = {
    {0x36, (uint8_t[]){0x00}, 1, 0}, /* MADCTL: RGB order */
    {0x3A, (uint8_t[]){0x55}, 1, 0}, /* COLMOD: RGB565 */
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0}, /* TEON: V-blanking tearing effect output */
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0x00}, 1, 0}, /* Start dark until first face frame is in GRAM */
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 120},
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 20},
};

static spi_device_handle_t s_qspi_dev = NULL;
static esp_lcd_touch_handle_t s_tp = NULL;
static uint16_t *s_dma_buf[2] = { NULL, NULL };
static int s_strip_h = STRIP_H_PRIMARY;
static spi_transaction_t s_strip_trans[2];

static SemaphoreHandle_t s_te_sem    = NULL;
static SemaphoreHandle_t s_i2c_mtx   = NULL;
static volatile uint32_t s_te_count  = 0;
static volatile uint32_t s_te_timeouts = 0;

static portMUX_TYPE s_diag_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_diag_blit_count  = 0;
static uint32_t s_diag_blit_min_us = UINT32_MAX;
static uint32_t s_diag_blit_max_us = 0;
static uint64_t s_diag_blit_sum_us = 0;
static uint32_t s_diag_wait_max_us = 0;
static uint64_t s_diag_wait_sum_us = 0;

static void IRAM_ATTR te_isr_handler(void *arg)
{
    (void)arg;
    s_te_count++;
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_te_sem, &hp);
    if (hp) portYIELD_FROM_ISR();
}

/* Send a CO5300 QSPI command (0x02 00 <cmd> 00) + optional 1-bit parameter bytes.
 * Caller must hold the SPI bus (spi_device_acquire_bus) if bus_held is true. */
static esp_err_t qspi_tx_cmd(uint8_t cmd, const void *param, size_t param_len, bool bus_held)
{
    if (!s_qspi_dev) return ESP_ERR_INVALID_STATE;
    esp_err_t ret = ESP_OK;

    if (!bus_held) {
        ret = spi_device_acquire_bus(s_qspi_dev, portMAX_DELAY);
        if (ret != ESP_OK) return ret;
    }

    spi_transaction_t t_cmd;
    memset(&t_cmd, 0, sizeof(t_cmd));
    t_cmd.flags = SPI_TRANS_USE_TXDATA | ((param && param_len) ? SPI_TRANS_CS_KEEP_ACTIVE : 0);
    t_cmd.length = 32;
    t_cmd.tx_data[0] = 0x02;
    t_cmd.tx_data[1] = 0x00;
    t_cmd.tx_data[2] = cmd;
    t_cmd.tx_data[3] = 0x00;
    ret = spi_device_polling_transmit(s_qspi_dev, &t_cmd);

    if (ret == ESP_OK && param && param_len) {
        spi_transaction_t t_param;
        memset(&t_param, 0, sizeof(t_param));
        t_param.length = param_len * 8;
        if (param_len <= 4) {
            t_param.flags = SPI_TRANS_USE_TXDATA;
            memcpy(t_param.tx_data, param, param_len);
        } else {
            t_param.tx_buffer = param;
        }
        ret = spi_device_polling_transmit(s_qspi_dev, &t_param);
    }

    if (!bus_held) {
        spi_device_release_bus(s_qspi_dev);
    }
    return ret;
}

typedef struct {
    SemaphoreHandle_t done;
    esp_err_t err;
} core1_init_ctx_t;

/* Run SPI2 bus + GPIO13 TE ISR registration on Core 1 so QSPI DMA & VSync IRQs
 * are completely isolated from Core 0 Wi-Fi/BLE interrupts. */
static void display_core1_isr_init_task(void *arg)
{
    core1_init_ctx_t *ctx = (core1_init_ctx_t *)arg;

    spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        BSP_LCD_PCLK, BSP_LCD_DATA0, BSP_LCD_DATA1, BSP_LCD_DATA2, BSP_LCD_DATA3,
        STRIP_BYTES_MAX + 64
    );
    buscfg.intr_flags = ESP_INTR_FLAG_IRAM;
    ctx->err = spi_bus_initialize(BSP_LCD_SPI_NUM, &buscfg, SPI_DMA_CH_AUTO);
    if (ctx->err == ESP_OK) {
        gpio_config_t te_io = {
            .pin_bit_mask = (1ULL << DISPLAY_TE_GPIO),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_POSEDGE,
        };
        gpio_config(&te_io);
        esp_err_t isr_err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
        if (isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE) {
            gpio_isr_handler_add(DISPLAY_TE_GPIO, te_isr_handler, NULL);
        }
    }
    xSemaphoreGive(ctx->done);
    vTaskDelete(NULL);
}

esp_err_t display_hw_init(void)
{
    s_i2c_mtx = xSemaphoreCreateMutex();
    s_te_sem  = xSemaphoreCreateBinary();

    s_strip_h = STRIP_H_PRIMARY;
    size_t strip_bytes = (size_t)GFX_W * (size_t)s_strip_h * sizeof(uint16_t);
    s_dma_buf[0] = heap_caps_malloc(strip_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_dma_buf[1] = heap_caps_malloc(strip_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_dma_buf[0] || !s_dma_buf[1]) {
        free(s_dma_buf[0]);
        free(s_dma_buf[1]);
        s_dma_buf[0] = s_dma_buf[1] = NULL;
        s_strip_h = STRIP_H_FALLBACK;
        strip_bytes = (size_t)GFX_W * (size_t)s_strip_h * sizeof(uint16_t);
        s_dma_buf[0] = heap_caps_malloc(strip_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        s_dma_buf[1] = heap_caps_malloc(strip_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_dma_buf[0] || !s_dma_buf[1]) {
            ESP_LOGE(TAG, "Failed to alloc internal ping-pong DMA buffers");
            return ESP_ERR_NO_MEM;
        }
    }

    /* 1. Initialize QSPI bus (SPI2_HOST) + GPIO13 TE ISR pinned to Core 1 */
    core1_init_ctx_t init_ctx = {
        .done = xSemaphoreCreateBinary(),
        .err  = ESP_FAIL,
    };
    xTaskCreatePinnedToCore(display_core1_isr_init_task, "disp_isr_init", 3072, &init_ctx, 5, NULL, 1);
    xSemaphoreTake(init_ctx.done, portMAX_DELAY);
    vSemaphoreDelete(init_ctx.done);
    ESP_ERROR_CHECK(init_ctx.err);

    /* 2. Add CO5300 QSPI device directly at 80 MHz for true zero-stall pipelined transfers */
    const spi_device_interface_config_t devcfg = {
        .flags = SPI_DEVICE_HALFDUPLEX,
        .clock_speed_hz = 80 * 1000 * 1000,
        .mode = 0,
        .spics_io_num = BSP_LCD_CS,
        .queue_size = 4,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(BSP_LCD_SPI_NUM, &devcfg, &s_qspi_dev));

    /* 3. Hardware reset CO5300 */
    if (BSP_LCD_RST >= 0) {
        gpio_config_t rst_io = {
            .pin_bit_mask = (1ULL << BSP_LCD_RST),
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_ERROR_CHECK(gpio_config(&rst_io));
        gpio_set_level(BSP_LCD_RST, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(BSP_LCD_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(150));
    }

    /* 4. Run CO5300 init sequence (sets RGB565, TEON V-blank, full window, SLPOUT, DISPON) */
    for (size_t i = 0; i < sizeof(s_co5300_init_cmds) / sizeof(s_co5300_init_cmds[0]); i++) {
        ESP_ERROR_CHECK(qspi_tx_cmd(s_co5300_init_cmds[i].cmd,
                                    s_co5300_init_cmds[i].data,
                                    s_co5300_init_cmds[i].data_bytes,
                                    false));
        if (s_co5300_init_cmds[i].delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(s_co5300_init_cmds[i].delay_ms));
        }
    }

    /* 5. Initialize shared I2C + CST9217 capacitive touch directly */
    bsp_display_cfg_t tcfg = {
        .touch_flags = { .swap_xy = 0, .mirror_x = 1, .mirror_y = 1 },
    };
    ESP_ERROR_CHECK(bsp_touch_new(&tcfg, &s_tp));

    ESP_LOGI(TAG, "CO5300 80MHz pipelined QSPI (strip=%d rows) + CST9217 touch ready (TE pulses=%lu)",
             s_strip_h, (unsigned long)s_te_count);
    return ESP_OK;
}

void display_hw_blit_full(const uint16_t *fb)
{
    if (!s_qspi_dev || !fb) return;

    /* Pre-copy strips 0 and 1 and program full-screen GRAM window BEFORE waiting on TE,
     * so two full strips are ready to queue back-to-back within microseconds of V-blank. */
    const int sh = s_strip_h;
    const int h0 = (GFX_H < sh) ? GFX_H : sh;
    memcpy(s_dma_buf[0], fb, (size_t)h0 * GFX_W * sizeof(uint16_t));
    if (h0 < GFX_H) {
        int h1 = GFX_H - h0;
        if (h1 > sh) h1 = sh;
        memcpy(s_dma_buf[1], fb + (size_t)h0 * GFX_W, (size_t)h1 * GFX_W * sizeof(uint16_t));
    }

    if (spi_device_acquire_bus(s_qspi_dev, portMAX_DELAY) != ESP_OK) return;

    static const uint8_t s_caset[4] = {
        (DISPLAY_X_GAP >> 8) & 0xFF, DISPLAY_X_GAP & 0xFF,
        ((DISPLAY_X_GAP + GFX_W - 1) >> 8) & 0xFF, (DISPLAY_X_GAP + GFX_W - 1) & 0xFF
    };
    static const uint8_t s_raset[4] = {
        (DISPLAY_Y_GAP >> 8) & 0xFF, DISPLAY_Y_GAP & 0xFF,
        ((DISPLAY_Y_GAP + GFX_H - 1) >> 8) & 0xFF, (DISPLAY_Y_GAP + GFX_H - 1) & 0xFF
    };
    qspi_tx_cmd(0x2A, s_caset, sizeof(s_caset), true);
    qspi_tx_cmd(0x2B, s_raset, sizeof(s_raset), true);

    /* Sync to CO5300 VSync TE pulse; NEVER blit unsynced on timeout (prefer skip over tear) */
    int64_t wait_us = 0;
    if (s_te_count > 2) {
        int64_t w0 = esp_timer_get_time();
        xSemaphoreTake(s_te_sem, 0); /* drain any stale pulse */
        if (xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(18)) != pdTRUE) {
            s_te_timeouts++;
            spi_device_release_bus(s_qspi_dev);
            return;
        }
        wait_us = esp_timer_get_time() - w0;
    }

    int64_t b0 = esp_timer_get_time();

    /* Send RAMWR QSPI write-color opcode (0x32 00 2C 00) keeping CS active for the entire frame */
    spi_transaction_t t_ramwr;
    memset(&t_ramwr, 0, sizeof(t_ramwr));
    t_ramwr.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE;
    t_ramwr.length = 32;
    t_ramwr.tx_data[0] = 0x32;
    t_ramwr.tx_data[1] = 0x00;
    t_ramwr.tx_data[2] = 0x2C;
    t_ramwr.tx_data[3] = 0x00;
    spi_device_polling_transmit(s_qspi_dev, &t_ramwr);

    /* True pipelined ping-pong QSPI stream: strip n+1 memcpy overlaps strip n DMA with CS held */
    int inflight = 0;
    int slot = 0;
    int strip_idx = 0;
    for (int y = 0; y < GFX_H; y += sh, strip_idx++) {
        int h = GFX_H - y;
        if (h > sh) h = sh;
        bool is_last = (y + h >= GFX_H);
        size_t bytes = (size_t)h * GFX_W * sizeof(uint16_t);

        if (inflight == 2) {
            spi_transaction_t *done_t = NULL;
            spi_device_get_trans_result(s_qspi_dev, &done_t, portMAX_DELAY);
            inflight--;
        }

        if (strip_idx >= 2) {
            memcpy(s_dma_buf[slot], fb + (size_t)y * GFX_W, bytes);
        }

        spi_transaction_t *t = &s_strip_trans[slot];
        memset(t, 0, sizeof(*t));
        t->flags = SPI_TRANS_MODE_QIO | (is_last ? 0 : SPI_TRANS_CS_KEEP_ACTIVE);
        t->length = bytes * 8;
        t->tx_buffer = s_dma_buf[slot];
        spi_device_queue_trans(s_qspi_dev, t, portMAX_DELAY);
        inflight++;
        slot ^= 1;
    }

    /* Drain remaining in-flight DMA transactions before releasing bus */
    while (inflight > 0) {
        spi_transaction_t *done_t = NULL;
        spi_device_get_trans_result(s_qspi_dev, &done_t, portMAX_DELAY);
        inflight--;
    }

    spi_device_release_bus(s_qspi_dev);

    uint32_t blit_us = (uint32_t)(esp_timer_get_time() - b0);
    uint32_t w_us = (wait_us > 0) ? (uint32_t)wait_us : 0;
    portENTER_CRITICAL(&s_diag_mux);
    s_diag_blit_count++;
    if (blit_us < s_diag_blit_min_us) s_diag_blit_min_us = blit_us;
    if (blit_us > s_diag_blit_max_us) s_diag_blit_max_us = blit_us;
    s_diag_blit_sum_us += blit_us;
    if (w_us > s_diag_wait_max_us) s_diag_wait_max_us = w_us;
    s_diag_wait_sum_us += w_us;
    portEXIT_CRITICAL(&s_diag_mux);
}

void display_hw_set_brightness(int pct)
{
    if (!s_qspi_dev) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    uint8_t val = (uint8_t)(pct * 255 / 100);
    qspi_tx_cmd(0x51, &val, 1, false);
}

void display_hw_set_panel_sleep(bool sleep)
{
    if (!s_qspi_dev) return;
    if (sleep) {
        display_hw_set_brightness(0);
        qspi_tx_cmd(0x28, NULL, 0, false); /* DISPOFF */
        qspi_tx_cmd(0x10, NULL, 0, false); /* SLPIN */
    } else {
        qspi_tx_cmd(0x11, NULL, 0, false); /* SLPOUT */
        vTaskDelay(pdMS_TO_TICKS(20));
        qspi_tx_cmd(0x29, NULL, 0, false); /* DISPON */
    }
}

bool hw_i2c_lock(uint32_t timeout_ms)
{
    if (!s_i2c_mtx) return true;
    return xSemaphoreTake(s_i2c_mtx, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void hw_i2c_unlock(void)
{
    if (s_i2c_mtx) xSemaphoreGive(s_i2c_mtx);
}

bool display_hw_read_touch(float *out_x, float *out_y)
{
    if (!s_tp) return false;
    bool pressed = false;
    if (hw_i2c_lock(15)) {
        if (esp_lcd_touch_read_data(s_tp) == ESP_OK) {
            esp_lcd_touch_point_data_t pt;
            uint8_t cnt = 0;
            if (esp_lcd_touch_get_data(s_tp, &pt, &cnt, 1) == ESP_OK && cnt > 0) {
                *out_x = (float)pt.x;
                *out_y = (float)pt.y;
                pressed = true;
            }
        }
        hw_i2c_unlock();
    }
    return pressed;
}

uint32_t display_hw_get_te_count(void)
{
    return s_te_count;
}

uint32_t display_hw_get_te_timeout_count(void)
{
    return s_te_timeouts;
}

void display_hw_consume_diag(display_hw_diag_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_diag_mux);
    out->te_count    = s_te_count;
    out->te_timeouts = s_te_timeouts;
    out->blit_count  = s_diag_blit_count;
    out->blit_min_us = (s_diag_blit_count > 0) ? s_diag_blit_min_us : 0;
    out->blit_max_us = s_diag_blit_max_us;
    out->blit_sum_us = s_diag_blit_sum_us;
    out->wait_max_us = s_diag_wait_max_us;
    out->wait_sum_us = s_diag_wait_sum_us;

    s_diag_blit_count  = 0;
    s_diag_blit_min_us = UINT32_MAX;
    s_diag_blit_max_us = 0;
    s_diag_blit_sum_us = 0;
    s_diag_wait_max_us = 0;
    s_diag_wait_sum_us = 0;
    portEXIT_CRITICAL(&s_diag_mux);
}
