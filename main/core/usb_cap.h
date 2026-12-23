#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Implemented in main.c: copies a completed, tear-free big-endian RGB565 frame (466x466 or downscaled dst_sz x dst_sz). */
bool bog_capture_frame_rgb565(uint16_t *dst_rgb565, uint32_t timeout_ms);
bool bog_capture_frame_rgb565_scaled(uint16_t *dst_rgb565, int dst_sz, uint32_t timeout_ms);

/* Internal USB-Serial/JTAG capture commands (called from CLI task):
 * Frame wire format: "BOGF" (4B) | fmt ('B' or 'J', 1B) | 0,0,0 (3B) | len (u32 LE) | payload | "BEND" (4B) */
void usb_cap_send_bmp(void);
void usb_cap_send_jpeg(int quality);
void usb_cap_stream_jpeg(int quality, int target_fps, int stream_size);
bool usb_cap_is_streaming(void);

#ifdef __cplusplus
}
#endif
