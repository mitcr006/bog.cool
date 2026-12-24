#include "core/display_hw.h"
#include "core/gfx.h"
#include "bsp/esp-bsp.h"
#include "bsp/touch.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_touch.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "bog_disp";

#define DISPLAY_TE_GPIO   GPIO_NUM_13
#define STRIP_H           16
#define STRIP_BYTES       (GFX_W * STRIP_H * 2) /* 14,912 bytes (29.8 KB total ping-pong) */

static const co5300_lcd_init_cmd_t s_co5300_init_cmds[] = {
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

static esp_lcd_panel_io_handle_t s_io = NULL;
static esp_lcd_panel_handle_t s_panel = NULL;
static esp_lcd_touch_handle_t s_tp = NULL;
static uint16_t *s_dma_buf[2] = { NULL, NULL };

static SemaphoreHandle_t s_dma_slots = NULL; /* counting(2, 2): ping-pong slots */
static SemaphoreHandle_t s_te_sem    = NULL;
static SemaphoreHandle_t s_i2c_mtx   = NULL;
static volatile uint32_t s_te_count  = 0;

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_slots, &hp);
    return hp == pdTRUE;
}

static void IRAM_ATTR te_isr_handler(void *arg)
{
    s_te_count++;
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_te_sem, &hp);
    if (hp) portYIELD_FROM_ISR();
}

esp_err_t display_hw_init(void)
{
    s_i2c_mtx   = xSemaphoreCreateMutex();
    s_dma_slots = xSemaphoreCreateCounting(2, 2);
    s_te_sem    = xSemaphoreCreateBinary();

    s_dma_buf[0] = heap_caps_malloc(STRIP_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_dma_buf[1] = heap_caps_malloc(STRIP_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_dma_buf[0] || !s_dma_buf[1]) {
        ESP_LOGE(TAG, "Failed to alloc internal ping-pong DMA buffers");
        return ESP_ERR_NO_MEM;
    }

    /* 1. Initialize QSPI bus on SPI2_HOST */
    const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        BSP_LCD_PCLK, BSP_LCD_DATA0, BSP_LCD_DATA1, BSP_LCD_DATA2, BSP_LCD_DATA3,
        STRIP_BYTES + 64
    );
    ESP_ERROR_CHECK(spi_bus_initialize(BSP_LCD_SPI_NUM, &buscfg, SPI_DMA_CH_AUTO));

    /* 2. Configure CO5300 panel IO at 80 MHz QSPI with async ping-pong callback */
    esp_lcd_panel_io_spi_config_t io_cfg = CO5300_PANEL_IO_QSPI_CONFIG(BSP_LCD_CS, on_color_trans_done, NULL);
    io_cfg.pclk_hz = 80 * 1000 * 1000; /* 80 MHz QSPI -> ~11 ms full 466x466 frame! */
    io_cfg.trans_queue_depth = 10;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_LCD_SPI_NUM, &io_cfg, &s_io));

    co5300_vendor_config_t vcfg = {
        .init_cmds = s_co5300_init_cmds,
        .init_cmds_size = sizeof(s_co5300_init_cmds) / sizeof(s_co5300_init_cmds[0]),
        .flags = { .use_qspi_interface = 1 },
    };
    const esp_lcd_panel_dev_config_t pcfg = {
        .reset_gpio_num = BSP_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vcfg,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(s_io, &pcfg, &s_panel));
    esp_lcd_panel_set_gap(s_panel, 0x06, 0);
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_disp_on_off(s_panel, true);

    /* 3. Hook GPIO13 TE (Tearing Effect) rising edge for tear-free VSync */
    gpio_config_t te_io = {
        .pin_bit_mask = (1ULL << DISPLAY_TE_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    gpio_config(&te_io);
    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE) {
        gpio_isr_handler_add(DISPLAY_TE_GPIO, te_isr_handler, NULL);
    }

    /* 4. Initialize shared I2C + CST9217 capacitive touch directly */
    bsp_display_cfg_t tcfg = {
        .touch_flags = { .swap_xy = 0, .mirror_x = 1, .mirror_y = 1 },
    };
    ESP_ERROR_CHECK(bsp_touch_new(&tcfg, &s_tp));

    ESP_LOGI(TAG, "CO5300 80MHz QSPI + CST9217 touch ready (TE pulses=%lu)", (unsigned long)s_te_count);
    return ESP_OK;
}

void display_hw_blit_full(const uint16_t *fb)
{
    if (!s_panel || !fb) return;

    /* Sync to CO5300 VSync TE pulse if wired on hardware */
    if (s_te_count > 2) {
        xSemaphoreTake(s_te_sem, 0); /* drain any stale pulse */
        xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(18));
    }

    int ping = 0;
    for (int y = 0; y < GFX_H; y += STRIP_H) {
        int h = GFX_H - y;
        if (h > STRIP_H) h = STRIP_H;
        size_t bytes = (size_t)h * GFX_W * sizeof(uint16_t);

        /* Acquire a free ping-pong DMA buffer slot */
        xSemaphoreTake(s_dma_slots, portMAX_DELAY);
        memcpy(s_dma_buf[ping], fb + (size_t)y * GFX_W, bytes);
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, GFX_W, y + h, s_dma_buf[ping]);
        ping ^= 1;
    }

    /* Wait until both in-flight DMA slots finish before returning so caller can safely swap/set brightness */
    xSemaphoreTake(s_dma_slots, portMAX_DELAY);
    xSemaphoreTake(s_dma_slots, portMAX_DELAY);
    xSemaphoreGive(s_dma_slots);
    xSemaphoreGive(s_dma_slots);
}

void display_hw_set_brightness(int pct)
{
    if (!s_io) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    uint8_t val = (uint8_t)(pct * 255 / 100);
    uint32_t lcd_cmd = (0x02U << 24) | (0x51U << 8);
    esp_lcd_panel_io_tx_param(s_io, lcd_cmd, &val, 1);
}

void display_hw_set_panel_sleep(bool sleep)
{
    if (!s_io) return;
    if (sleep) {
        display_hw_set_brightness(0);
        esp_lcd_panel_io_tx_param(s_io, (0x02U << 24) | (0x28U << 8), NULL, 0); /* DISPOFF */
        esp_lcd_panel_io_tx_param(s_io, (0x02U << 24) | (0x10U << 8), NULL, 0); /* SLPIN */
    } else {
        esp_lcd_panel_io_tx_param(s_io, (0x02U << 24) | (0x11U << 8), NULL, 0); /* SLPOUT */
        vTaskDelay(pdMS_TO_TICKS(20));
        esp_lcd_panel_io_tx_param(s_io, (0x02U << 24) | (0x29U << 8), NULL, 0); /* DISPON */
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
