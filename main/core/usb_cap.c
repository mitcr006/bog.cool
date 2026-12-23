#include "core/usb_cap.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_jpeg_enc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAP_W          466
#define CAP_H          466
#define CAP_ROW_STRIDE (((CAP_W * 3) + 3) & ~3) /* 1400 bytes */
#define CAP_BMP_HDR    54
#define CAP_BMP_SIZE   (CAP_BMP_HDR + (CAP_ROW_STRIDE * CAP_H)) /* 652,454 bytes */
#define CAP_JPEG_MAX   (128 * 1024)

static uint8_t s_lut5[32];
static uint8_t s_lut6[64];
static bool    s_luts_ready = false;
static volatile bool s_streaming = false;

bool usb_cap_is_streaming(void)
{
    return s_streaming;
}

static void ensure_luts(void)
{
    if (s_luts_ready) return;
    for (int i = 0; i < 32; i++) s_lut5[i] = (uint8_t)((i << 3) | (i >> 2));
    for (int i = 0; i < 64; i++) s_lut6[i] = (uint8_t)((i << 2) | (i >> 4));
    s_luts_ready = true;
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void encode_bmp24(const uint16_t *src_rgb565, uint8_t *dst_bmp)
{
    ensure_luts();
    memset(dst_bmp, 0, CAP_BMP_HDR);
    dst_bmp[0] = 'B';
    dst_bmp[1] = 'M';
    wr_le32(dst_bmp + 2,  CAP_BMP_SIZE);
    wr_le32(dst_bmp + 10, CAP_BMP_HDR);
    wr_le32(dst_bmp + 14, 40);
    wr_le32(dst_bmp + 18, CAP_W);
    wr_le32(dst_bmp + 22, CAP_H);
    wr_le16(dst_bmp + 26, 1);
    wr_le16(dst_bmp + 28, 24);
    wr_le32(dst_bmp + 30, 0);
    wr_le32(dst_bmp + 34, CAP_ROW_STRIDE * CAP_H);
    wr_le32(dst_bmp + 38, 2835);
    wr_le32(dst_bmp + 42, 2835);

    uint8_t *out = dst_bmp + CAP_BMP_HDR;
    for (int out_y = 0; out_y < CAP_H; out_y++) {
        int src_y = (CAP_H - 1) - out_y;
        const uint16_t *row = src_rgb565 + (size_t)src_y * CAP_W;
        uint8_t *p = out + (size_t)out_y * CAP_ROW_STRIDE;
        for (int x = 0; x < CAP_W; x++) {
            uint16_t be = row[x];
            uint16_t px = (uint16_t)((be >> 8) | (be << 8));
            p[0] = s_lut5[px & 0x1F];
            p[1] = s_lut6[(px >> 5) & 0x3F];
            p[2] = s_lut5[(px >> 11) & 0x1F];
            p += 3;
        }
        p[0] = 0;
        p[1] = 0;
    }
}

static void ensure_usb_driver(void)
{
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t ucfg = {
            .tx_buffer_size = 8192,
            .rx_buffer_size = 512,
        };
        if (usb_serial_jtag_driver_install(&ucfg) == ESP_OK) {
            usb_serial_jtag_vfs_use_driver();
        }
    }
}

static void usb_binary_begin(void)
{
    ensure_usb_driver();
    esp_log_level_set("*", ESP_LOG_NONE);
    fflush(stdout);
}

static void usb_binary_end(void)
{
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(200));
    esp_log_level_set("*", ESP_LOG_INFO);
}

static bool usb_write_all(const uint8_t *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 4096) chunk = 4096;
        int w = usb_serial_jtag_write_bytes(data + off, chunk, pdMS_TO_TICKS(500));
        if (w <= 0) return false;
        off += (size_t)w;
    }
    return true;
}

/* Write pre-framed buffer where payload starts at buf + 12 and ends with 4-byte BEND tail. */
static bool usb_write_framed_inplace(uint8_t *buf, char fmt, uint32_t payload_len)
{
    buf[0] = 'B'; buf[1] = 'O'; buf[2] = 'G'; buf[3] = 'F';
    buf[4] = (uint8_t)fmt; buf[5] = 0; buf[6] = 0; buf[7] = 0;
    wr_le32(buf + 8, payload_len);
    buf[12 + payload_len + 0] = 'B';
    buf[12 + payload_len + 1] = 'E';
    buf[12 + payload_len + 2] = 'N';
    buf[12 + payload_len + 3] = 'D';
    return usb_write_all(buf, (size_t)payload_len + 16U);
}

static bool usb_write_frame(char fmt, const uint8_t *payload, uint32_t len)
{
    uint8_t hdr[12] = { 'B', 'O', 'G', 'F', (uint8_t)fmt, 0, 0, 0, 0, 0, 0, 0 };
    wr_le32(hdr + 8, len);
    if (!usb_write_all(hdr, sizeof(hdr))) return false;
    if (!usb_write_all(payload, len)) return false;
    static const uint8_t tail[4] = { 'B', 'E', 'N', 'D' };
    return usb_write_all(tail, sizeof(tail));
}

void usb_cap_send_bmp(void)
{
    size_t raw_bytes = (size_t)CAP_W * CAP_H * sizeof(uint16_t);
    uint16_t *raw = heap_caps_malloc(raw_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t  *bmp = heap_caps_malloc(CAP_BMP_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw || !bmp) {
        free(raw);
        free(bmp);
        printf("ERR: OOM\n");
        return;
    }

    if (!bog_capture_frame_rgb565(raw, 300)) {
        free(raw);
        free(bmp);
        printf("ERR: CAPTURE_TIMEOUT\n");
        return;
    }

    encode_bmp24(raw, bmp);
    free(raw);

    s_streaming = true;
    usb_binary_begin();
    usb_write_frame('B', bmp, CAP_BMP_SIZE);
    usb_binary_end();
    s_streaming = false;

    free(bmp);
}

void usb_cap_send_jpeg(int quality)
{
    if (quality < 40) quality = 40;
    if (quality > 96) quality = 96;

    size_t raw_bytes = (size_t)CAP_W * CAP_H * sizeof(uint16_t);
    jpeg_enc_config_t jcfg = {
        .width = CAP_W,
        .height = CAP_H,
        .src_type = JPEG_PIXEL_FORMAT_RGB565_BE,
        .subsampling = JPEG_SUBSAMPLE_420,
        .quality = (uint8_t)quality,
        .rotate = JPEG_ROTATE_0D,
        .task_enable = false,
        .hfm_task_priority = 2,
        .hfm_task_core = 0,
    };
    jpeg_enc_handle_t jenc = NULL;
    if (jpeg_enc_open(&jcfg, &jenc) != JPEG_ERR_OK || !jenc) {
        printf("ERR: JPEG_INIT\n");
        return;
    }

    uint16_t *raw = (uint16_t *)jpeg_calloc_align(raw_bytes, 16);
    uint8_t  *out = heap_caps_malloc(CAP_JPEG_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw || !out) {
        jpeg_enc_close(jenc);
        if (raw) jpeg_free_align(raw);
        free(out);
        printf("ERR: OOM\n");
        return;
    }

    int out_len = 0;
    if (bog_capture_frame_rgb565(raw, 300) &&
        jpeg_enc_process(jenc, (const uint8_t *)raw, (int)raw_bytes, out, CAP_JPEG_MAX, &out_len) == JPEG_ERR_OK &&
        out_len > 0) {
        s_streaming = true;
    usb_binary_begin();
        usb_write_frame('J', out, (uint32_t)out_len);
        usb_binary_end();
    s_streaming = false;
    } else {
        printf("ERR: CAPTURE_FAILED\n");
    }

    jpeg_enc_close(jenc);
    jpeg_free_align(raw);
    free(out);
}

void usb_cap_stream_jpeg(int quality, int target_fps, int stream_size)
{
    if (quality < 40) quality = 40;
    if (quality > 95) quality = 95;
    if (target_fps < 1) target_fps = 1;
    if (target_fps > 30) target_fps = 30;
    if (stream_size != 240 && stream_size != 320 && stream_size != 466) stream_size = 320;
    int target_ms = 1000 / target_fps;

    size_t enc_bytes = (size_t)stream_size * (size_t)stream_size * sizeof(uint16_t);

    jpeg_enc_config_t jcfg = {
        .width = stream_size,
        .height = stream_size,
        .src_type = JPEG_PIXEL_FORMAT_RGB565_BE,
        .subsampling = JPEG_SUBSAMPLE_420,
        .quality = (uint8_t)quality,
        .rotate = JPEG_ROTATE_0D,
        .task_enable = false,
        .hfm_task_priority = 4,
        .hfm_task_core = 1,
    };
    jpeg_enc_handle_t jenc = NULL;
    if (jpeg_enc_open(&jcfg, &jenc) != JPEG_ERR_OK || !jenc) {
        printf("ERR: JPEG_INIT\n");
        return;
    }

    uint16_t *enc_in = (uint16_t *)jpeg_calloc_align(enc_bytes, 16);
    /* Single contiguous framed buffer: 12B BOGF hdr + JPEG payload + 4B BEND tail */
    uint8_t  *tx_buf = heap_caps_malloc(CAP_JPEG_MAX + 16, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!enc_in || !tx_buf) {
        jpeg_enc_close(jenc);
        if (enc_in) jpeg_free_align(enc_in);
        free(tx_buf);
        printf("ERR: OOM\n");
        return;
    }

    s_streaming = true;
    usb_binary_begin();

    int64_t sum_cap_us = 0, sum_enc_us = 0, sum_tx_us = 0;
    int frame_cnt = 0;

    /* Stream until host sends ANY stop byte on USB */
    while (1) {
        uint8_t stop_b = 0;
        if (usb_serial_jtag_read_bytes(&stop_b, 1, 0) > 0) {
            uint8_t drain[32];
            while (usb_serial_jtag_read_bytes(drain, sizeof(drain), 0) > 0) {}
            break;
        }

        int64_t t0 = esp_timer_get_time();
        if (bog_capture_frame_rgb565_scaled(enc_in, stream_size, 200)) {
            int64_t t1 = esp_timer_get_time();
            int out_len = 0;
            if (jpeg_enc_process(jenc, (const uint8_t *)enc_in, (int)enc_bytes,
                                 tx_buf + 12, CAP_JPEG_MAX, &out_len) == JPEG_ERR_OK &&
                out_len > 0) {
                int64_t t2 = esp_timer_get_time();
                if (!usb_write_framed_inplace(tx_buf, 'J', (uint32_t)out_len)) {
                    break;
                }
                int64_t t3 = esp_timer_get_time();
                sum_cap_us += (t1 - t0);
                sum_enc_us += (t2 - t1);
                sum_tx_us  += (t3 - t2);
                frame_cnt++;
            }
        }

        /* Adaptive frame-budget sleep: only sleep remaining budget */
        int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000LL;
        int64_t rem_ms = target_ms - elapsed_ms;
        if (rem_ms > 2) {
            vTaskDelay(pdMS_TO_TICKS((uint32_t)rem_ms));
        } else {
            vTaskDelay(1);
        }
    }

    usb_binary_end();
    s_streaming = false;

    if (frame_cnt > 0) {
        ESP_LOGI("usb_cap", "Stream %dx%d: %d frames | avg cap=%.1fms enc=%.1fms tx=%.1fms",
                 stream_size, stream_size, frame_cnt,
                 (double)sum_cap_us / (1000.0 * frame_cnt),
                 (double)sum_enc_us / (1000.0 * frame_cnt),
                 (double)sum_tx_us  / (1000.0 * frame_cnt));
    }

    jpeg_enc_close(jenc);
    jpeg_free_align(enc_in);
    free(tx_buf);
}
