#include "core/storage.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "bog_nvs";
static const char *NVS_NS = "bog_cfg";

static const uint32_t s_accent_palette[BOG_ACCENT_COUNT] = {
    0x00F5D4, /* Mint */
    0x38BDF8, /* Sky */
    0xFF5C8A, /* Rose */
    0xFFD166, /* Amber */
    0xA78BFA, /* Violet */
    0x4ADE80, /* Lime */
    0xFFD700, /* Gold (unlockable at 7 days) */
};

static bog_config_t s_cfg;
static bool  s_stats_dirty = false;
static float s_stats_dirty_t = 0.0f;

static void load_str(nvs_handle_t h, const char *key, char *dst, size_t max_len)
{
    size_t len = max_len;
    if (nvs_get_str(h, key, dst, &len) != ESP_OK) {
        dst[0] = '\0';
    }
}

static void sanitize_order(uint8_t *ord, int in_count)
{
    uint64_t seen = 0;
    uint8_t out[BOG_MAX_FIDGETS];
    int pos = 0;

    if (ord && in_count > 0) {
        int lim = (in_count > BOG_MAX_FIDGETS) ? BOG_MAX_FIDGETS : in_count;
        for (int i = 0; i < lim; i++) {
            uint8_t id = ord[i];
            if (id < BOG_MAX_FIDGETS && !(seen & (1ULL << id))) {
                seen |= (1ULL << id);
                out[pos++] = id;
            }
        }
    }
    for (int id = 0; id < BOG_MAX_FIDGETS && pos < BOG_MAX_FIDGETS; id++) {
        if (!(seen & (1ULL << id))) {
            seen |= (1ULL << id);
            out[pos++] = (uint8_t)id;
        }
    }
    memcpy(s_cfg.fidget_order, out, BOG_MAX_FIDGETS);
}

void storage_clamp_custom(bog_custom_fidget_t *c)
{
    c->name[sizeof(c->name) - 1] = '\0';
    c->prompt[sizeof(c->prompt) - 1] = '\0';
    if (c->name[0] == '\0') strlcpy(c->name, "Custom", sizeof(c->name));
    if (c->engine >= CUSTOM_ENGINE_COUNT) c->engine = CUSTOM_ENGINE_ORBIT;
    if (c->shape >= CUSTOM_SHAPE_COUNT)   c->shape = CUSTOM_SHAPE_CIRCLE;
    if (c->sound >= CUSTOM_SOUND_COUNT)   c->sound = CUSTOM_SOUND_CHIME;
    if (c->touch_mode >= CUSTOM_TOUCH_COUNT) c->touch_mode = CUSTOM_TOUCH_ATTRACT;
    if (c->count < 4) c->count = 4;
    if (c->count > 48) c->count = 48;
    if (c->speed < 10) c->speed = 10;
    if (c->speed > 100) c->speed = 100;
    if (c->size < 10) c->size = 10;
    if (c->size > 100) c->size = 100;
    if (c->symmetry != 1 && c->symmetry != 2 && c->symmetry != 4 &&
        c->symmetry != 6 && c->symmetry != 8) {
        c->symmetry = 1;
    }
    if (c->tilt_react > 100) c->tilt_react = 100;
    if (c->glow > 100) c->glow = 100;
    if (c->haptic > 9) c->haptic = 0;
    c->color1 &= 0xFFFFFFU;
    c->color2 &= 0xFFFFFFU;
    c->bg_hex &= 0xFFFFFFU;
}

static void save_layout_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "fid_ord41", s_cfg.fidget_order, BOG_MAX_FIDGETS);
        nvs_set_u64(h, "fid_mask64", s_cfg.fidget_enabled_mask);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_custom_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "custom_fids", s_cfg.custom, sizeof(s_cfg.custom));
        nvs_set_blob(h, "fid_ord41", s_cfg.fidget_order, BOG_MAX_FIDGETS);
        nvs_set_u64(h, "fid_mask64", s_cfg.fidget_enabled_mask);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_unlock_stats_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "tot_taps",  s_cfg.total_taps);
        nvs_set_u32(h, "last_day",  s_cfg.last_used_day);
        nvs_set_u32(h, "strk_days", s_cfg.streak_days);
        nvs_set_u32(h, "unl_flags", s_cfg.unlock_flags);
        nvs_commit(h);
        nvs_close(h);
    }
    s_stats_dirty = false;
    s_stats_dirty_t = 0.0f;
}

void storage_init(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.last_fidget = 0;
    s_cfg.flappy_best = 0;
    s_cfg.total_fidgets = 0;
    s_cfg.volume = 68;
    s_cfg.brightness = 95;
    s_cfg.accent_idx = 0;
    s_cfg.muted = false;
    s_cfg.sleep_mode = 0;
    s_cfg.haptics_enabled = false;
    s_cfg.haptics_intensity = 80;
    for (int i = 0; i < BOG_MAX_FIDGETS; i++) s_cfg.fidget_order[i] = (uint8_t)i;
    s_cfg.fidget_enabled_mask = 0xFFFFFFFFULL; /* 32 built-ins enabled by default */

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_i32(h, "last_fidget", &s_cfg.last_fidget);
        nvs_get_i32(h, "flappy_best", &s_cfg.flappy_best);
        nvs_get_u32(h, "tot_fidget",  &s_cfg.total_fidgets);
        nvs_get_u32(h, "tot_taps",    &s_cfg.total_taps);
        nvs_get_u32(h, "last_day",    &s_cfg.last_used_day);
        nvs_get_u32(h, "strk_days",   &s_cfg.streak_days);
        nvs_get_u32(h, "unl_flags",   &s_cfg.unlock_flags);
        uint8_t v = 0;
        if (nvs_get_u8(h, "volume", &v) == ESP_OK && v <= 100) s_cfg.volume = v;
        if (nvs_get_u8(h, "bright", &v) == ESP_OK && v >= 15 && v <= 100) s_cfg.brightness = v;
        if (nvs_get_u8(h, "accent", &v) == ESP_OK && v < BOG_ACCENT_COUNT) s_cfg.accent_idx = v;
        if (s_cfg.accent_idx == BOG_ACCENT_GOLD_IDX && !(s_cfg.unlock_flags & BOG_UNLOCK_GOLD_ACCENT)) {
            s_cfg.accent_idx = 0;
        }
        if (nvs_get_u8(h, "muted", &v) == ESP_OK) s_cfg.muted = (v != 0);
        if (nvs_get_u8(h, "sleep_m", &v) == ESP_OK && v <= 2) s_cfg.sleep_mode = v;
        if (nvs_get_u8(h, "hap_en", &v) == ESP_OK) s_cfg.haptics_enabled = (v != 0);
        if (nvs_get_u8(h, "hap_int", &v) == ESP_OK && v <= 100) s_cfg.haptics_intensity = v;

        /* Load 64-bit mask (with automatic fallback from legacy 32-bit mask) */
        uint64_t mask64 = 0xFFFFFFFFULL;
        if (nvs_get_u64(h, "fid_mask64", &mask64) == ESP_OK) {
            s_cfg.fidget_enabled_mask = mask64;
        } else {
            uint32_t mask32 = 0xFFFFFFFFU;
            if (nvs_get_u32(h, "fid_mask", &mask32) == ESP_OK) {
                s_cfg.fidget_enabled_mask = (uint64_t)mask32;
            }
        }

        /* Load 41-slot order (with automatic fallback from legacy 40-slot / 32-slot order) */
        uint8_t tmp_ord[BOG_MAX_FIDGETS];
        size_t blen = sizeof(tmp_ord);
        if (nvs_get_blob(h, "fid_ord41", tmp_ord, &blen) == ESP_OK && blen > 0) {
            sanitize_order(tmp_ord, (int)blen);
        } else {
            blen = sizeof(tmp_ord);
            if (nvs_get_blob(h, "fid_ord40", tmp_ord, &blen) == ESP_OK && blen > 0) {
                sanitize_order(tmp_ord, (int)blen);
            } else {
                blen = BOG_BUILTIN_FIDGETS;
                if (nvs_get_blob(h, "fid_order", tmp_ord, &blen) == ESP_OK && blen == BOG_BUILTIN_FIDGETS) {
                    sanitize_order(tmp_ord, (int)blen);
                }
            }
        }

        /* Load custom fidgets */
        size_t clen = sizeof(s_cfg.custom);
        if (nvs_get_blob(h, "custom_fids", s_cfg.custom, &clen) == ESP_OK && clen == sizeof(s_cfg.custom)) {
            for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
                if (s_cfg.custom[i].used) {
                    storage_clamp_custom(&s_cfg.custom[i]);
                } else {
                    s_cfg.fidget_enabled_mask &= ~(1ULL << (BOG_BUILTIN_FIDGETS + i));
                }
            }
        } else {
            memset(s_cfg.custom, 0, sizeof(s_cfg.custom));
        }

        if (!(s_cfg.unlock_flags & BOG_UNLOCK_GOLD_BUBBLES)) {
            s_cfg.fidget_enabled_mask &= ~(1ULL << BOG_GOLD_BUBBLES_ID);
        }

        load_str(h, "wifi_ssid", s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
        load_str(h, "wifi_pass", s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass));
        nvs_close(h);
    }

    ESP_LOGI(TAG, "Loaded NVS: vol=%u bright=%u accent=%u custom=%d taps=%lu days=%lu unl=0x%lx ssid='%s'",
             s_cfg.volume, s_cfg.brightness, s_cfg.accent_idx,
             storage_custom_count(), (unsigned long)s_cfg.total_taps,
             (unsigned long)s_cfg.streak_days, (unsigned long)s_cfg.unlock_flags,
             s_cfg.wifi_ssid);
}

const bog_config_t *storage_get(void)
{
    return &s_cfg;
}

uint32_t storage_accent_hex_for(uint8_t idx)
{
    if (idx >= BOG_ACCENT_COUNT) idx = 0;
    return s_accent_palette[idx];
}

uint32_t storage_get_accent_hex(void)
{
    return storage_accent_hex_for(s_cfg.accent_idx);
}

void storage_set_prefs(uint8_t volume, uint8_t brightness, uint8_t accent_idx, bool muted, uint8_t sleep_mode)
{
    if (volume > 100) volume = 100;
    if (brightness < 15) brightness = 15;
    if (brightness > 100) brightness = 100;
    if (accent_idx >= BOG_ACCENT_COUNT) accent_idx = 0;
    if (accent_idx == BOG_ACCENT_GOLD_IDX && !storage_has_unlock(BOG_UNLOCK_GOLD_ACCENT)) {
        accent_idx = 0;
    }
    if (sleep_mode > 2) sleep_mode = 0;

    s_cfg.volume = volume;
    s_cfg.brightness = brightness;
    s_cfg.accent_idx = accent_idx;
    s_cfg.muted = muted;
    s_cfg.sleep_mode = sleep_mode;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "volume", volume);
        nvs_set_u8(h, "bright", brightness);
        nvs_set_u8(h, "accent", accent_idx);
        nvs_set_u8(h, "muted", muted ? 1 : 0);
        nvs_set_u8(h, "sleep_m", sleep_mode);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_set_haptics(bool enabled, uint8_t intensity)
{
    if (intensity > 100) intensity = 100;
    s_cfg.haptics_enabled = enabled;
    s_cfg.haptics_intensity = intensity;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "hap_en", enabled ? 1 : 0);
        nvs_set_u8(h, "hap_int", intensity);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_set_fidget_layout(const uint8_t *order, int count, uint64_t enabled_mask)
{
    if (order && count > 0) {
        sanitize_order((uint8_t *)order, count);
    }
    /* Never enable unused custom slots or locked unlockables */
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (!s_cfg.custom[i].used) {
            enabled_mask &= ~(1ULL << (BOG_BUILTIN_FIDGETS + i));
        }
    }
    if (!storage_has_unlock(BOG_UNLOCK_GOLD_BUBBLES)) {
        enabled_mask &= ~(1ULL << BOG_GOLD_BUBBLES_ID);
    }
    s_cfg.fidget_enabled_mask = enabled_mask;
    save_layout_nvs();
}

void storage_reset_fidget_layout(void)
{
    uint8_t def_ord[BOG_MAX_FIDGETS];
    int pos = 0;
    /* Put active custom fidgets first, then unlocked bonus fidget, then built-ins 0..31, then unused slots */
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (s_cfg.custom[i].used) def_ord[pos++] = (uint8_t)(BOG_BUILTIN_FIDGETS + i);
    }
    if (storage_has_unlock(BOG_UNLOCK_GOLD_BUBBLES)) {
        def_ord[pos++] = (uint8_t)BOG_GOLD_BUBBLES_ID;
    }
    for (int i = 0; i < BOG_BUILTIN_FIDGETS; i++) {
        def_ord[pos++] = (uint8_t)i;
    }
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (!s_cfg.custom[i].used) def_ord[pos++] = (uint8_t)(BOG_BUILTIN_FIDGETS + i);
    }
    if (!storage_has_unlock(BOG_UNLOCK_GOLD_BUBBLES)) {
        def_ord[pos++] = (uint8_t)BOG_GOLD_BUBBLES_ID;
    }
    uint64_t mask = 0xFFFFFFFFULL;
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (s_cfg.custom[i].used) mask |= (1ULL << (BOG_BUILTIN_FIDGETS + i));
    }
    if (storage_has_unlock(BOG_UNLOCK_GOLD_BUBBLES)) {
        mask |= (1ULL << BOG_GOLD_BUBBLES_ID);
    }
    storage_set_fidget_layout(def_ord, BOG_MAX_FIDGETS, mask);
}

int storage_save_custom_fidget(int slot, const bog_custom_fidget_t *spec)
{
    if (!spec) return -1;
    bool is_new = false;
    if (slot < 0) {
        for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
            if (!s_cfg.custom[i].used) {
                slot = i;
                is_new = true;
                break;
            }
        }
        if (slot < 0) return -1; /* all 8 slots full */
    } else if (slot >= BOG_MAX_CUSTOM) {
        return -1;
    } else {
        is_new = (s_cfg.custom[slot].used == 0);
    }

    bog_custom_fidget_t copy = *spec;
    copy.used = 1;
    storage_clamp_custom(&copy);
    s_cfg.custom[slot] = copy;

    uint8_t fid = (uint8_t)(BOG_BUILTIN_FIDGETS + slot);
    s_cfg.fidget_enabled_mask |= (1ULL << fid);

    if (is_new) {
        /* Place newly created custom fidget at the very top of the homepage order! */
        uint8_t new_ord[BOG_MAX_FIDGETS];
        int pos = 0;
        new_ord[pos++] = fid;
        for (int i = 0; i < BOG_MAX_FIDGETS && pos < BOG_MAX_FIDGETS; i++) {
            if (s_cfg.fidget_order[i] != fid) {
                new_ord[pos++] = s_cfg.fidget_order[i];
            }
        }
        sanitize_order(new_ord, pos);
    }

    save_custom_nvs();
    ESP_LOGI(TAG, "Saved custom fidget slot %d (id=%u): '%s' engine=%u",
             slot, (unsigned)fid, copy.name, copy.engine);
    return slot;
}

bool storage_delete_custom_fidget(int slot)
{
    if (slot < 0 || slot >= BOG_MAX_CUSTOM) return false;
    if (!s_cfg.custom[slot].used) return false;

    memset(&s_cfg.custom[slot], 0, sizeof(s_cfg.custom[slot]));
    uint8_t fid = (uint8_t)(BOG_BUILTIN_FIDGETS + slot);
    s_cfg.fidget_enabled_mask &= ~(1ULL << fid);
    save_custom_nvs();
    ESP_LOGI(TAG, "Deleted custom fidget slot %d (id=%u)", slot, (unsigned)fid);
    return true;
}

int storage_custom_count(void)
{
    int n = 0;
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (s_cfg.custom[i].used) n++;
    }
    return n;
}

void storage_set_last_fidget(int32_t idx)
{
    if (s_cfg.last_fidget == idx) return;
    s_cfg.last_fidget = idx;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "last_fidget", idx);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_set_flappy_best(int32_t best)
{
    if (best <= s_cfg.flappy_best) return;
    s_cfg.flappy_best = best;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "flappy_best", best);
        nvs_commit(h);
        nvs_close(h);
    }
}

uint32_t storage_inc_total_fidgets(void)
{
    s_cfg.total_fidgets++;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "tot_fidget", s_cfg.total_fidgets);
        nvs_commit(h);
        nvs_close(h);
    }
    return s_cfg.total_fidgets;
}

bool storage_has_unlock(uint32_t flag)
{
    return (s_cfg.unlock_flags & flag) == flag;
}

uint32_t storage_record_interaction(uint32_t current_day)
{
    s_cfg.total_taps++;
    bool day_changed = false;

    if (current_day > 0 && current_day != s_cfg.last_used_day) {
        /* If upgrading synthetic offline day 1 to a real calendar day within 12h of boot,
         * adopt the real calendar day without double-counting the same session. */
        int64_t up_s = esp_timer_get_time() / 1000000LL;
        if (s_cfg.last_used_day == 1 && current_day > 10000 && up_s < 43200) {
            s_cfg.last_used_day = current_day;
            day_changed = true;
        } else {
            s_cfg.last_used_day = current_day;
            s_cfg.streak_days++;
            day_changed = true;
        }
    }

    uint32_t newly = 0;
    if (!(s_cfg.unlock_flags & BOG_UNLOCK_STAR_FACE) && s_cfg.total_taps >= BOG_TAPS_STAR_FACE) {
        s_cfg.unlock_flags |= BOG_UNLOCK_STAR_FACE;
        newly |= BOG_UNLOCK_STAR_FACE;
        ESP_LOGI(TAG, "UNLOCKED: Star-Eyes Face at %lu taps!", (unsigned long)s_cfg.total_taps);
    }
    if (!(s_cfg.unlock_flags & BOG_UNLOCK_GOLD_BUBBLES) && s_cfg.total_taps >= BOG_TAPS_GOLD_BUBBLES) {
        s_cfg.unlock_flags |= BOG_UNLOCK_GOLD_BUBBLES;
        newly |= BOG_UNLOCK_GOLD_BUBBLES;
        /* Auto-enable Golden Bubbles and place it at the front of the fidget order */
        s_cfg.fidget_enabled_mask |= (1ULL << BOG_GOLD_BUBBLES_ID);
        uint8_t new_ord[BOG_MAX_FIDGETS];
        int pos = 0;
        new_ord[pos++] = (uint8_t)BOG_GOLD_BUBBLES_ID;
        for (int i = 0; i < BOG_MAX_FIDGETS && pos < BOG_MAX_FIDGETS; i++) {
            if (s_cfg.fidget_order[i] != BOG_GOLD_BUBBLES_ID) {
                new_ord[pos++] = s_cfg.fidget_order[i];
            }
        }
        sanitize_order(new_ord, pos);
        save_layout_nvs();
        ESP_LOGI(TAG, "UNLOCKED: Golden Bubbles at %lu taps!", (unsigned long)s_cfg.total_taps);
    }
    if (!(s_cfg.unlock_flags & BOG_UNLOCK_GOLD_ACCENT) && s_cfg.streak_days >= BOG_DAYS_GOLD_ACCENT) {
        s_cfg.unlock_flags |= BOG_UNLOCK_GOLD_ACCENT;
        newly |= BOG_UNLOCK_GOLD_ACCENT;
        ESP_LOGI(TAG, "UNLOCKED: Gold Accent at %lu days!", (unsigned long)s_cfg.streak_days);
    }

    if (newly != 0 || day_changed || (s_cfg.total_taps % 5U) == 0) {
        save_unlock_stats_nvs();
    } else {
        s_stats_dirty = true;
        s_stats_dirty_t = 0.0f;
    }
    return newly;
}

void storage_tick_flush(float dt)
{
    if (!s_stats_dirty) return;
    s_stats_dirty_t += dt;
    if (s_stats_dirty_t >= 2.0f) {
        save_unlock_stats_nvs();
    }
}

void storage_flush_stats(void)
{
    if (s_stats_dirty) {
        save_unlock_stats_nvs();
    }
}

void storage_apply_design(const uint8_t *order, int order_count, uint64_t enabled_mask,
                          const bog_custom_fidget_t customs[BOG_MAX_CUSTOM],
                          uint8_t volume, uint8_t brightness, uint8_t accent_idx,
                          bool muted, uint8_t sleep_mode,
                          bool haptics_enabled, uint8_t haptics_intensity)
{
    /* 1. Replace custom slots 0..BOG_MAX_CUSTOM-1 */
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (customs && customs[i].used) {
            bog_custom_fidget_t c = customs[i];
            c.used = 1;
            storage_clamp_custom(&c);
            s_cfg.custom[i] = c;
        } else {
            memset(&s_cfg.custom[i], 0, sizeof(s_cfg.custom[i]));
        }
    }

    /* 2. Apply order and enabled mask (strictly masking unused customs & locked unlockables) */
    sanitize_order((uint8_t *)order, order_count);
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (!s_cfg.custom[i].used) {
            enabled_mask &= ~(1ULL << (BOG_BUILTIN_FIDGETS + i));
        }
    }
    if (!storage_has_unlock(BOG_UNLOCK_GOLD_BUBBLES)) {
        enabled_mask &= ~(1ULL << BOG_GOLD_BUBBLES_ID);
    }
    s_cfg.fidget_enabled_mask = enabled_mask;

    /* 3. Apply preferences & haptics */
    if (volume > 100) volume = 100;
    if (brightness < 15) brightness = 15;
    if (brightness > 100) brightness = 100;
    if (accent_idx >= BOG_ACCENT_COUNT) accent_idx = 0;
    if (accent_idx == BOG_ACCENT_GOLD_IDX && !storage_has_unlock(BOG_UNLOCK_GOLD_ACCENT)) {
        accent_idx = 0;
    }
    if (sleep_mode > 2) sleep_mode = 0;
    if (haptics_intensity > 100) haptics_intensity = 100;

    s_cfg.volume = volume;
    s_cfg.brightness = brightness;
    s_cfg.accent_idx = accent_idx;
    s_cfg.muted = muted;
    s_cfg.sleep_mode = sleep_mode;
    s_cfg.haptics_enabled = haptics_enabled;
    s_cfg.haptics_intensity = haptics_intensity;

    /* 4. Single NVS transaction commit */
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "custom_fids", s_cfg.custom, sizeof(s_cfg.custom));
        nvs_set_blob(h, "fid_ord41",   s_cfg.fidget_order, BOG_MAX_FIDGETS);
        nvs_set_u64(h,  "fid_mask64",  s_cfg.fidget_enabled_mask);
        nvs_set_u8(h,   "volume",      s_cfg.volume);
        nvs_set_u8(h,   "bright",      s_cfg.brightness);
        nvs_set_u8(h,   "accent",      s_cfg.accent_idx);
        nvs_set_u8(h,   "muted",       s_cfg.muted ? 1 : 0);
        nvs_set_u8(h,   "sleep_m",     s_cfg.sleep_mode);
        nvs_set_u8(h,   "hap_en",      s_cfg.haptics_enabled ? 1 : 0);
        nvs_set_u8(h,   "hap_int",     s_cfg.haptics_intensity);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_set_wifi(const char *ssid, const char *pass)
{
    strlcpy(s_cfg.wifi_ssid, ssid ? ssid : "", sizeof(s_cfg.wifi_ssid));
    strlcpy(s_cfg.wifi_pass, pass ? pass : "", sizeof(s_cfg.wifi_pass));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "wifi_ssid", s_cfg.wifi_ssid);
        nvs_set_str(h, "wifi_pass", s_cfg.wifi_pass);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_clear_net(void)
{
    storage_set_wifi("", "");
}
