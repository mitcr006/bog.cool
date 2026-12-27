/*
 * Bog V2 "Describe-a-Fidget" On-Device Interpreter & Compact NVS Storage.
 *
 * Pure O(1) table-driven interpreter — zero scripting, zero dynamic code, zero
 * network calls. Runs compiled bog_fidget_v2_spec_t slots from PSRAM with a
 * capped 120 Hz fixed-timestep physics/collision loop, pre-rendered background
 * cache, bounded 64-particle pool, declarative meter bindings, quiet counters,
 * scaled Bog Face overlay, and existing HapticEffect / sfx_id_t vocabularies.
 */

#include "fidgets/fidget_v2.h"
#include "core/gfx.h"
#include "core/haptics.h"
#include "core/input.h"
#include "core/storage.h"
#include "audio/audio_engine.h"
#include "face/face_engine.h"
#include "esp_attr.h"
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define TWO_PI                6.28318530718f
#define DEG_TO_RAD            0.01745329252f
#define V2_NVS_NS             "bog_v2"
#define V2_PACK_MAGIC         0x42563201U /* "BV2\x01" */
#define V2_PACK_BUF_MAX       4096
#define V2_FIXED_DT           (1.0f / 120.0f)
#define V2_MAX_SUBSTEPS       4

static const char *TAG = "bog_v2";

/* ---------- PSRAM-Resident Compiled Specs (8 slots x ~3.9 KB = ~31 KB) ---------- */

static EXT_RAM_BSS_ATTR bog_fidget_v2_spec_t s_specs[BOG_V2_MAX_SLOTS];
static char s_desc_names[BOG_V2_MAX_SLOTS][BOG_V2_NAME_MAX];

/* ---------- Live Runtime State (PSRAM, Zero Heap Allocs Per Frame) ---------- */

typedef struct {
    float x, y;
    float vx, vy;
    float home_x, home_y;
    float phase;
    float orbit_r;
    float orbit_a;
    float wobble_vel;
    float wobble_amp;
    float respawn_t;
    bool  alive;
    bool  grabbed;
} v2_actor_rt_t;

typedef struct {
    float   x, y, vx, vy;
    float   life, max_life;
    float   size;
    uint8_t emitter_idx;
    bool    active;
} v2_part_rt_t;

static EXT_RAM_BSS_ATTR struct {
    int slot;
    bool valid;
    bog_fidget_v2_spec_t spec;

    float time_s;
    float phys_accum;
    float idle_s;
    bool  idle_active;

    /* Touch tracking */
    bool  holding;
    float hold_s;
    int   touched_actor;
    float drag_last_x;
    float drag_last_y;
    bool  drag_started;

    /* Actors, particles, quiet state */
    v2_actor_rt_t actors[BOG_V2_MAX_ACTORS];
    v2_part_rt_t  parts[BOG_V2_MAX_PARTICLES];
    int           part_cursor;
    float         emitter_accum[BOG_V2_MAX_EMITTERS];

    float    meters[BOG_V2_MAX_METERS];
    bool     meter_driven_this_frame[BOG_V2_MAX_METERS];
    uint32_t counters[BOG_V2_MAX_COUNTERS];

    float gesture_cd[BOG_V2_MAX_GESTURES];
    float event_cd[BOG_V2_MAX_EVENTS];
    bool  event_latched[BOG_V2_MAX_EVENTS];

    /* Precomputed pocket centers */
    float pocket_x[8];
    float pocket_y[8];

    /* Layer draw order cache */
    uint8_t draw_order[BOG_V2_MAX_ACTORS];
} s_rt;

static uint16_t *s_bg_cache = NULL;

/* ---------- Helpers ---------- */

static inline float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline float frand01(void)
{
    return (float)(rand() & 0x7FFF) / 32767.0f;
}

static inline uint32_t lerp_rgb888(uint32_t c0, uint32_t c1, float t)
{
    t = clampf(t, 0.0f, 1.0f);
    int r0 = (int)((c0 >> 16) & 0xFF), g0 = (int)((c0 >> 8) & 0xFF), b0 = (int)(c0 & 0xFF);
    int r1 = (int)((c1 >> 16) & 0xFF), g1 = (int)((c1 >> 8) & 0xFF), b1 = (int)(c1 & 0xFF);
    uint32_t r = (uint32_t)clampf((float)r0 + (float)(r1 - r0) * t, 0.0f, 255.0f);
    uint32_t g = (uint32_t)clampf((float)g0 + (float)(g1 - g0) * t, 0.0f, 255.0f);
    uint32_t b = (uint32_t)clampf((float)b0 + (float)(b1 - b0) * t, 0.0f, 255.0f);
    return (r << 16) | (g << 8) | b;
}

static inline float apply_curve(uint8_t curve, float t)
{
    t = clampf(t, 0.0f, 1.0f);
    switch (curve) {
    case V2_CURVE_EASE_IN:    return t * t;
    case V2_CURVE_EASE_OUT:   return 1.0f - (1.0f - t) * (1.0f - t);
    case V2_CURVE_SMOOTHSTEP: return t * t * (3.0f - 2.0f * t);
    case V2_CURVE_LINEAR:
    default:                  return t;
    }
}

/* ---------- Compact Binary Serialization for 24 KB NVS Partition ---------- */

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    bool     err;
} pack_w_t;

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
    bool           err;
} pack_r_t;

static void pw_bytes(pack_w_t *w, const void *src, size_t n)
{
    if (w->err || w->pos + n > w->cap) { w->err = true; return; }
    memcpy(w->buf + w->pos, src, n);
    w->pos += n;
}

static void pr_bytes(pack_r_t *r, void *dst, size_t n)
{
    if (r->err || r->pos + n > r->len) { r->err = true; return; }
    memcpy(dst, r->buf + r->pos, n);
    r->pos += n;
}

static size_t v2_pack_spec(const bog_fidget_v2_spec_t *sp, uint8_t *dst, size_t cap)
{
    if (!sp || !sp->used || !dst || cap < 64) return 0;
    pack_w_t w = { .buf = dst, .cap = cap, .pos = 0, .err = false };

    uint32_t magic = V2_PACK_MAGIC;
    uint32_t crc_placeholder = 0;
    pw_bytes(&w, &magic, 4);
    pw_bytes(&w, &crc_placeholder, 4);

    /* Fixed header up to name/prompt */
    pw_bytes(&w, &sp->used, offsetof(bog_fidget_v2_spec_t, name));
    uint8_t nlen = (uint8_t)strnlen(sp->name, BOG_V2_NAME_MAX - 1);
    uint8_t plen = (uint8_t)strnlen(sp->prompt, BOG_V2_PROMPT_MAX - 1);
    pw_bytes(&w, &nlen, 1);
    pw_bytes(&w, sp->name, nlen);
    pw_bytes(&w, &plen, 1);
    pw_bytes(&w, sp->prompt, plen);

    /* Scalar stage/physics/face/idle parameters */
    size_t scalar_off = offsetof(bog_fidget_v2_spec_t, accent_color);
    size_t scalar_end = offsetof(bog_fidget_v2_spec_t, actors);
    pw_bytes(&w, ((const uint8_t *)sp) + scalar_off, scalar_end - scalar_off);

    /* Variable-length live arrays (only actual counts written!) */
    for (int i = 0; i < sp->actor_count && i < BOG_V2_MAX_ACTORS; i++) {
        const v2_actor_spec_t *a = &sp->actors[i];
        pw_bytes(&w, a, offsetof(v2_actor_spec_t, bindings));
        for (int b = 0; b < a->binding_count && b < BOG_V2_MAX_BINDINGS_PER_ACTOR; b++) {
            pw_bytes(&w, &a->bindings[b], sizeof(v2_meter_binding_t));
        }
    }
    if (sp->emitter_count > 0) pw_bytes(&w, sp->emitters, (size_t)sp->emitter_count * sizeof(v2_emitter_spec_t));
    if (sp->meter_count > 0)   pw_bytes(&w, sp->meters,   (size_t)sp->meter_count   * sizeof(v2_meter_spec_t));
    if (sp->counter_count > 0) pw_bytes(&w, sp->counters, (size_t)sp->counter_count * sizeof(v2_counter_spec_t));
    if (sp->gesture_count > 0) pw_bytes(&w, sp->gestures, (size_t)sp->gesture_count * sizeof(v2_gesture_spec_t));
    if (sp->event_count > 0)   pw_bytes(&w, sp->events,   (size_t)sp->event_count   * sizeof(v2_event_spec_t));
    if (sp->action_count > 0)  pw_bytes(&w, sp->actions,  (size_t)sp->action_count  * sizeof(v2_action_spec_t));

    if (w.err || w.pos < 16) return 0;
    uint32_t crc = esp_crc32_le(0, dst + 8, w.pos - 8);
    memcpy(dst + 4, &crc, 4);
    return w.pos;
}

static bool v2_unpack_spec(const uint8_t *src, size_t len, bog_fidget_v2_spec_t *out)
{
    if (!src || !out || len < 16) return false;
    memset(out, 0, sizeof(*out));
    pack_r_t r = { .buf = src, .len = len, .pos = 0, .err = false };

    uint32_t magic = 0, stored_crc = 0;
    pr_bytes(&r, &magic, 4);
    pr_bytes(&r, &stored_crc, 4);
    if (r.err || magic != V2_PACK_MAGIC) return false;

    uint32_t calc_crc = esp_crc32_le(0, src + 8, len - 8);
    if (calc_crc != stored_crc) return false;

    pr_bytes(&r, &out->used, offsetof(bog_fidget_v2_spec_t, name));
    uint8_t nlen = 0, plen = 0;
    pr_bytes(&r, &nlen, 1);
    if (r.err || nlen >= BOG_V2_NAME_MAX) return false;
    pr_bytes(&r, out->name, nlen);
    out->name[nlen] = '\0';
    pr_bytes(&r, &plen, 1);
    if (r.err || plen >= BOG_V2_PROMPT_MAX) return false;
    pr_bytes(&r, out->prompt, plen);
    out->prompt[plen] = '\0';

    size_t scalar_off = offsetof(bog_fidget_v2_spec_t, accent_color);
    size_t scalar_end = offsetof(bog_fidget_v2_spec_t, actors);
    pr_bytes(&r, ((uint8_t *)out) + scalar_off, scalar_end - scalar_off);
    if (r.err) return false;

    /* Defence-in-depth budget sanity check on unpack */
    if (!out->used ||
        out->actor_count < 1 || out->actor_count > BOG_V2_MAX_ACTORS ||
        out->emitter_count > BOG_V2_MAX_EMITTERS ||
        out->particle_budget > BOG_V2_MAX_PARTICLES ||
        out->meter_count > BOG_V2_MAX_METERS ||
        out->counter_count > BOG_V2_MAX_COUNTERS ||
        (out->meter_count + out->counter_count) > BOG_V2_MAX_QUIET_TOTAL ||
        out->gesture_count < 1 || out->gesture_count > BOG_V2_MAX_GESTURES ||
        out->event_count > BOG_V2_MAX_EVENTS ||
        out->action_count > BOG_V2_MAX_TOTAL_ACTIONS) {
        memset(out, 0, sizeof(*out));
        return false;
    }

    for (int i = 0; i < out->actor_count; i++) {
        v2_actor_spec_t *a = &out->actors[i];
        pr_bytes(&r, a, offsetof(v2_actor_spec_t, bindings));
        if (r.err || a->binding_count > BOG_V2_MAX_BINDINGS_PER_ACTOR) {
            memset(out, 0, sizeof(*out));
            return false;
        }
        for (int b = 0; b < a->binding_count; b++) {
            pr_bytes(&r, &a->bindings[b], sizeof(v2_meter_binding_t));
        }
    }
    if (out->emitter_count > 0) pr_bytes(&r, out->emitters, (size_t)out->emitter_count * sizeof(v2_emitter_spec_t));
    if (out->meter_count > 0)   pr_bytes(&r, out->meters,   (size_t)out->meter_count   * sizeof(v2_meter_spec_t));
    if (out->counter_count > 0) pr_bytes(&r, out->counters, (size_t)out->counter_count * sizeof(v2_counter_spec_t));
    if (out->gesture_count > 0) pr_bytes(&r, out->gestures, (size_t)out->gesture_count * sizeof(v2_gesture_spec_t));
    if (out->event_count > 0)   pr_bytes(&r, out->events,   (size_t)out->event_count   * sizeof(v2_event_spec_t));
    if (out->action_count > 0)  pr_bytes(&r, out->actions,  (size_t)out->action_count  * sizeof(v2_action_spec_t));

    if (r.err || r.pos != len) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

/* ---------- NVS Persistence ("bog_v2" Namespace, V1 NVS Untouched) ---------- */

static void slot_nvs_key(int slot, char out[8])
{
    snprintf(out, 8, "v2_%d", slot);
}

void fidget_v2_init(void)
{
    memset(s_specs, 0, sizeof(s_specs));
    nvs_handle_t h;
    if (nvs_open(V2_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        fidget_v2_sync_descs();
        return;
    }
    uint8_t *tmp = heap_caps_malloc(V2_PACK_BUF_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) tmp = malloc(V2_PACK_BUF_MAX);
    if (tmp) {
        int loaded = 0;
        for (int i = 0; i < BOG_V2_MAX_SLOTS; i++) {
            char key[8];
            slot_nvs_key(i, key);
            size_t blen = V2_PACK_BUF_MAX;
            if (nvs_get_blob(h, key, tmp, &blen) == ESP_OK && blen > 0) {
                if (v2_unpack_spec(tmp, blen, &s_specs[i])) {
                    loaded++;
                    ESP_LOGI(TAG, "Loaded V2 slot %d ('%s', packed=%u B)", i, s_specs[i].name, (unsigned)blen);
                } else {
                    ESP_LOGW(TAG, "Ignored corrupt V2 slot %d in NVS", i);
                }
            }
        }
        free(tmp);
        if (loaded > 0) {
            ESP_LOGI(TAG, "V2 interpreter ready: %d slot(s) loaded (sizeof(spec)=%u B)",
                     loaded, (unsigned)sizeof(bog_fidget_v2_spec_t));
        }
    }
    nvs_close(h);
    fidget_v2_sync_descs();
}

bool fidget_v2_slot_used(int slot)
{
    if (slot < 0 || slot >= BOG_V2_MAX_SLOTS) return false;
    return s_specs[slot].used != 0;
}

int fidget_v2_used_count(void)
{
    int n = 0;
    for (int i = 0; i < BOG_V2_MAX_SLOTS; i++) {
        if (s_specs[i].used) n++;
    }
    return n;
}

const bog_fidget_v2_spec_t *fidget_v2_get_spec(int slot)
{
    if (slot < 0 || slot >= BOG_V2_MAX_SLOTS || !s_specs[slot].used) return NULL;
    return &s_specs[slot];
}

bool fidget_v2_save_slot(int slot, const bog_fidget_v2_spec_t *spec)
{
    if (slot < 0 || slot >= BOG_V2_MAX_SLOTS || !spec || !spec->used) return false;
    uint8_t *buf = heap_caps_malloc(V2_PACK_BUF_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc(V2_PACK_BUF_MAX);
    if (!buf) return false;

    size_t packed = v2_pack_spec(spec, buf, V2_PACK_BUF_MAX);
    if (packed == 0) {
        free(buf);
        return false;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(V2_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        free(buf);
        return false;
    }
    char key[8];
    slot_nvs_key(slot, key);
    err = nvs_set_blob(h, key, buf, packed);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    free(buf);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed saving V2 slot %d (%u B): %s", slot, (unsigned)packed, esp_err_to_name(err));
        return false;
    }
    s_specs[slot] = *spec;
    s_specs[slot].used = 1;
    fidget_v2_sync_descs();
    ESP_LOGI(TAG, "Saved V2 slot %d ('%s', packed=%u B)", slot, s_specs[slot].name, (unsigned)packed);
    return true;
}

void fidget_v2_clear_slot(int slot)
{
    if (slot < 0 || slot >= BOG_V2_MAX_SLOTS) return;
    memset(&s_specs[slot], 0, sizeof(s_specs[slot]));
    nvs_handle_t h;
    if (nvs_open(V2_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        char key[8];
        slot_nvs_key(slot, key);
        nvs_erase_key(h, key);
        nvs_commit(h);
        nvs_close(h);
    }
    fidget_v2_sync_descs();
}

void fidget_v2_clear_all(void)
{
    memset(s_specs, 0, sizeof(s_specs));
    nvs_handle_t h;
    if (nvs_open(V2_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    fidget_v2_sync_descs();
}

bool fidget_v2_commit_slots(const bog_fidget_v2_spec_t *specs_by_slot,
                            const bool has_slot[BOG_V2_MAX_SLOTS],
                            bool clear_others,
                            char *err_msg, size_t err_sz)
{
    if (!specs_by_slot || !has_slot) return false;

    uint8_t *buf = heap_caps_malloc(V2_PACK_BUF_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc(V2_PACK_BUF_MAX);
    if (!buf) {
        if (err_msg && err_sz) strlcpy(err_msg, "Out of memory packing V2 slots", err_sz);
        return false;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(V2_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        free(buf);
        if (err_msg && err_sz) strlcpy(err_msg, "Failed to open bog_v2 NVS namespace", err_sz);
        return false;
    }

    /* Erase cleared slots first to maximize NVS headroom before writing new blobs */
    for (int i = 0; i < BOG_V2_MAX_SLOTS; i++) {
        if (clear_others && !has_slot[i]) {
            char key[8];
            slot_nvs_key(i, key);
            nvs_erase_key(h, key);
        }
    }

    bool ok = true;
    for (int i = 0; i < BOG_V2_MAX_SLOTS; i++) {
        if (!has_slot[i]) continue;
        size_t packed = v2_pack_spec(&specs_by_slot[i], buf, V2_PACK_BUF_MAX);
        if (packed == 0) {
            if (err_msg && err_sz) strlcpy(err_msg, "Failed to serialize V2 fidget spec", err_sz);
            ok = false;
            break;
        }
        char key[8];
        slot_nvs_key(i, key);
        err = nvs_set_blob(h, key, buf, packed);
        if (err != ESP_OK) {
            if (err_msg && err_sz) {
                snprintf(err_msg, err_sz, "NVS full writing V2 slot %d (%s)", i, esp_err_to_name(err));
            }
            ok = false;
            break;
        }
        ESP_LOGI(TAG, "Packed V2 slot %d '%s' -> %u bytes", i, specs_by_slot[i].name, (unsigned)packed);
    }

    if (ok) {
        err = nvs_commit(h);
        if (err != ESP_OK) {
            if (err_msg && err_sz) strlcpy(err_msg, "NVS commit failed for V2 slots", err_sz);
            ok = false;
        }
    }
    nvs_close(h);
    free(buf);

    if (!ok) {
        /* Reload previous committed NVS state so RAM matches NVS */
        fidget_v2_init();
        return false;
    }

    for (int i = 0; i < BOG_V2_MAX_SLOTS; i++) {
        if (has_slot[i]) {
            s_specs[i] = specs_by_slot[i];
            s_specs[i].used = 1;
        } else if (clear_others) {
            memset(&s_specs[i], 0, sizeof(s_specs[i]));
        }
    }
    fidget_v2_sync_descs();
    return true;
}

/* ---------- Pre-Rendered Background & Pocket Geometry ---------- */

static void compute_pockets(void)
{
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    int n = (sp->rim_behavior == V2_RIM_POCKETS) ? (int)sp->pocket_count : 0;
    if (n > 8) n = 8;
    float ring_r = (float)sp->arena_radius_px + 4.0f;
    for (int i = 0; i < n; i++) {
        float a = TWO_PI * (float)i / (float)n;
        s_rt.pocket_x[i] = (float)GFX_CX + cosf(a) * ring_r;
        s_rt.pocket_y[i] = (float)GFX_CY + sinf(a) * ring_r;
    }
}

static void build_bg_cache(void)
{
    if (!s_bg_cache) {
        s_bg_cache = heap_caps_malloc((size_t)GFX_W * GFX_H * sizeof(uint16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_bg_cache) return;

    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    gfx_ctx_t bg = { .fb = s_bg_cache, .offset_x = 0, .offset_y = 0 };

    if (sp->bg_type == V2_BG_SOLID || sp->bg_color == sp->bg_edge_color) {
        gfx_clear(&bg, gfx_hex(sp->bg_color));
    } else {
        memset(s_bg_cache, 0, (size_t)GFX_W * GFX_H * sizeof(uint16_t));
        const float inv_r = 1.0f / (float)GFX_RADIUS;
        for (int y = 0; y < GFX_H; y++) {
            int x0, x1;
            gfx_row_bounds(y, &x0, &x1);
            if (x0 > x1) continue;
            float dy = (float)y - (float)GFX_CY;
            float dy2 = dy * dy;
            uint16_t *row = s_bg_cache + (size_t)y * GFX_W;
            for (int x = x0; x <= x1; x++) {
                float dx = (float)x - (float)GFX_CX;
                float d = sqrtf(dx * dx + dy2) * inv_r;
                if (d > 1.0f) d = 1.0f;
                float t = (sp->bg_type == V2_BG_VIGNETTE) ? (d * d) : d;
                row[x] = gfx_hex(lerp_rgb888(sp->bg_color, sp->bg_edge_color, t));
            }
        }
    }

    /* Static arena rim ring */
    if (sp->has_rim_ring_color && sp->rim_ring_alpha > 3) {
        gfx_ring(&bg, (float)GFX_CX, (float)GFX_CY, (float)sp->arena_radius_px + 2.0f,
                 4.0f, gfx_hex(sp->rim_ring_color), sp->rim_ring_alpha);
    }

    /* Static rim pockets */
    if (sp->rim_behavior == V2_RIM_POCKETS && sp->pocket_count > 0) {
        float pr = (float)sp->pocket_radius_px;
        gfx_color_t rim_c = sp->has_rim_ring_color ? gfx_hex(sp->rim_ring_color) : gfx_hex(sp->accent_color);
        for (int i = 0; i < sp->pocket_count && i < 8; i++) {
            gfx_fill_circle(&bg, s_rt.pocket_x[i], s_rt.pocket_y[i], pr, gfx_hex(0x030508));
            gfx_ring(&bg, s_rt.pocket_x[i], s_rt.pocket_y[i], pr + 1.5f, 2.5f, rim_c, 130);
        }
    }
}

/* ---------- Particle Pool & Action Execution (O(1) Table Dispatch) ---------- */

static void spawn_particles_from(int emitter_idx, int count, float x, float y)
{
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    if (emitter_idx < 0 || emitter_idx >= sp->emitter_count || sp->particle_budget == 0) return;
    const v2_emitter_spec_t *em = &sp->emitters[emitter_idx];

    /* Count active total & active for this emitter */
    int total_live = 0;
    int em_live = 0;
    for (int i = 0; i < BOG_V2_MAX_PARTICLES; i++) {
        if (s_rt.parts[i].active) {
            total_live++;
            if (s_rt.parts[i].emitter_idx == (uint8_t)emitter_idx) em_live++;
        }
    }

    int budget = (int)sp->particle_budget;
    if (budget > BOG_V2_MAX_PARTICLES) budget = BOG_V2_MAX_PARTICLES;

    for (int k = 0; k < count; k++) {
        int slot = -1;
        /* Prefer a free slot if under global & emitter budgets */
        if (total_live < budget && em_live < (int)em->max_particles) {
            for (int tries = 0; tries < BOG_V2_MAX_PARTICLES; tries++) {
                int idx = (s_rt.part_cursor + tries) % BOG_V2_MAX_PARTICLES;
                if (!s_rt.parts[idx].active) {
                    slot = idx;
                    s_rt.part_cursor = (idx + 1) % BOG_V2_MAX_PARTICLES;
                    total_live++;
                    em_live++;
                    break;
                }
            }
        } else {
            /* Recycle oldest particle from same emitter to stay strictly within cap */
            float min_rem = 1e9f;
            for (int i = 0; i < BOG_V2_MAX_PARTICLES; i++) {
                if (s_rt.parts[i].active && s_rt.parts[i].emitter_idx == (uint8_t)emitter_idx) {
                    if (s_rt.parts[i].life < min_rem) {
                        min_rem = s_rt.parts[i].life;
                        slot = i;
                    }
                }
            }
        }
        if (slot < 0) break;

        float ang_deg = em->angle_deg + (frand01() - 0.5f) * em->spread_deg;
        float ang = ang_deg * DEG_TO_RAD;
        float spd = em->speed_min + frand01() * (em->speed_max - em->speed_min);
        float life = em->life_min + frand01() * (em->life_max - em->life_min);
        float sz = em->size_min + frand01() * (em->size_max - em->size_min);

        v2_part_rt_t *p = &s_rt.parts[slot];
        p->x = x + (frand01() - 0.5f) * 6.0f;
        p->y = y + (frand01() - 0.5f) * 6.0f;
        p->vx = cosf(ang) * spd;
        p->vy = sinf(ang) * spd;
        p->life = life;
        p->max_life = (life > 0.05f) ? life : 0.05f;
        p->size = sz;
        p->emitter_idx = (uint8_t)emitter_idx;
        p->active = true;
    }
}

static void apply_impulse_to_actor(int idx, uint8_t mode, float strength,
                                   float ref_x, float ref_y, float flick_vx, float flick_vy)
{
    if (idx < 0 || idx >= s_rt.spec.actor_count) return;
    v2_actor_rt_t *rt = &s_rt.actors[idx];
    if (!rt->alive) return;

    float mag = 460.0f * clampf(strength, 0.0f, 1.0f);
    switch (mode) {
    case V2_IMP_RADIAL_OUT: {
        float dx = rt->x - ref_x, dy = rt->y - ref_y;
        float d = hypotf(dx, dy);
        if (d < 1.0f) {
            float a = frand01() * TWO_PI;
            dx = cosf(a); dy = sinf(a); d = 1.0f;
        }
        float falloff = clampf(1.0f - d / 260.0f, 0.25f, 1.0f);
        rt->vx += (dx / d) * mag * falloff;
        rt->vy += (dy / d) * mag * falloff;
        break;
    }
    case V2_IMP_RADIAL_IN: {
        float dx = ref_x - rt->x, dy = ref_y - rt->y;
        float d = hypotf(dx, dy) + 1.0f;
        rt->vx += (dx / d) * mag;
        rt->vy += (dy / d) * mag;
        break;
    }
    case V2_IMP_FLICK_VEL: {
        float s = clampf(strength, 0.1f, 1.0f) * 1.15f;
        rt->vx = flick_vx * s;
        rt->vy = flick_vy * s;
        break;
    }
    case V2_IMP_SCATTER: {
        float a = frand01() * TWO_PI;
        float k = mag * (0.65f + frand01() * 0.7f);
        rt->vx += cosf(a) * k;
        rt->vy += sinf(a) * k;
        break;
    }
    case V2_IMP_NUDGE_UP:
        rt->vy -= mag;
        break;
    case V2_IMP_WOBBLE:
        rt->wobble_vel += 14.0f * clampf(strength, 0.1f, 1.0f);
        rt->wobble_amp = clampf(rt->wobble_amp + 0.35f * strength, 0.0f, 1.0f);
        break;
    case V2_IMP_GRAB_DRAG:
        rt->vx = (ref_x - rt->x) * 18.0f * clampf(strength, 0.2f, 1.0f);
        rt->vy = (ref_y - rt->y) * 18.0f * clampf(strength, 0.2f, 1.0f);
        rt->x = ref_x;
        rt->y = ref_y;
        break;
    default:
        break;
    }
}

static void schedule_respawn_actor(int idx, float delay_s)
{
    if (idx < 0 || idx >= s_rt.spec.actor_count) return;
    v2_actor_rt_t *rt = &s_rt.actors[idx];
    rt->vx = 0.0f;
    rt->vy = 0.0f;
    rt->grabbed = false;
    if (delay_s <= 0.01f) {
        rt->x = rt->home_x;
        rt->y = rt->home_y;
        rt->alive = true;
        rt->respawn_t = 0.0f;
    } else {
        rt->alive = false;
        rt->respawn_t = delay_s;
    }
}

typedef struct {
    float evt_x, evt_y;
    float flick_vx, flick_vy;
    float impact_scale; /* 0.15..1.0 */
    int   actor_idx;    /* touched or colliding actor, or -1 */
    bool  allow_burst;  /* false if continuous gesture is still on cooldown */
    float dt;
} v2_exec_ctx_t;

static void execute_actions(uint8_t start, uint8_t count, const v2_exec_ctx_t *ctx)
{
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    for (int i = 0; i < count; i++) {
        int aidx = (int)start + i;
        if (aidx < 0 || aidx >= sp->action_count) break;
        const v2_action_spec_t *a = &sp->actions[aidx];

        /* Continuous meter_delta executes every tick regardless of burst cooldown */
        if (a->kind == V2_ACT_METER_DELTA && (a->u8_b & V2_ACT_FLAG_CONTINUOUS)) {
            int mid = a->u8_a;
            if (mid < sp->meter_count) {
                const v2_meter_spec_t *ms = &sp->meters[mid];
                s_rt.meters[mid] = clampf(s_rt.meters[mid] + a->f_a * ctx->dt, ms->min_val, ms->max_val);
                s_rt.meter_driven_this_frame[mid] = true;
            }
            continue;
        }

        if (!ctx->allow_burst) continue;

        switch (a->kind) {
        case V2_ACT_SPAWN_PARTICLES: {
            float sx = ctx->evt_x, sy = ctx->evt_y;
            if (a->u8_b == V2_SPAWN_CENTER) {
                sx = (float)GFX_CX;
                sy = (float)GFX_CY;
            } else if (a->u8_b == V2_SPAWN_ACTOR) {
                int aid = (a->i8_c >= 0) ? a->i8_c : ctx->actor_idx;
                if (aid >= 0 && aid < sp->actor_count) {
                    sx = s_rt.actors[aid].x;
                    sy = s_rt.actors[aid].y;
                }
            }
            spawn_particles_from(a->u8_a, (int)a->f_a, sx, sy);
            break;
        }
        case V2_ACT_METER_DELTA: {
            int mid = a->u8_a;
            if (mid < sp->meter_count) {
                const v2_meter_spec_t *ms = &sp->meters[mid];
                s_rt.meters[mid] = clampf(s_rt.meters[mid] + a->f_a, ms->min_val, ms->max_val);
                s_rt.meter_driven_this_frame[mid] = true;
            }
            break;
        }
        case V2_ACT_METER_SET: {
            int mid = a->u8_a;
            if (mid < sp->meter_count) {
                const v2_meter_spec_t *ms = &sp->meters[mid];
                s_rt.meters[mid] = clampf(a->f_a, ms->min_val, ms->max_val);
                s_rt.meter_driven_this_frame[mid] = true;
            }
            break;
        }
        case V2_ACT_INC_COUNTER: {
            int cid = a->u8_a;
            if (cid < sp->counter_count) {
                s_rt.counters[cid] += (uint32_t)(a->u8_b ? a->u8_b : 1);
            }
            break;
        }
        case V2_ACT_ACTOR_IMPULSE: {
            if (a->u8_a == V2_ATGT_ALL_DYNAMIC) {
                for (int k = 0; k < sp->actor_count; k++) {
                    if (sp->actors[k].motion == V2_MOTION_DYNAMIC || sp->actors[k].motion == V2_MOTION_SPRING_ANCHOR) {
                        apply_impulse_to_actor(k, a->u8_b, a->f_a, ctx->evt_x, ctx->evt_y, ctx->flick_vx, ctx->flick_vy);
                    }
                }
            } else if (a->u8_a == V2_ATGT_ACTOR_IDX) {
                apply_impulse_to_actor(a->i8_c, a->u8_b, a->f_a, ctx->evt_x, ctx->evt_y, ctx->flick_vx, ctx->flick_vy);
            } else {
                apply_impulse_to_actor(ctx->actor_idx, a->u8_b, a->f_a, ctx->evt_x, ctx->evt_y, ctx->flick_vx, ctx->flick_vy);
            }
            break;
        }
        case V2_ACT_ACTOR_RESPAWN: {
            if (a->u8_a == V2_ATGT_ALL_DYNAMIC) {
                for (int k = 0; k < sp->actor_count; k++) {
                    if (sp->actors[k].motion == V2_MOTION_DYNAMIC || sp->actors[k].motion == V2_MOTION_SPRING_ANCHOR) {
                        schedule_respawn_actor(k, a->f_a);
                    }
                }
            } else if (a->u8_a == V2_ATGT_ACTOR_IDX) {
                schedule_respawn_actor(a->i8_c, a->f_a);
            } else {
                schedule_respawn_actor(ctx->actor_idx, a->f_a);
            }
            break;
        }
        case V2_ACT_PLAY_SOUND: {
            if (a->u8_b & V2_ACT_FLAG_SOUND_SILENT) break;
            float pitch = a->f_a;
            if (a->i8_c >= 0 && a->i8_c < sp->meter_count) {
                float m = clampf(s_rt.meters[a->i8_c], 0.0f, 1.0f);
                pitch *= (0.75f + 0.70f * m);
            }
            if (a->f_b > 0.001f) {
                pitch *= (1.0f + (frand01() - 0.5f) * 2.0f * a->f_b);
            }
            float vol = a->f_c;
            if (a->u8_b & V2_ACT_FLAG_SCALE_BY_IMPACT) {
                vol *= ctx->impact_scale;
            }
            if (vol >= 0.04f) {
                audio_play_sfx((sfx_id_t)a->u8_a, pitch, vol);
            }
            break;
        }
        case V2_ACT_PLAY_HAPTIC: {
            HapticEffect eff = (HapticEffect)a->u8_a;
            if (eff > HAPTIC_NONE && eff < HAPTIC_COUNT) {
                float sc = a->f_a;
                if (a->u8_b & V2_ACT_FLAG_SCALE_BY_IMPACT) {
                    sc *= ctx->impact_scale;
                }
                haptics_play_scaled(eff, sc);
            }
            break;
        }
        case V2_ACT_FACE_REACT: {
            if (sp->face_mode != V2_FACE_NONE) {
                face_set_expr((face_expr_t)a->u8_a, a->f_a);
                if (a->u8_b & V2_ACT_FLAG_GLYPH_ZZZ) {
                    face_show_glyph(FACE_GLYPH_ZZZ, a->f_a, 0);
                } else {
                    face_show_glyph(FACE_GLYPH_NONE, 0.0f, 0);
                }
                if (a->f_b > 0.01f || (a->u8_b & V2_ACT_FLAG_SPARKLES)) {
                    float sq = clampf(a->f_b, 0.0f, 1.0f);
                    face_impulse(1.0f + 0.16f * sq, 1.0f - 0.14f * sq, (a->u8_b & V2_ACT_FLAG_SPARKLES) != 0);
                }
            }
            break;
        }
        default:
            break;
        }
    }
}

static void fire_events(v2_event_trigger_t trig, int actor_idx, float speed, float x, float y, float dt)
{
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    for (int i = 0; i < sp->event_count; i++) {
        const v2_event_spec_t *ev = &sp->events[i];
        if (ev->trigger != (uint8_t)trig) continue;
        if (ev->actor_idx >= 0 && ev->actor_idx != actor_idx) continue;
        if ((trig == V2_EV_ACTOR_COLLIDE || trig == V2_EV_RIM_COLLIDE) && speed < ev->threshold_or_speed) {
            continue;
        }
        if (s_rt.event_cd[i] > 0.0f) continue;

        float imp = 1.0f;
        if (trig == V2_EV_ACTOR_COLLIDE || trig == V2_EV_RIM_COLLIDE) {
            imp = clampf((speed - ev->threshold_or_speed * 0.5f) / 360.0f, 0.20f, 1.0f);
        }
        v2_exec_ctx_t ctx = {
            .evt_x = x, .evt_y = y,
            .flick_vx = 0.0f, .flick_vy = 0.0f,
            .impact_scale = imp,
            .actor_idx = actor_idx,
            .allow_burst = true,
            .dt = dt,
        };
        execute_actions(ev->action_start, ev->action_count, &ctx);
        s_rt.event_cd[i] = (float)ev->cooldown_ms * 0.001f;
    }
}

/* ---------- Effective Actor Evaluation (Bindings + Wobble) ---------- */

typedef struct {
    float    radius;
    float    y_off;
    uint8_t  alpha;
    uint8_t  glow;
    float    wobble;
    uint32_t rgb888;
} v2_eval_actor_t;

static void evaluate_actor_visuals(int idx, v2_eval_actor_t *out)
{
    const v2_actor_spec_t *as = &s_rt.spec.actors[idx];
    const v2_actor_rt_t   *rt = &s_rt.actors[idx];

    float scale = 1.0f;
    float alpha = (float)as->alpha;
    float glow  = (float)as->glow;
    float wobble = rt->wobble_amp;
    float cmix = 0.0f;
    float y_off = 0.0f;

    for (int b = 0; b < as->binding_count && b < BOG_V2_MAX_BINDINGS_PER_ACTOR; b++) {
        const v2_meter_binding_t *mb = &as->bindings[b];
        if (mb->meter_idx >= s_rt.spec.meter_count) continue;
        const v2_meter_spec_t *ms = &s_rt.spec.meters[mb->meter_idx];
        float span = ms->max_val - ms->min_val;
        float t = (span > 1e-4f) ? ((s_rt.meters[mb->meter_idx] - ms->min_val) / span) : 0.0f;
        float e = apply_curve(mb->curve, t);
        float v = mb->at_min + (mb->at_max - mb->at_min) * e;
        switch (mb->property) {
        case V2_BIND_SCALE:       scale = clampf(v, 0.0f, 5.0f); break;
        case V2_BIND_ALPHA:       alpha = clampf(v, 0.0f, 255.0f); break;
        case V2_BIND_GLOW:        glow  = clampf(v, 0.0f, 100.0f); break;
        case V2_BIND_WOBBLE:      wobble = clampf(wobble + v, 0.0f, 1.0f); break;
        case V2_BIND_COLOR_MIX:   cmix  = clampf(v, 0.0f, 1.0f); break;
        case V2_BIND_Y_OFFSET_PX: y_off = clampf(v, -120.0f, 120.0f); break;
        default: break;
        }
    }

    if (s_rt.idle_active && s_rt.spec.idle_enabled) {
        alpha *= s_rt.spec.idle_dim_factor;
        if (s_rt.spec.idle_motion == V2_IDLE_GENTLE_BREATHE) {
            scale *= (1.0f + 0.06f * s_rt.spec.idle_strength * sinf(s_rt.time_s * 1.9f + rt->phase));
        } else if (s_rt.spec.idle_motion == V2_IDLE_FLICKER) {
            scale *= (1.0f + 0.08f * s_rt.spec.idle_strength * sinf(s_rt.time_s * 11.0f + rt->phase * 3.0f));
        }
    }

    out->radius = as->radius_px * scale;
    out->y_off  = y_off;
    out->alpha  = (uint8_t)clampf(alpha, 0.0f, 255.0f);
    out->glow   = (uint8_t)clampf(glow, 0.0f, 100.0f);
    out->wobble = wobble;
    out->rgb888 = (as->flags & V2_ACTOR_FLAG_HAS_COLOR_ALT)
                  ? lerp_rgb888(as->color, as->color_alt, cmix)
                  : as->color;
}

static int hit_test_actor(float tx, float ty)
{
    int best = -1;
    float best_d = 1e9f;
    for (int i = s_rt.spec.actor_count - 1; i >= 0; i--) {
        int idx = s_rt.draw_order[i];
        if (!s_rt.actors[idx].alive) continue;
        v2_eval_actor_t ev;
        evaluate_actor_visuals(idx, &ev);
        float hit_r = ev.radius * 1.25f + 12.0f;
        float d = hypotf(tx - s_rt.actors[idx].x, ty - (s_rt.actors[idx].y + ev.y_off));
        if (d <= hit_r && d < best_d) {
            best = idx;
            best_d = d;
        }
    }
    return best;
}

/* ---------- 120 Hz Capped Fixed-Timestep Physics & Collision Step ---------- */

static void physics_substep(float dt, const bog_input_t *in)
{
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    const float arena_r = (float)sp->arena_radius_px;
    const float damp_factor = expf(-sp->damping * 8.0f * dt);

    for (int i = 0; i < sp->actor_count; i++) {
        const v2_actor_spec_t *as = &sp->actors[i];
        v2_actor_rt_t *rt = &s_rt.actors[i];
        if (!rt->alive) continue;

        /* Wobble decay */
        if (rt->wobble_amp > 0.001f || fabsf(rt->wobble_vel) > 0.001f) {
            rt->wobble_vel *= expf(-6.0f * dt);
            rt->wobble_amp *= expf(-3.5f * dt);
            if (rt->wobble_amp < 0.002f) rt->wobble_amp = 0.0f;
        }

        if (rt->grabbed) continue;

        switch (as->motion) {
        case V2_MOTION_STATIC:
            break;
        case V2_MOTION_BOB: {
            float spd = (as->motion_speed > 0.01f) ? as->motion_speed : 1.0f;
            float amp = as->motion_amplitude_px;
            rt->x = rt->home_x + cosf(s_rt.time_s * spd * 1.3f + rt->phase) * (amp * 0.35f);
            rt->y = rt->home_y + sinf(s_rt.time_s * spd * 2.2f + rt->phase) * amp;
            break;
        }
        case V2_MOTION_ORBIT: {
            float spd = (as->motion_speed > 0.01f) ? as->motion_speed : 1.0f;
            rt->orbit_a += spd * dt;
            float r = rt->orbit_r + sinf(s_rt.time_s * 1.4f + rt->phase) * (as->motion_amplitude_px * 0.25f);
            rt->x = (float)GFX_CX + cosf(rt->orbit_a) * r;
            rt->y = (float)GFX_CY + sinf(rt->orbit_a) * r;
            break;
        }
        case V2_MOTION_PENDULUM: {
            float spd = (as->motion_speed > 0.01f) ? as->motion_speed : 1.0f;
            float ang = sinf(s_rt.time_s * spd * 2.0f + rt->phase) * 0.65f;
            float len = fmaxf(as->motion_amplitude_px, 24.0f);
            rt->x = rt->home_x + sinf(ang) * len;
            rt->y = rt->home_y + (1.0f - cosf(ang)) * len * 0.35f;
            break;
        }
        case V2_MOTION_SPRING_ANCHOR: {
            float tx = rt->home_x + in->tilt_x * 48.0f * sp->tilt_strength;
            float ty = rt->home_y + in->tilt_y * 48.0f * sp->tilt_strength;
            float k = 28.0f + sp->spring_stiffness * 130.0f;
            float cd = 3.0f + sp->spring_damping * 14.0f;
            rt->vx += ((tx - rt->x) * k - rt->vx * cd) * dt;
            rt->vy += ((ty - rt->y) * k - rt->vy * cd) * dt;
            rt->x += rt->vx * dt;
            rt->y += rt->vy * dt;
            break;
        }
        case V2_MOTION_DYNAMIC: {
            float ax = 0.0f, ay = 0.0f;
            switch (sp->gravity_mode) {
            case V2_GRAV_DOWN:
                ay += 720.0f * sp->gravity_strength;
                break;
            case V2_GRAV_TILT:
                ax += in->tilt_x * 940.0f * fmaxf(sp->tilt_strength, sp->gravity_strength);
                ay += in->tilt_y * 940.0f * fmaxf(sp->tilt_strength, sp->gravity_strength);
                break;
            case V2_GRAV_RADIAL_IN: {
                float dx = (float)GFX_CX - rt->x, dy = (float)GFX_CY - rt->y;
                float d = hypotf(dx, dy) + 1.0f;
                ax += (dx / d) * 600.0f * sp->gravity_strength;
                ay += (dy / d) * 600.0f * sp->gravity_strength;
                break;
            }
            case V2_GRAV_RADIAL_OUT: {
                float dx = rt->x - (float)GFX_CX, dy = rt->y - (float)GFX_CY;
                float d = hypotf(dx, dy) + 1.0f;
                ax += (dx / d) * 600.0f * sp->gravity_strength;
                ay += (dy / d) * 600.0f * sp->gravity_strength;
                break;
            }
            case V2_GRAV_NONE:
            default:
                break;
            }
            if (sp->gravity_mode != V2_GRAV_TILT && sp->tilt_strength > 0.01f) {
                ax += in->tilt_x * 640.0f * sp->tilt_strength;
                ay += in->tilt_y * 640.0f * sp->tilt_strength;
            }
            if (s_rt.idle_active && sp->idle_enabled && sp->idle_motion == V2_IDLE_SLOW_DRIFT) {
                ax += cosf(s_rt.time_s * 0.9f + rt->phase) * 35.0f * sp->idle_strength;
                ay += sinf(s_rt.time_s * 0.8f + rt->phase * 1.7f) * 35.0f * sp->idle_strength;
            }
            rt->vx = (rt->vx + ax * dt) * damp_factor;
            rt->vy = (rt->vy + ay * dt) * damp_factor;
            float spd = hypotf(rt->vx, rt->vy);
            if (spd > sp->max_speed_px_s && spd > 0.001f) {
                float s = sp->max_speed_px_s / spd;
                rt->vx *= s;
                rt->vy *= s;
            }
            rt->x += rt->vx * dt;
            rt->y += rt->vy * dt;
            break;
        }
        default:
            break;
        }
    }

    /* Pairwise elastic circle-circle collisions (n <= 16 -> max 120 pairs) */
    if (sp->actor_collisions) {
        const float rest = sp->actor_restitution;
        for (int i = 0; i < sp->actor_count; i++) {
            const v2_actor_spec_t *ai = &sp->actors[i];
            v2_actor_rt_t *ri = &s_rt.actors[i];
            if (!ri->alive || !(ai->flags & V2_ACTOR_FLAG_COLLIDABLE)) continue;
            for (int j = i + 1; j < sp->actor_count; j++) {
                const v2_actor_spec_t *aj = &sp->actors[j];
                v2_actor_rt_t *rj = &s_rt.actors[j];
                if (!rj->alive || !(aj->flags & V2_ACTOR_FLAG_COLLIDABLE)) continue;

                float dx = rj->x - ri->x;
                float dy = rj->y - ri->y;
                float min_d = ai->radius_px + aj->radius_px;
                float d2 = dx * dx + dy * dy;
                if (d2 >= min_d * min_d) continue;

                float d = sqrtf(d2);
                float nx = (d > 0.001f) ? (dx / d) : 1.0f;
                float ny = (d > 0.001f) ? (dy / d) : 0.0f;
                float pen = min_d - d;

                float inv_mi = (ai->motion == V2_MOTION_STATIC || ri->grabbed) ? 0.0f : (1.0f / fmaxf(ai->mass, 0.1f));
                float inv_mj = (aj->motion == V2_MOTION_STATIC || rj->grabbed) ? 0.0f : (1.0f / fmaxf(aj->mass, 0.1f));
                float inv_sum = inv_mi + inv_mj;
                if (inv_sum <= 1e-6f) continue;

                /* Positional separation */
                ri->x -= nx * pen * (inv_mi / inv_sum);
                ri->y -= ny * pen * (inv_mi / inv_sum);
                rj->x += nx * pen * (inv_mj / inv_sum);
                rj->y += ny * pen * (inv_mj / inv_sum);

                /* Normal impulse */
                float rvx = rj->vx - ri->vx;
                float rvy = rj->vy - ri->vy;
                float vn = rvx * nx + rvy * ny;
                if (vn < 0.0f) {
                    float jimp = -(1.0f + rest) * vn / inv_sum;
                    ri->vx -= jimp * inv_mi * nx;
                    ri->vy -= jimp * inv_mi * ny;
                    rj->vx += jimp * inv_mj * nx;
                    rj->vy += jimp * inv_mj * ny;

                    float imp_spd = -vn;
                    float mx = 0.5f * (ri->x + rj->x);
                    float my = 0.5f * (ri->y + rj->y);
                    fire_events(V2_EV_ACTOR_COLLIDE, i, imp_spd, mx, my, dt);
                }
            }
        }
    }

    /* Circular stage rim behaviours */
    for (int i = 0; i < sp->actor_count; i++) {
        const v2_actor_spec_t *as = &sp->actors[i];
        v2_actor_rt_t *rt = &s_rt.actors[i];
        if (!rt->alive || as->motion != V2_MOTION_DYNAMIC) continue;

        /* Check rim pockets first */
        if (sp->rim_behavior == V2_RIM_POCKETS && sp->pocket_count > 0) {
            float cap_r = (float)sp->pocket_radius_px;
            bool potted = false;
            for (int p = 0; p < sp->pocket_count && p < 8; p++) {
                float d = hypotf(rt->x - s_rt.pocket_x[p], rt->y - s_rt.pocket_y[p]);
                if (d < cap_r) {
                    potted = true;
                    float px = s_rt.pocket_x[p], py = s_rt.pocket_y[p];
                    rt->x = px;
                    rt->y = py;
                    fire_events(V2_EV_POCKET_ENTER, i, hypotf(rt->vx, rt->vy), px, py, dt);
                    break;
                }
            }
            if (potted) continue;
        }

        float dx = rt->x - (float)GFX_CX;
        float dy = rt->y - (float)GFX_CY;
        float dist = hypotf(dx, dy);
        float max_d = arena_r - as->radius_px;
        if (max_d < 10.0f) max_d = 10.0f;

        if (dist > max_d && dist > 0.001f) {
            float nx = dx / dist;
            float ny = dy / dist;
            if (sp->rim_behavior == V2_RIM_WRAP) {
                rt->x = (float)GFX_CX - nx * (max_d - 3.0f);
                rt->y = (float)GFX_CY - ny * (max_d - 3.0f);
            } else if (sp->rim_behavior == V2_RIM_ABSORB) {
                rt->x = (float)GFX_CX + nx * max_d;
                rt->y = (float)GFX_CY + ny * max_d;
                rt->vx *= 0.35f;
                rt->vy *= 0.35f;
            } else {
                /* bounce or pockets non-pocket rim */
                rt->x = (float)GFX_CX + nx * max_d;
                rt->y = (float)GFX_CY + ny * max_d;
                float vn = rt->vx * nx + rt->vy * ny;
                if (vn > 0.0f) {
                    rt->vx -= (1.0f + sp->rim_restitution) * vn * nx;
                    rt->vy -= (1.0f + sp->rim_restitution) * vn * ny;
                    fire_events(V2_EV_RIM_COLLIDE, i, vn, rt->x, rt->y, dt);
                }
            }
        }
    }
}

/* ---------- Frame Tick ---------- */

static bool gesture_matches_target(const v2_gesture_spec_t *g, int hit_actor)
{
    if (g->target_kind == V2_TGT_STAGE) return true;
    if (g->target_kind == V2_TGT_ANY_ACTOR) return hit_actor >= 0;
    if (g->target_kind == V2_TGT_ACTOR_IDX) return hit_actor == (int)g->target_actor_idx;
    return false;
}

static void dispatch_gesture(v2_gesture_type_t gtype, int hit_actor,
                             float x, float y, float vx, float vy, float hold_s, float dt)
{
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    for (int i = 0; i < sp->gesture_count; i++) {
        const v2_gesture_spec_t *g = &sp->gestures[i];
        if (g->type != (uint8_t)gtype) continue;
        if (gtype == V2_GEST_HOLD && hold_s < g->hold_min_s) continue;
        if (!gesture_matches_target(g, hit_actor)) continue;

        bool allow_burst = (s_rt.gesture_cd[i] <= 0.0f);
        float imp = (gtype == V2_GEST_FLICK) ? clampf(hypotf(vx, vy) / 850.0f, 0.25f, 1.0f) : 1.0f;
        v2_exec_ctx_t ctx = {
            .evt_x = x, .evt_y = y,
            .flick_vx = vx, .flick_vy = vy,
            .impact_scale = imp,
            .actor_idx = hit_actor,
            .allow_burst = allow_burst,
            .dt = dt,
        };
        execute_actions(g->action_start, g->action_count, &ctx);
        if (allow_burst && g->cooldown_ms > 0) {
            s_rt.gesture_cd[i] = (float)g->cooldown_ms * 0.001f;
        }
    }
}

static void v2_tick_impl(float dt, const bog_input_t *in)
{
    if (!s_rt.valid) return;
    if (dt > 0.05f) dt = 0.05f;
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;
    s_rt.time_s += dt;

    /* Tick cooldowns & actor respawns */
    for (int i = 0; i < sp->gesture_count; i++) {
        if (s_rt.gesture_cd[i] > 0.0f) s_rt.gesture_cd[i] -= dt;
    }
    for (int i = 0; i < sp->event_count; i++) {
        if (s_rt.event_cd[i] > 0.0f) s_rt.event_cd[i] -= dt;
    }
    for (int i = 0; i < sp->actor_count; i++) {
        v2_actor_rt_t *rt = &s_rt.actors[i];
        if (!rt->alive && rt->respawn_t > 0.0f) {
            rt->respawn_t -= dt;
            if (rt->respawn_t <= 0.0f) {
                rt->x = rt->home_x;
                rt->y = rt->home_y;
                rt->vx = 0.0f;
                rt->vy = 0.0f;
                rt->alive = true;
                rt->respawn_t = 0.0f;
                rt->wobble_amp = 0.35f;
            }
        }
    }
    memset(s_rt.meter_driven_this_frame, 0, sizeof(s_rt.meter_driven_this_frame));

    /* Track activity vs idle */
    bool active_input = in->touch_down || in->touch_just_pressed || in->touch_just_released ||
                        in->shake_event || (hypotf(in->tilt_x, in->tilt_y) > 0.32f);
    if (active_input) {
        s_rt.idle_s = 0.0f;
        if (s_rt.idle_active) {
            s_rt.idle_active = false;
            if (sp->face_mode != V2_FACE_NONE) {
                face_show_glyph(FACE_GLYPH_NONE, 0.0f, 0);
                face_set_resting_expr((face_expr_t)sp->face_default_expr);
            }
        }
    } else {
        s_rt.idle_s += dt;
        if (sp->idle_enabled && !s_rt.idle_active && s_rt.idle_s >= sp->idle_after_s) {
            s_rt.idle_active = true;
            if (sp->face_mode != V2_FACE_NONE && sp->idle_face_expr >= 0) {
                face_set_resting_expr((face_expr_t)sp->idle_face_expr);
                face_set_expr((face_expr_t)sp->idle_face_expr, 4.0f);
                if (sp->idle_face_glyph == 1) {
                    face_show_glyph(FACE_GLYPH_ZZZ, 12.0f, 0);
                }
            }
            if (!sp->idle_sound_silent) {
                audio_play_sfx((sfx_id_t)sp->idle_sound, 1.0f, 0.45f);
            }
        }
    }

    /* Touch gestures */
    if (in->touch_just_pressed) {
        s_rt.holding = true;
        s_rt.hold_s = 0.0f;
        s_rt.touched_actor = hit_test_actor(in->touch_x, in->touch_y);
        s_rt.drag_last_x = in->touch_x;
        s_rt.drag_last_y = in->touch_y;
        s_rt.drag_started = false;
        if (s_rt.touched_actor >= 0 && (sp->actors[s_rt.touched_actor].flags & V2_ACTOR_FLAG_DRAGGABLE)) {
            s_rt.actors[s_rt.touched_actor].grabbed = true;
        }
    }

    if (in->touch_down && s_rt.holding) {
        s_rt.hold_s += dt;

        /* Direct grab-drag on draggable actors */
        if (s_rt.touched_actor >= 0 && s_rt.actors[s_rt.touched_actor].grabbed) {
            v2_actor_rt_t *rt = &s_rt.actors[s_rt.touched_actor];
            rt->vx = (in->touch_x - rt->x) / fmaxf(dt, 0.008f);
            rt->vy = (in->touch_y - rt->y) / fmaxf(dt, 0.008f);
            rt->x = in->touch_x;
            rt->y = in->touch_y;
        }

        /* Drag gesture */
        if (hypotf(in->touch_x - s_rt.drag_last_x, in->touch_y - s_rt.drag_last_y) > 5.0f) {
            s_rt.drag_started = true;
            s_rt.drag_last_x = in->touch_x;
            s_rt.drag_last_y = in->touch_y;
            dispatch_gesture(V2_GEST_DRAG, s_rt.touched_actor,
                             in->touch_x, in->touch_y, in->touch_vx, in->touch_vy, s_rt.hold_s, dt);
        }

        /* Hold gesture (skip inflating while target actor is mid-respawn) */
        bool any_respawning = false;
        for (int i = 0; i < sp->actor_count; i++) {
            if (!s_rt.actors[i].alive && s_rt.actors[i].respawn_t > 0.0f) {
                any_respawning = true;
                break;
            }
        }
        if (!any_respawning) {
            dispatch_gesture(V2_GEST_HOLD, s_rt.touched_actor,
                             in->touch_x, in->touch_y, in->touch_vx, in->touch_vy, s_rt.hold_s, dt);
        }
    }

    if (in->touch_just_released) {
        if (s_rt.touched_actor >= 0 && s_rt.touched_actor < sp->actor_count) {
            s_rt.actors[s_rt.touched_actor].grabbed = false;
        }
        float fspd = hypotf(in->touch_vx, in->touch_vy);
        if (fspd > 180.0f) {
            dispatch_gesture(V2_GEST_FLICK, s_rt.touched_actor,
                             in->touch_x, in->touch_y, in->touch_vx, in->touch_vy, s_rt.hold_s, dt);
        }
        dispatch_gesture(V2_GEST_RELEASE, s_rt.touched_actor,
                         in->touch_x, in->touch_y, in->touch_vx, in->touch_vy, s_rt.hold_s, dt);
        s_rt.holding = false;
        s_rt.touched_actor = -1;
    }

    if (in->tap) {
        int hit = hit_test_actor(in->touch_x, in->touch_y);
        dispatch_gesture(V2_GEST_TAP, hit, in->touch_x, in->touch_y, 0.0f, 0.0f, 0.0f, dt);
    }

    if (in->shake_event) {
        dispatch_gesture(V2_GEST_SHAKE, -1, (float)GFX_CX, (float)GFX_CY, 0.0f, 0.0f, 0.0f, dt);
    }

    if (hypotf(in->tilt_x, in->tilt_y) > 0.14f) {
        dispatch_gesture(V2_GEST_TILT, -1, (float)GFX_CX, (float)GFX_CY, in->tilt_x, in->tilt_y, 0.0f, dt);
    }

    /* Update meters (decay / recover) and evaluate meter_gte / meter_lte threshold events */
    for (int m = 0; m < sp->meter_count; m++) {
        const v2_meter_spec_t *ms = &sp->meters[m];
        if (!s_rt.meter_driven_this_frame[m]) {
            if (ms->decay_per_s > 0.0f) {
                s_rt.meters[m] -= ms->decay_per_s * dt;
            }
            if (ms->recover_per_s > 0.0f) {
                float diff = ms->rest_value - s_rt.meters[m];
                float step = ms->recover_per_s * dt;
                if (fabsf(diff) <= step) s_rt.meters[m] = ms->rest_value;
                else s_rt.meters[m] += (diff > 0.0f ? step : -step);
            }
            s_rt.meters[m] = clampf(s_rt.meters[m], ms->min_val, ms->max_val);
        }
    }

    for (int i = 0; i < sp->event_count; i++) {
        const v2_event_spec_t *ev = &sp->events[i];
        if (ev->trigger != V2_EV_METER_GTE && ev->trigger != V2_EV_METER_LTE) continue;
        if (ev->meter_idx < 0 || ev->meter_idx >= sp->meter_count) continue;
        float val = s_rt.meters[ev->meter_idx];
        bool cond = (ev->trigger == V2_EV_METER_GTE)
                    ? (val >= ev->threshold_or_speed)
                    : (val <= ev->threshold_or_speed);
        bool reset_cond = (ev->trigger == V2_EV_METER_GTE)
                          ? (val < ev->threshold_or_speed - 0.02f)
                          : (val > ev->threshold_or_speed + 0.02f);
        if (reset_cond) {
            s_rt.event_latched[i] = false;
        }
        if (cond && (!ev->edge_only || !s_rt.event_latched[i]) && s_rt.event_cd[i] <= 0.0f) {
            s_rt.event_latched[i] = true;
            s_rt.event_cd[i] = (float)ev->cooldown_ms * 0.001f;
            v2_exec_ctx_t ctx = {
                .evt_x = (float)GFX_CX, .evt_y = (float)GFX_CY,
                .flick_vx = 0.0f, .flick_vy = 0.0f,
                .impact_scale = 1.0f,
                .actor_idx = -1,
                .allow_burst = true,
                .dt = dt,
            };
            execute_actions(ev->action_start, ev->action_count, &ctx);
        }
    }

    /* Capped 120 Hz physics substeps */
    s_rt.phys_accum += dt;
    int substeps = 0;
    while (s_rt.phys_accum >= V2_FIXED_DT && substeps < V2_MAX_SUBSTEPS) {
        physics_substep(V2_FIXED_DT, in);
        s_rt.phys_accum -= V2_FIXED_DT;
        substeps++;
    }
    if (s_rt.phys_accum > V2_FIXED_DT * 2.0f) {
        s_rt.phys_accum = 0.0f;
    }

    /* Ambient particle emission */
    for (int e = 0; e < sp->emitter_count; e++) {
        const v2_emitter_spec_t *em = &sp->emitters[e];
        if (em->ambient_rate_per_s <= 0.01f) continue;
        float rate = em->ambient_rate_per_s;
        if (em->ambient_meter_idx >= 0 && em->ambient_meter_idx < sp->meter_count) {
            rate *= clampf(s_rt.meters[em->ambient_meter_idx], 0.0f, 1.0f);
        }
        s_rt.emitter_accum[e] += rate * dt;
        int n = (int)s_rt.emitter_accum[e];
        if (n > 0) {
            s_rt.emitter_accum[e] -= (float)n;
            if (n > 4) n = 4;
            float ex = (float)GFX_CX, ey = (float)GFX_CY;
            if (em->anchor_actor_idx >= 0 && em->anchor_actor_idx < sp->actor_count) {
                ex = s_rt.actors[em->anchor_actor_idx].x;
                ey = s_rt.actors[em->anchor_actor_idx].y;
            }
            spawn_particles_from(e, n, ex, ey);
        }
    }

    /* Particle integration */
    const float arena_r = (float)sp->arena_radius_px;
    for (int i = 0; i < BOG_V2_MAX_PARTICLES; i++) {
        v2_part_rt_t *p = &s_rt.parts[i];
        if (!p->active) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->active = false; continue; }
        const v2_emitter_spec_t *em = &sp->emitters[p->emitter_idx];
        p->vy += em->gravity_y * 380.0f * dt;
        float df = expf(-em->drag * 6.0f * dt);
        p->vx *= df;
        p->vy *= df;
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        if (sp->rim_behavior == V2_RIM_ABSORB) {
            if (hypotf(p->x - (float)GFX_CX, p->y - (float)GFX_CY) > arena_r) {
                p->active = false;
            }
        }
    }

    /* Update Bog Face overlay springs */
    if (sp->face_mode != V2_FACE_NONE) {
        if (sp->face_look_at == V2_LOOK_TOUCH && in->touch_down) {
            face_set_look_target((in->touch_x - (float)GFX_CX) / 180.0f,
                                 (in->touch_y - (float)GFX_CY) / 180.0f);
        } else if (sp->face_look_at == V2_LOOK_TILT) {
            face_set_look_target(in->tilt_x, in->tilt_y);
        } else if (sp->face_look_at == V2_LOOK_PRIMARY_ACTOR && sp->actor_count > 0) {
            int p_idx = (sp->actor_count > 2 && sp->actors[0].motion == V2_MOTION_STATIC)
                        ? (sp->actor_count - 1) : 0;
            face_set_look_target((s_rt.actors[p_idx].x - (float)GFX_CX) / 180.0f,
                                 (s_rt.actors[p_idx].y - (float)GFX_CY) / 180.0f);
        }
        face_tick(dt, in, false);
    }
}

/* ---------- Shape & Frame Renderer ---------- */

static void draw_v2_shape(gfx_ctx_t *g, uint8_t shape, uint8_t style,
                          float x, float y, float r, float aspect, float rot_rad,
                          uint32_t rgb888, uint8_t alpha, uint8_t glow)
{
    if (alpha < 5 || r < 0.8f) return;
    gfx_color_t col = gfx_hex(rgb888);

    /* Lightweight 1-pass soft halo when glow is enabled (capped for high FPS) */
    if (glow > 18 || style == V2_STYLE_GLOW) {
        uint8_t ga = (uint8_t)((float)alpha * ((float)(glow > 25 ? glow : 45) / 100.0f) * 0.22f);
        if (ga > 5) {
            float gr = r * 1.38f;
            if (gr > 135.0f) gr = 135.0f;
            gfx_fill_circle_a(g, x, y, gr, col, ga);
        }
    }

    if (style == V2_STYLE_OUTLINE && shape == V2_SHAPE_CIRCLE) {
        gfx_ring(g, x, y, r, clampf(r * 0.18f, 2.0f, 6.0f), col, alpha);
        return;
    }

    if (style == V2_STYLE_BUBBLE && shape == V2_SHAPE_CIRCLE) {
        uint8_t fill_a = (uint8_t)((int)alpha * 52 / 255);
        gfx_fill_circle_a(g, x, y, r, col, fill_a);
        gfx_ring(g, x, y, r, clampf(r * 0.10f, 2.2f, 5.5f), col, alpha);
        /* Crisp curved bubble specular highlight */
        gfx_arc(g, x, y, r * 0.72f, -2.55f, -1.65f, clampf(r * 0.11f, 2.0f, 5.5f),
                gfx_hex(0xFFFFFF), (uint8_t)((int)alpha * 170 / 255));
        gfx_fill_circle_a(g, x - r * 0.38f, y - r * 0.42f, clampf(r * 0.11f, 2.0f, 8.0f),
                          gfx_hex(0xFFFFFF), (uint8_t)((int)alpha * 195 / 255));
        return;
    }

    switch (shape) {
    case V2_SHAPE_RING:
        gfx_ring(g, x, y, r, clampf(r * 0.26f, 2.0f, 8.0f), col, alpha);
        break;
    case V2_SHAPE_ELLIPSE:
        gfx_fill_ellipse_rot_a(g, x, y, r * aspect, r, rot_rad, col, alpha);
        break;
    case V2_SHAPE_SQUARE:
    case V2_SHAPE_ROUNDED_RECT: {
        float w = r * 1.75f * aspect;
        float h = r * 1.75f;
        float cr = (shape == V2_SHAPE_ROUNDED_RECT) ? (r * 0.42f) : (r * 0.14f);
        gfx_fill_rrect_a(g, x - w * 0.5f, y - h * 0.5f, w, h, cr, col, alpha);
        break;
    }
    case V2_SHAPE_DIAMOND: {
        float ca = cosf(rot_rad), sa = sinf(rot_rad);
        float rx = r * 1.15f * aspect, ry = r * 1.15f;
        float xs[4] = { x + ca * rx, x - sa * ry, x - ca * rx, x + sa * ry };
        float ys[4] = { y + sa * rx, y + ca * ry, y - sa * rx, y - ca * ry };
        gfx_fill_poly_a(g, xs, ys, 4, col, alpha);
        break;
    }
    case V2_SHAPE_TRIANGLE: {
        float xs[3], ys[3];
        for (int k = 0; k < 3; k++) {
            float a = rot_rad - M_PI * 0.5f + (float)k * (TWO_PI / 3.0f);
            xs[k] = x + cosf(a) * r * 1.18f;
            ys[k] = y + sinf(a) * r * 1.18f;
        }
        gfx_fill_poly_a(g, xs, ys, 3, col, alpha);
        break;
    }
    case V2_SHAPE_STAR:
        gfx_draw_star(g, x, y, r * 1.25f, r * 0.52f, rot_rad, col);
        break;
    case V2_SHAPE_HEART:
        gfx_draw_heart(g, x, y, r * 1.55f, col);
        break;
    case V2_SHAPE_CAPSULE: {
        float ca = cosf(rot_rad), sa = sinf(rot_rad);
        float half_len = r * fmaxf(aspect * 0.5f, 0.5f);
        float cap_r = clampf(r * 0.52f, 2.0f, 36.0f);
        gfx_capsule(g, x - ca * half_len, y - sa * half_len,
                    x + ca * half_len, y + sa * half_len, cap_r, col, alpha);
        break;
    }
    case V2_SHAPE_ARC:
        gfx_arc(g, x, y, r, rot_rad - 1.0f, rot_rad + 1.0f, clampf(r * 0.22f, 2.0f, 8.0f), col, alpha);
        break;
    case V2_SHAPE_TEARDROP:
        gfx_draw_teardrop(g, x, y, r, aspect, rot_rad, col, alpha);
        break;
    case V2_SHAPE_CIRCLE:
    default:
        gfx_fill_circle_a(g, x, y, r, col, alpha);
        if (style == V2_STYLE_GLOSSY && r >= 6.0f) {
            /* Subtle dark rim + crisp marble highlight */
            gfx_ring(g, x, y, r - 1.0f, 2.0f, gfx_hex(lerp_rgb888(rgb888, 0x000000, 0.35f)), alpha);
            gfx_fill_circle_a(g, x - r * 0.30f, y - r * 0.32f, r * 0.34f,
                              gfx_hex(lerp_rgb888(rgb888, 0xFFFFFF, 0.55f)), (uint8_t)((int)alpha * 135 / 255));
            gfx_fill_circle_a(g, x - r * 0.34f, y - r * 0.36f, r * 0.16f,
                              gfx_hex(0xFFFFFF), (uint8_t)((int)alpha * 225 / 255));
        }
        break;
    }
}

static void v2_render_impl(gfx_ctx_t *g)
{
    if (!s_rt.valid) {
        gfx_clear(g, gfx_hex(0x060911));
        return;
    }
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;

    /* 1. Fast pre-rendered background blit */
    if (s_bg_cache) {
        memcpy(g->fb, s_bg_cache, (size_t)GFX_W * GFX_H * sizeof(uint16_t));
    } else {
        gfx_clear(g, gfx_hex(sp->bg_color));
    }

    /* 2. Quiet meter ambient visuals */
    for (int m = 0; m < sp->meter_count; m++) {
        const v2_meter_spec_t *ms = &sp->meters[m];
        if (ms->display == V2_MDISP_NONE) continue;
        float span = ms->max_val - ms->min_val;
        float frac = (span > 1e-4f) ? clampf((s_rt.meters[m] - ms->min_val) / span, 0.0f, 1.0f) : 0.0f;
        gfx_color_t mc = gfx_hex(ms->has_color ? ms->display_color : sp->accent_color);
        if (ms->display == V2_MDISP_RIM_ARC && frac > 0.02f) {
            float half_span = frac * M_PI * 0.72f;
            gfx_arc(g, (float)GFX_CX, (float)GFX_CY, (float)sp->arena_radius_px + 2.0f,
                    M_PI * 0.5f - half_span, M_PI * 0.5f + half_span, 5.0f, mc, 165);
        } else if (ms->display == V2_MDISP_SOFT_GLOW && frac > 0.04f) {
            uint8_t a = (uint8_t)(frac * 65.0f);
            gfx_ring(g, (float)GFX_CX, (float)GFX_CY, (float)sp->arena_radius_px - 2.0f, 6.0f, mc, a);
        }
    }

    /* 3. Face overlay behind/above stage if peek_top / overlay_top / overlay_center */
    if (sp->face_mode != V2_FACE_NONE && sp->face_mode != V2_FACE_OVERLAY_BOTTOM) {
        float fy = (sp->face_mode == V2_FACE_PEEK_TOP) ? 108.0f
                 : (sp->face_mode == V2_FACE_OVERLAY_TOP) ? 128.0f
                 : (float)GFX_CY;
        face_render_scaled(g, (float)GFX_CX, fy, sp->face_scale,
                           sp->face_has_tint != 0, sp->face_tint_color, true);
    }

    /* 4. Layer-sorted actors */
    for (int i = 0; i < sp->actor_count; i++) {
        int idx = s_rt.draw_order[i];
        const v2_actor_spec_t *as = &sp->actors[idx];
        const v2_actor_rt_t   *rt = &s_rt.actors[idx];
        if (!rt->alive) continue;

        v2_eval_actor_t ev;
        evaluate_actor_visuals(idx, &ev);

        float rx = rt->x;
        float ry = rt->y + ev.y_off;
        float rad = ev.radius;
        if (ev.wobble > 0.01f) {
            float w = sinf(s_rt.time_s * 24.0f + rt->phase) * ev.wobble;
            rx += w * 4.5f;
            rad *= (1.0f + w * 0.07f);
        }
        draw_v2_shape(g, as->shape, as->style, rx, ry, rad, as->aspect,
                      as->rotation_deg * DEG_TO_RAD, ev.rgb888, ev.alpha, ev.glow);
    }

    /* 5. Particles */
    for (int i = 0; i < BOG_V2_MAX_PARTICLES; i++) {
        const v2_part_rt_t *p = &s_rt.parts[i];
        if (!p->active) continue;
        const v2_emitter_spec_t *em = &sp->emitters[p->emitter_idx];
        float frac = clampf(p->life / p->max_life, 0.0f, 1.0f);
        uint32_t rgb = lerp_rgb888(em->color_end, em->color_start, frac);
        uint8_t a = (uint8_t)(frac * 245.0f);
        float sz = p->size * (0.45f + 0.55f * frac);
        draw_v2_shape(g, em->shape, V2_STYLE_SOLID, p->x, p->y, sz, 1.0f,
                      s_rt.time_s * 2.0f + (float)i, rgb, a, em->glow > 35 ? (uint8_t)(em->glow / 2) : 0);
    }

    /* 6. Face overlay_bottom (drawn on top if requested) */
    if (sp->face_mode == V2_FACE_OVERLAY_BOTTOM) {
        face_render_scaled(g, (float)GFX_CX, 342.0f, sp->face_scale,
                           sp->face_has_tint != 0, sp->face_tint_color, true);
    }

    /* 7. Quiet counter subtle visuals (non-competitive) */
    for (int c = 0; c < sp->counter_count; c++) {
        const v2_counter_spec_t *cs = &sp->counters[c];
        if (cs->display == V2_CDISP_NONE) continue;
        gfx_color_t cc = gfx_hex(cs->has_color ? cs->display_color : sp->accent_color);
        if (cs->display == V2_CDISP_SUBTLE_DOTS) {
            int max_dots = (cs->wrap_at >= 4 && cs->wrap_at <= 24) ? cs->wrap_at : 10;
            int lit = (int)(s_rt.counters[c] % (uint32_t)(max_dots + 1));
            float span = 0.095f * (float)(max_dots - 1);
            float a0 = M_PI * 0.5f - span * 0.5f;
            float r = (float)sp->arena_radius_px - 10.0f;
            for (int d = 0; d < max_dots; d++) {
                float a = a0 + (float)d * 0.095f;
                float dx = (float)GFX_CX + cosf(a) * r;
                float dy = (float)GFX_CY + sinf(a) * r;
                gfx_fill_circle_a(g, dx, dy, (d < lit) ? 3.5f : 2.2f, cc, (d < lit) ? 200 : 50);
            }
        } else if (cs->display == V2_CDISP_CORNER_TALLY) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%lu", (unsigned long)s_rt.counters[c]);
            int tw = (int)strlen(buf) * 12;
            gfx_draw_text_a(g, GFX_CX - tw / 2, 412, buf, 2, cc, 150);
        }
    }
}

/* ---------- Slot Create / Destroy & Descriptor Table ---------- */

static void v2_create_slot(int slot)
{
    memset(&s_rt, 0, sizeof(s_rt));
    s_rt.slot = slot;
    s_rt.touched_actor = -1;

    if (slot < 0 || slot >= BOG_V2_MAX_SLOTS || !s_specs[slot].used) {
        s_rt.valid = false;
        return;
    }

    s_rt.spec = s_specs[slot];
    s_rt.valid = true;
    const bog_fidget_v2_spec_t *sp = &s_rt.spec;

    /* Initialize meters & counters */
    for (int m = 0; m < sp->meter_count; m++) {
        s_rt.meters[m] = clampf(sp->meters[m].initial, sp->meters[m].min_val, sp->meters[m].max_val);
    }

    /* Initialize actors */
    const float ar = (float)sp->arena_radius_px;
    for (int i = 0; i < sp->actor_count; i++) {
        const v2_actor_spec_t *as = &sp->actors[i];
        v2_actor_rt_t *rt = &s_rt.actors[i];
        rt->home_x = (float)GFX_CX + as->x * ar;
        rt->home_y = (float)GFX_CY + as->y * ar;
        rt->x = rt->home_x;
        rt->y = rt->home_y;
        rt->orbit_r = hypotf(rt->home_x - (float)GFX_CX, rt->home_y - (float)GFX_CY);
        rt->orbit_a = atan2f(rt->home_y - (float)GFX_CY, rt->home_x - (float)GFX_CX);
        rt->phase = (float)i * 1.13f;
        rt->alive = true;
        s_rt.draw_order[i] = (uint8_t)i;
    }

    /* Insertion sort draw order by actor layer 0..7 */
    for (int i = 1; i < sp->actor_count; i++) {
        uint8_t key = s_rt.draw_order[i];
        int k = i - 1;
        while (k >= 0 && sp->actors[s_rt.draw_order[k]].layer > sp->actors[key].layer) {
            s_rt.draw_order[k + 1] = s_rt.draw_order[k];
            k--;
        }
        s_rt.draw_order[k + 1] = key;
    }

    /* Precompute pockets & background cache */
    compute_pockets();
    build_bg_cache();

    /* Configure Bog Face overlay if enabled */
    if (sp->face_mode != V2_FACE_NONE) {
        face_show_glyph(FACE_GLYPH_NONE, 0.0f, 0);
        face_set_resting_expr((face_expr_t)sp->face_default_expr);
        face_set_expr((face_expr_t)sp->face_default_expr, 0.8f);
    }

    ESP_LOGI(TAG, "Entered V2 fidget slot %d '%s' (actors=%u, pbudget=%u, meters=%u, face=%u)",
             slot, sp->name, sp->actor_count, sp->particle_budget, sp->meter_count, sp->face_mode);
}

static void v2_destroy_impl(void)
{
    if (s_bg_cache) {
        free(s_bg_cache);
        s_bg_cache = NULL;
    }
    if (s_rt.valid && s_rt.spec.face_mode != V2_FACE_NONE) {
        face_show_glyph(FACE_GLYPH_NONE, 0.0f, 0);
        face_set_resting_expr(FACE_NEUTRAL);
    }
    s_rt.valid = false;
    s_rt.holding = false;
    s_rt.touched_actor = -1;
}

#define DEFINE_V2_SLOT(N)                                                       \
    static void v2_create_##N(void) { v2_create_slot(N); }                      \
    static void v2_tick_##N(float dt, const bog_input_t *in) { v2_tick_impl(dt, in); } \
    static void v2_render_##N(gfx_ctx_t *g) { v2_render_impl(g); }              \
    static void v2_destroy_##N(void) { v2_destroy_impl(); }

DEFINE_V2_SLOT(0)
DEFINE_V2_SLOT(1)
DEFINE_V2_SLOT(2)
DEFINE_V2_SLOT(3)
DEFINE_V2_SLOT(4)
DEFINE_V2_SLOT(5)
DEFINE_V2_SLOT(6)
DEFINE_V2_SLOT(7)

static fidget_desc_t s_v2_descs[BOG_V2_MAX_SLOTS] = {
    { "V2 1", "*", 0x35C74A, v2_create_0, v2_tick_0, v2_render_0, v2_destroy_0 },
    { "V2 2", "*", 0x35C74A, v2_create_1, v2_tick_1, v2_render_1, v2_destroy_1 },
    { "V2 3", "*", 0x35C74A, v2_create_2, v2_tick_2, v2_render_2, v2_destroy_2 },
    { "V2 4", "*", 0x35C74A, v2_create_3, v2_tick_3, v2_render_3, v2_destroy_3 },
    { "V2 5", "*", 0x35C74A, v2_create_4, v2_tick_4, v2_render_4, v2_destroy_4 },
    { "V2 6", "*", 0x35C74A, v2_create_5, v2_tick_5, v2_render_5, v2_destroy_5 },
    { "V2 7", "*", 0x35C74A, v2_create_6, v2_tick_6, v2_render_6, v2_destroy_6 },
    { "V2 8", "*", 0x35C74A, v2_create_7, v2_tick_7, v2_render_7, v2_destroy_7 },
};

void fidget_v2_sync_descs(void)
{
    for (int i = 0; i < BOG_V2_MAX_SLOTS; i++) {
        if (s_specs[i].used && s_specs[i].name[0] != '\0') {
            strlcpy(s_desc_names[i], s_specs[i].name, sizeof(s_desc_names[i]));
            s_v2_descs[i].accent_hex = s_specs[i].accent_color;
        } else {
            snprintf(s_desc_names[i], sizeof(s_desc_names[i]), "V2 %d", i + 1);
            s_v2_descs[i].accent_hex = 0x35C74A;
        }
        s_v2_descs[i].name = s_desc_names[i];
        s_v2_descs[i].icon_glyph = "*";
    }
}

const fidget_desc_t *fidget_v2_get_desc(int slot)
{
    if (slot < 0 || slot >= BOG_V2_MAX_SLOTS || !s_specs[slot].used) return NULL;
    return &s_v2_descs[slot];
}
