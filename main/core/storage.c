#include "core/storage.h"
#include "web/wifi_prov.h"
#include "fidgets/fidget_catalogue.h"
#include "fidgets/fidget_v2.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "bog_nvs";
static const char *NVS_NS = "bog_cfg";

static const uint32_t s_accent_palette[BOG_ACCENT_COUNT] = {
    0x00F5D4, /* 0: Mint / Cyan */
    0x38BDF8, /* 1: Sky */
    0xFF5C8A, /* 2: Rose / Pink */
    0xFFD166, /* 3: Amber / Yellow */
    0xA78BFA, /* 4: Violet / Purple */
    0x35C74A, /* 5: Bog Green */
    0xFFD700, /* 6: Gold (unlockable at 7 days or rare Gold egg) */
};

static const bog_personality_info_t s_personalities[BOG_PERS_MAX] = {
    { BOG_PERS_CLASSIC, "Classic", "green",  0x35C74A, 0x7CF29C, 0x1D7A2C, 0x35C74A, 5, false },
    { BOG_PERS_BERRY,   "Berry",   "pink",   0xFF5C8A, 0xFFA6C1, 0xB82557, 0xFF5C8A, 2, false },
    { BOG_PERS_OCEAN,   "Ocean",   "blue",   0x22D3EE, 0x99F6E4, 0x0284C7, 0x22D3EE, 0, false },
    { BOG_PERS_SUNSET,  "Sunset",  "orange", 0xFF7A2F, 0xFFC078, 0xC2410C, 0xFF7A2F, 3, false },
    { BOG_PERS_GRAPE,   "Grape",   "purple", 0xA78BFA, 0xDDD6FE, 0x6D28D9, 0xA78BFA, 4, false },
    { BOG_PERS_SUNNY,   "Sunny",   "yellow", 0xFFD166, 0xFFF3B0, 0xD97706, 0xFFD166, 3, false },
    { BOG_PERS_GOLD,    "Gold",    "gold",   0xFFD700, 0xFFF7CC, 0xB45309, 0xFFD700, 6, true  },
};

static bog_config_t s_cfg;
static volatile bool s_factory_resetting = false;
static bool  s_stats_dirty = false;
static float s_stats_dirty_t = 0.0f;

static void generate_uuid_v4(uint8_t out[16])
{
    esp_fill_random(out, 16);
    out[6] = (uint8_t)((out[6] & 0x0FU) | 0x40U); /* UUID version 4 */
    out[8] = (uint8_t)((out[8] & 0x3FU) | 0x80U); /* RFC 4122 variant */
}

static bool uuid_is_zero(const uint8_t id[16])
{
    for (int i = 0; i < 16; i++) {
        if (id[i] != 0) return false;
    }
    return true;
}

bool storage_validate_bogpass_nick(const char *nick, char *err_buf, size_t err_sz)
{
    if (!nick) {
        if (err_buf && err_sz) strlcpy(err_buf, "Please enter a name for your Bog.", err_sz);
        return false;
    }
    size_t len = strlen(nick);
    if (len == 0) {
        if (err_buf && err_sz) strlcpy(err_buf, "Please enter a name for your Bog.", err_sz);
        return false;
    }
    if (len > BOGPASS_NICK_MAX) {
        if (err_buf && err_sz) strlcpy(err_buf, "Name must be 16 characters or fewer.", err_sz);
        return false;
    }
    if (nick[0] == ' ' || nick[len - 1] == ' ') {
        if (err_buf && err_sz) strlcpy(err_buf, "Please remove spaces at the start or end.", err_sz);
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)nick[i];
        bool ok = (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') ||
                  c == ' ' || c == '-' || c == '\'';
        if (!ok) {
            if (err_buf && err_sz) {
                strlcpy(err_buf, "Use letters, numbers, spaces, - or ' only.", err_sz);
            }
            return false;
        }
    }
    return true;
}

static void load_str(nvs_handle_t h, const char *key, char *dst, size_t max_len)
{
    size_t len = max_len;
    if (nvs_get_str(h, key, dst, &len) != ESP_OK) {
        dst[0] = '\0';
    }
}

static void sanitize_order(const uint8_t *ord, int in_count)
{
    uint64_t seen = 0ULL;
    uint8_t out[BOG_MAX_FIDGETS];
    int pos = 0;

    if (ord && in_count > 0) {
        int lim = (in_count > BOG_MAX_FIDGETS) ? BOG_MAX_FIDGETS : in_count;
        for (int i = 0; i < lim && pos < BOG_MAX_FIDGETS; i++) {
            uint8_t id = ord[i];
            if (fidget_catalogue_is_valid_id(id) && !(seen & (1ULL << id))) {
                seen |= (1ULL << id);
                out[pos++] = id;
            }
        }
    }

    /* Append any missing registered built-in/unlockable fidgets in catalogue order */
    int reg_n = fidget_catalogue_registered_count();
    for (int i = 0; i < reg_n && pos < BOG_MAX_FIDGETS; i++) {
        int id = fidget_catalogue_registered_id(i);
        if (id >= 0 && id < BOG_MAX_FIDGETS && !(seen & (1ULL << id))) {
            seen |= (1ULL << id);
            out[pos++] = (uint8_t)id;
        }
    }

    /* Append any missing custom fidget slots */
    for (int i = 0; i < BOG_MAX_CUSTOM && pos < BOG_MAX_FIDGETS; i++) {
        uint8_t id = (uint8_t)(BOG_CUSTOM_ID_BASE + i);
        if (!(seen & (1ULL << id))) {
            seen |= (1ULL << id);
            out[pos++] = id;
        }
    }

    memset(s_cfg.fidget_order, 0, sizeof(s_cfg.fidget_order));
    memcpy(s_cfg.fidget_order, out, (size_t)pos);
    s_cfg.fidget_order_count = (uint8_t)pos;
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
        nvs_set_blob(h, "fid_ord_v2", s_cfg.fidget_order, s_cfg.fidget_order_count);
        nvs_set_u64(h, "fid_mask64",  s_cfg.fidget_enabled_mask);
        nvs_set_u64(h, "fid_fav64",   s_cfg.fidget_fav_mask);
        nvs_set_u64(h, "fid_seen64",  fidget_catalogue_default_enabled_mask());
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_custom_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "custom_fids", s_cfg.custom, sizeof(s_cfg.custom));
        nvs_set_blob(h, "fid_ord_v2",  s_cfg.fidget_order, s_cfg.fidget_order_count);
        nvs_set_u64(h, "fid_mask64",   s_cfg.fidget_enabled_mask);
        nvs_set_u64(h, "fid_fav64",    s_cfg.fidget_fav_mask);
        nvs_set_u64(h, "fid_seen64",   fidget_catalogue_default_enabled_mask());
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_unlock_stats_nvs(void)
{
    if (s_factory_resetting) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "tot_taps",  s_cfg.total_taps);
        nvs_set_u32(h, "last_day",  s_cfg.last_used_day);
        nvs_set_u32(h, "strk_days", s_cfg.streak_days);
        nvs_set_u32(h, "unl_flags", s_cfg.unlock_flags);
        nvs_set_blob(h, "fid_plays", s_cfg.fidget_plays, sizeof(s_cfg.fidget_plays));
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
    s_cfg.button_control = true;
    s_cfg.onboarding_done = false;
    s_cfg.device_tour_done = false;
    s_cfg.hatched = false;
    s_cfg.personality = BOG_PERS_NONE;
    s_cfg.boot_sound_enabled = true;
    s_cfg.bogpass_enabled = true;
    strlcpy(s_cfg.bogpass_nick, "Bog", sizeof(s_cfg.bogpass_nick));
    const uint64_t def_enabled = fidget_catalogue_default_enabled_mask();
    sanitize_order(NULL, 0);
    s_cfg.fidget_enabled_mask = def_enabled;
    s_cfg.fidget_fav_mask = 0ULL;

    /* Load V2 slots from dedicated bog_v2 namespace before masking custom bits */
    fidget_v2_init();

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
        if (nvs_get_u8(h, "btn_ctrl", &v) == ESP_OK) s_cfg.button_control = (v != 0);
        if (nvs_get_u8(h, "onb_done", &v) == ESP_OK) s_cfg.onboarding_done = (v != 0);
        if (nvs_get_u8(h, "tour_done", &v) == ESP_OK) s_cfg.device_tour_done = (v != 0);
        if (nvs_get_u8(h, "hatched", &v) == ESP_OK) s_cfg.hatched = (v != 0);
        if (nvs_get_u8(h, "personality", &v) == ESP_OK && v >= 1 && v <= BOG_PERS_MAX) {
            s_cfg.personality = v;
        }
        if (s_cfg.hatched && s_cfg.personality == BOG_PERS_NONE) {
            s_cfg.personality = BOG_PERS_CLASSIC;
        }
        if (nvs_get_u8(h, "boot_snd", &v) == ESP_OK) s_cfg.boot_sound_enabled = (v != 0);
        if (nvs_get_u8(h, "bp_en", &v) == ESP_OK) s_cfg.bogpass_enabled = (v != 0);

        size_t id_len = sizeof(s_cfg.bog_id);
        if (nvs_get_blob(h, "bp_id", s_cfg.bog_id, &id_len) != ESP_OK || id_len != sizeof(s_cfg.bog_id)) {
            memset(s_cfg.bog_id, 0, sizeof(s_cfg.bog_id));
        }
        char tmp_nick[BOGPASS_NICK_MAX + 1] = {0};
        load_str(h, "bp_nick", tmp_nick, sizeof(tmp_nick));
        if (storage_validate_bogpass_nick(tmp_nick, NULL, 0)) {
            strlcpy(s_cfg.bogpass_nick, tmp_nick, sizeof(s_cfg.bogpass_nick));
        }
        size_t plen = sizeof(s_cfg.fidget_plays);
        memset(s_cfg.fidget_plays, 0, sizeof(s_cfg.fidget_plays));
        if (nvs_get_blob(h, "fid_plays", s_cfg.fidget_plays, &plen) != ESP_OK ||
            plen > sizeof(s_cfg.fidget_plays)) {
            memset(s_cfg.fidget_plays, 0, sizeof(s_cfg.fidget_plays));
        }

        /* Load 64-bit mask (with automatic fallback from legacy 32-bit mask) */
        uint64_t mask64 = def_enabled;
        if (nvs_get_u64(h, "fid_mask64", &mask64) == ESP_OK) {
            s_cfg.fidget_enabled_mask = mask64;
        } else {
            uint32_t mask32 = 0xFFFFFFFFU;
            if (nvs_get_u32(h, "fid_mask", &mask32) == ESP_OK) {
                s_cfg.fidget_enabled_mask = (uint64_t)mask32 | (def_enabled & ~0xFFFFFFFFULL);
            }
        }
        uint64_t fav64 = 0ULL;
        if (nvs_get_u64(h, "fid_fav64", &fav64) == ESP_OK) {
            s_cfg.fidget_fav_mask = fav64;
        }

        /* Load dynamic fidget order (migrating cleanly from any earlier fixed-size NVS key) */
        bool need_layout_save = false;
        uint8_t tmp_ord[BOG_MAX_FIDGETS];
        size_t blen = sizeof(tmp_ord);
        if (nvs_get_blob(h, "fid_ord_v2", tmp_ord, &blen) == ESP_OK && blen > 0) {
            sanitize_order(tmp_ord, (int)blen);
        } else {
            need_layout_save = true;
            static const char *const legacy_keys[] = { "fid_ord42", "fid_ord41", "fid_ord40", "fid_order" };
            for (size_t k = 0; k < sizeof(legacy_keys) / sizeof(legacy_keys[0]); k++) {
                blen = sizeof(tmp_ord);
                if (nvs_get_blob(h, legacy_keys[k], tmp_ord, &blen) == ESP_OK && blen > 0) {
                    sanitize_order(tmp_ord, (int)blen);
                    break;
                }
            }
        }

        /* Auto-enable any newly registered default-enabled built-in fidgets after OTA */
        uint64_t seen_builtins = 0ULL;
        if (nvs_get_u64(h, "fid_seen64", &seen_builtins) != ESP_OK) {
            /* Legacy NVS before fid_seen64: treat IDs present in saved order as already seen,
             * except ensure any new built-in added beyond original 32 starts enabled if not yet seen. */
            seen_builtins = 0xFFFFFFFFULL;
            if (s_cfg.fidget_enabled_mask & (1ULL << BOG_POOL_ID)) {
                seen_builtins |= (1ULL << BOG_POOL_ID);
            }
            need_layout_save = true;
        }
        uint64_t new_builtins = def_enabled & ~seen_builtins;
        if (new_builtins != 0ULL) {
            s_cfg.fidget_enabled_mask |= new_builtins;
            need_layout_save = true;
        }

        /* Load custom fidgets */
        size_t clen = sizeof(s_cfg.custom);
        if (nvs_get_blob(h, "custom_fids", s_cfg.custom, &clen) == ESP_OK && clen == sizeof(s_cfg.custom)) {
            for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
                if (s_cfg.custom[i].used) {
                    storage_clamp_custom(&s_cfg.custom[i]);
                } else if (!fidget_v2_slot_used(i)) {
                    s_cfg.fidget_enabled_mask &= ~(1ULL << (BOG_CUSTOM_ID_BASE + i));
                    s_cfg.fidget_fav_mask     &= ~(1ULL << (BOG_CUSTOM_ID_BASE + i));
                }
            }
        } else {
            memset(s_cfg.custom, 0, sizeof(s_cfg.custom));
            for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
                if (!fidget_v2_slot_used(i)) {
                    s_cfg.fidget_fav_mask &= ~(1ULL << (BOG_CUSTOM_ID_BASE + i));
                }
            }
        }

        /* Mask out any locked unlockables dynamically */
        int reg_n = fidget_catalogue_registered_count();
        for (int i = 0; i < reg_n; i++) {
            int rid = fidget_catalogue_registered_id(i);
            if (rid >= 0 && !fidget_catalogue_is_unlocked(rid)) {
                s_cfg.fidget_enabled_mask &= ~(1ULL << rid);
                s_cfg.fidget_fav_mask     &= ~(1ULL << rid);
            }
        }

        load_str(h, "wifi_ssid", s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
        load_str(h, "wifi_pass", s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass));
        nvs_close(h);
        if (need_layout_save) {
            save_layout_nvs();
        }
    }

    /* First boot: generate a random v4 bog_id tied to nothing (not MAC/serial/owner) */
    if (uuid_is_zero(s_cfg.bog_id)) {
        storage_regen_bog_id();
    }

    ESP_LOGI(TAG, "Loaded NVS: vol=%u bright=%u accent=%u hatched=%d pers=%u boot_snd=%d custom=%d taps=%lu days=%lu unl=0x%lx ssid='%s'",
             s_cfg.volume, s_cfg.brightness, s_cfg.accent_idx,
             s_cfg.hatched ? 1 : 0, (unsigned)s_cfg.personality, s_cfg.boot_sound_enabled ? 1 : 0,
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
    if (accent_idx == BOG_ACCENT_GOLD_IDX &&
        !storage_has_unlock(BOG_UNLOCK_GOLD_ACCENT) &&
        s_cfg.personality != BOG_PERS_GOLD) {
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

void storage_set_button_control(bool enabled)
{
    s_cfg.button_control = enabled;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "btn_ctrl", enabled ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_set_onboarding_done(bool done)
{
    s_cfg.onboarding_done = done;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "onb_done", done ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_set_device_tour_done(bool done)
{
    s_cfg.device_tour_done = done;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "tour_done", done ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

const bog_personality_info_t *storage_personality_info(uint8_t personality)
{
    if (personality < 1 || personality > BOG_PERS_MAX) {
        personality = BOG_PERS_CLASSIC;
    }
    return &s_personalities[personality - 1];
}

uint32_t storage_get_personality_accent_hex(void)
{
    if (!s_cfg.hatched || s_cfg.personality < 1 || s_cfg.personality > BOG_PERS_MAX) {
        return storage_get_accent_hex();
    }
    return s_personalities[s_cfg.personality - 1].accent_hex;
}

void storage_set_hatched(uint8_t personality)
{
    if (personality < 1 || personality > BOG_PERS_MAX) {
        personality = BOG_PERS_CLASSIC;
    }
    const bog_personality_info_t *info = storage_personality_info(personality);
    s_cfg.hatched = true;
    s_cfg.personality = personality;
    s_cfg.accent_idx = info->default_accent_idx;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "hatched", 1);
        nvs_set_u8(h, "personality", personality);
        nvs_set_u8(h, "accent", s_cfg.accent_idx);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Bog hatched! personality=%u (%s, %s egg)",
             (unsigned)personality, info->name, info->egg_colour);
    wifi_mdns_refresh_personality();
}

void storage_set_boot_sound(bool enabled)
{
    s_cfg.boot_sound_enabled = enabled;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "boot_snd", enabled ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

void storage_factory_reset(void)
{
    s_factory_resetting = true;
    s_stats_dirty = false;
    s_stats_dirty_t = 0.0f;

    static const char *const k_namespaces[] = { "bog_cfg", "bog_v2", "bog_pass", "bog_bp" };
    for (size_t i = 0; i < sizeof(k_namespaces) / sizeof(k_namespaces[0]); i++) {
        nvs_handle_t h;
        if (nvs_open(k_namespaces[i], NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    s_cfg.hatched = false;
    s_cfg.personality = BOG_PERS_NONE;
    s_cfg.device_tour_done = false;
    s_cfg.onboarding_done = false;
    s_cfg.total_taps = 0;
    s_cfg.streak_days = 0;
    s_cfg.last_used_day = 0;
    s_cfg.unlock_flags = 0;
    memset(s_cfg.fidget_plays, 0, sizeof(s_cfg.fidget_plays));
    ESP_LOGW(TAG, "Factory reset complete: cleared bog_cfg, bog_v2, bog_pass, bog_bp (Bog is an egg again)");
}

bool storage_seed_default_favourites_if_empty(void)
{
    if (s_cfg.fidget_fav_mask != 0ULL) {
        return false;
    }
    /* Default starter favourites: Bubbles (22), Spinner (1), Ball (0) */
    uint64_t def = (1ULL << 22) | (1ULL << 1) | (1ULL << 0);
    s_cfg.fidget_fav_mask = def & s_cfg.fidget_enabled_mask;
    if (s_cfg.fidget_fav_mask == 0ULL) {
        s_cfg.fidget_fav_mask = def;
    }
    save_layout_nvs();
    return true;
}

void storage_set_bogpass_enabled(bool enabled)
{
    s_cfg.bogpass_enabled = enabled;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "bp_en", enabled ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool storage_set_bogpass_nick(const char *nick)
{
    if (!storage_validate_bogpass_nick(nick, NULL, 0)) {
        return false;
    }
    strlcpy(s_cfg.bogpass_nick, nick, sizeof(s_cfg.bogpass_nick));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "bp_nick", s_cfg.bogpass_nick);
        nvs_commit(h);
        nvs_close(h);
    }
    return true;
}

void storage_regen_bog_id(void)
{
    generate_uuid_v4(s_cfg.bog_id);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "bp_id", s_cfg.bog_id, sizeof(s_cfg.bog_id));
        nvs_commit(h);
        nvs_close(h);
    }
}

static uint64_t sanitize_valid_mask(uint64_t mask)
{
    uint64_t valid_bits = fidget_catalogue_all_builtin_mask();
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (s_cfg.custom[i].used || fidget_v2_slot_used(i)) {
            valid_bits |= (1ULL << (BOG_CUSTOM_ID_BASE + i));
        }
    }
    int reg_n = fidget_catalogue_registered_count();
    for (int i = 0; i < reg_n; i++) {
        int rid = fidget_catalogue_registered_id(i);
        if (rid >= 0 && !fidget_catalogue_is_unlocked(rid)) {
            valid_bits &= ~(1ULL << rid);
        }
    }
    return mask & valid_bits;
}

void storage_set_fidget_layout_ex(const uint8_t *order, int count, uint64_t enabled_mask,
                                  bool has_fav_mask, uint64_t fav_mask)
{
    if (order && count > 0) {
        sanitize_order((uint8_t *)order, count);
    }
    s_cfg.fidget_enabled_mask = sanitize_valid_mask(enabled_mask);
    if (has_fav_mask) {
        s_cfg.fidget_fav_mask = sanitize_valid_mask(fav_mask);
    } else {
        s_cfg.fidget_fav_mask = sanitize_valid_mask(s_cfg.fidget_fav_mask);
    }
    save_layout_nvs();
}

void storage_set_fidget_layout(const uint8_t *order, int count, uint64_t enabled_mask)
{
    storage_set_fidget_layout_ex(order, count, enabled_mask, false, 0ULL);
}

void storage_reset_fidget_layout(void)
{
    uint8_t def_ord[BOG_MAX_FIDGETS];
    int pos = 0;
    int reg_n = fidget_catalogue_registered_count();

    /* Put active custom fidgets first, then unlocked bonus fidgets, then standard built-ins, then unused/locked */
    for (int i = 0; i < BOG_MAX_CUSTOM && pos < BOG_MAX_FIDGETS; i++) {
        if (s_cfg.custom[i].used || fidget_v2_slot_used(i)) def_ord[pos++] = (uint8_t)(BOG_CUSTOM_ID_BASE + i);
    }
    for (int i = 0; i < reg_n && pos < BOG_MAX_FIDGETS; i++) {
        int rid = fidget_catalogue_registered_id(i);
        if (rid >= 0 && fidget_catalogue_is_unlockable(rid, NULL, NULL) && fidget_catalogue_is_unlocked(rid)) {
            def_ord[pos++] = (uint8_t)rid;
        }
    }
    for (int i = 0; i < reg_n && pos < BOG_MAX_FIDGETS; i++) {
        int rid = fidget_catalogue_registered_id(i);
        if (rid >= 0 && !fidget_catalogue_is_unlockable(rid, NULL, NULL)) {
            def_ord[pos++] = (uint8_t)rid;
        }
    }
    for (int i = 0; i < BOG_MAX_CUSTOM && pos < BOG_MAX_FIDGETS; i++) {
        if (!s_cfg.custom[i].used && !fidget_v2_slot_used(i)) def_ord[pos++] = (uint8_t)(BOG_CUSTOM_ID_BASE + i);
    }
    for (int i = 0; i < reg_n && pos < BOG_MAX_FIDGETS; i++) {
        int rid = fidget_catalogue_registered_id(i);
        if (rid >= 0 && fidget_catalogue_is_unlockable(rid, NULL, NULL) && !fidget_catalogue_is_unlocked(rid)) {
            def_ord[pos++] = (uint8_t)rid;
        }
    }

    uint64_t mask = fidget_catalogue_default_enabled_mask();
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (s_cfg.custom[i].used || fidget_v2_slot_used(i)) mask |= (1ULL << (BOG_CUSTOM_ID_BASE + i));
    }
    for (int i = 0; i < reg_n; i++) {
        int rid = fidget_catalogue_registered_id(i);
        if (rid >= 0 && fidget_catalogue_is_unlockable(rid, NULL, NULL) && fidget_catalogue_is_unlocked(rid)) {
            mask |= (1ULL << rid);
        }
    }
    storage_set_fidget_layout(def_ord, pos, mask);
}

int storage_save_custom_fidget(int slot, const bog_custom_fidget_t *spec)
{
    if (!spec) return -1;
    bool is_new = false;
    if (slot < 0) {
        for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
            if (!s_cfg.custom[i].used && !fidget_v2_slot_used(i)) {
                slot = i;
                is_new = true;
                break;
            }
        }
        if (slot < 0) return -1; /* all 8 slots full */
    } else if (slot >= BOG_MAX_CUSTOM) {
        return -1;
    } else {
        is_new = (s_cfg.custom[slot].used == 0 && !fidget_v2_slot_used(slot));
    }

    fidget_v2_clear_slot(slot);
    bog_custom_fidget_t copy = *spec;
    copy.used = 1;
    storage_clamp_custom(&copy);
    s_cfg.custom[slot] = copy;

    uint8_t fid = (uint8_t)(BOG_CUSTOM_ID_BASE + slot);
    s_cfg.fidget_enabled_mask |= (1ULL << fid);

    if (is_new) {
        /* Place newly created custom fidget at the very top of the homepage order! */
        uint8_t new_ord[BOG_MAX_FIDGETS];
        int pos = 0;
        new_ord[pos++] = fid;
        for (int i = 0; i < s_cfg.fidget_order_count && pos < BOG_MAX_FIDGETS; i++) {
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
    if (!s_cfg.custom[slot].used && !fidget_v2_slot_used(slot)) return false;

    memset(&s_cfg.custom[slot], 0, sizeof(s_cfg.custom[slot]));
    fidget_v2_clear_slot(slot);
    uint8_t fid = (uint8_t)(BOG_CUSTOM_ID_BASE + slot);
    s_cfg.fidget_enabled_mask &= ~(1ULL << fid);
    s_cfg.fidget_fav_mask     &= ~(1ULL << fid);
    save_custom_nvs();
    ESP_LOGI(TAG, "Deleted custom fidget slot %d (id=%u)", slot, (unsigned)fid);
    return true;
}

int storage_custom_count(void)
{
    int n = 0;
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (s_cfg.custom[i].used || fidget_v2_slot_used(i)) n++;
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

void storage_record_fidget_play(int canonical_id)
{
    if (canonical_id < 0 || canonical_id >= BOG_MAX_FIDGETS) return;
    if (s_cfg.fidget_plays[canonical_id] < 65535U) {
        s_cfg.fidget_plays[canonical_id]++;
    }
    s_stats_dirty = true;
    s_stats_dirty_t = 0.0f;
}

int storage_get_most_played_fidget_id(void)
{
    uint16_t best = 0;
    int best_id = -1;
    for (int i = 0; i < s_cfg.fidget_order_count && i < BOG_MAX_FIDGETS; i++) {
        uint8_t id = s_cfg.fidget_order[i];
        if (BOG_IS_CUSTOM_ID(id) &&
            !s_cfg.custom[BOG_CUSTOM_SLOT(id)].used &&
            !fidget_v2_slot_used(BOG_CUSTOM_SLOT(id))) {
            continue;
        }
        if (s_cfg.fidget_plays[id] > best) {
            best = s_cfg.fidget_plays[id];
            best_id = (int)id;
        }
    }
    return best_id;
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
        for (int i = 0; i < s_cfg.fidget_order_count && pos < BOG_MAX_FIDGETS; i++) {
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
    if (s_factory_resetting || !s_stats_dirty) return;
    s_stats_dirty_t += dt;
    if (s_stats_dirty_t >= 2.0f) {
        save_unlock_stats_nvs();
    }
}

void storage_flush_stats(void)
{
    if (s_factory_resetting) return;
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
    /* V1 restore clears any V2 slots so V1 full backup behaves identically to shipping V1 */
    fidget_v2_clear_all();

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
    s_cfg.fidget_enabled_mask = sanitize_valid_mask(enabled_mask);
    s_cfg.fidget_fav_mask     = sanitize_valid_mask(s_cfg.fidget_fav_mask);

    /* 3. Apply preferences & haptics */
    if (volume > 100) volume = 100;
    if (brightness < 15) brightness = 15;
    if (brightness > 100) brightness = 100;
    if (accent_idx >= BOG_ACCENT_COUNT) accent_idx = 0;
    if (accent_idx == BOG_ACCENT_GOLD_IDX &&
        !storage_has_unlock(BOG_UNLOCK_GOLD_ACCENT) &&
        s_cfg.personality != BOG_PERS_GOLD) {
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
        nvs_set_blob(h, "fid_ord_v2",  s_cfg.fidget_order, s_cfg.fidget_order_count);
        nvs_set_u64(h,  "fid_mask64",  s_cfg.fidget_enabled_mask);
        nvs_set_u64(h,  "fid_fav64",   s_cfg.fidget_fav_mask);
        nvs_set_u64(h,  "fid_seen64",  fidget_catalogue_default_enabled_mask());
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

void storage_apply_design_v2(bool has_fidgets, const uint8_t *order, int order_count, uint64_t enabled_mask,
                             bool has_v1_customs, const bog_custom_fidget_t v1_customs[BOG_MAX_CUSTOM],
                             const bool v2_slot_used[BOG_MAX_CUSTOM],
                             bool has_settings, uint8_t volume, uint8_t brightness, uint8_t accent_idx,
                             bool muted, uint8_t sleep_mode,
                             bool haptics_enabled, uint8_t haptics_intensity)
{
    /* 1. Update V1 custom slots cleanly (clear any slot now owned by V2) */
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (v2_slot_used && v2_slot_used[i]) {
            memset(&s_cfg.custom[i], 0, sizeof(s_cfg.custom[i]));
        } else if (has_v1_customs) {
            if (v1_customs && v1_customs[i].used) {
                bog_custom_fidget_t c = v1_customs[i];
                c.used = 1;
                storage_clamp_custom(&c);
                s_cfg.custom[i] = c;
            } else {
                memset(&s_cfg.custom[i], 0, sizeof(s_cfg.custom[i]));
            }
        }
    }

    /* 2. Update fidget layout & enable imported V2 slots */
    if (has_fidgets) {
        sanitize_order((uint8_t *)order, order_count);
        s_cfg.fidget_enabled_mask = sanitize_valid_mask(enabled_mask);
    } else {
        /* Standalone V2 import: enable imported slots and place them cleanly at front of order */
        uint8_t new_ord[BOG_MAX_FIDGETS];
        int pos = 0;
        for (int i = 0; i < BOG_MAX_CUSTOM && pos < BOG_MAX_FIDGETS; i++) {
            if (v2_slot_used && v2_slot_used[i]) {
                uint8_t fid = (uint8_t)(BOG_CUSTOM_ID_BASE + i);
                new_ord[pos++] = fid;
                s_cfg.fidget_enabled_mask |= (1ULL << fid);
            }
        }
        for (int i = 0; i < s_cfg.fidget_order_count && pos < BOG_MAX_FIDGETS; i++) {
            uint8_t fid = s_cfg.fidget_order[i];
            bool dup = false;
            for (int j = 0; j < pos; j++) {
                if (new_ord[j] == fid) { dup = true; break; }
            }
            if (!dup) new_ord[pos++] = fid;
        }
        sanitize_order(new_ord, pos);
        s_cfg.fidget_enabled_mask = sanitize_valid_mask(s_cfg.fidget_enabled_mask);
    }
    s_cfg.fidget_fav_mask = sanitize_valid_mask(s_cfg.fidget_fav_mask);

    /* 3. Optional settings update */
    if (has_settings) {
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
    }

    /* 4. Single NVS transaction commit */
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "custom_fids", s_cfg.custom, sizeof(s_cfg.custom));
        nvs_set_blob(h, "fid_ord_v2",  s_cfg.fidget_order, s_cfg.fidget_order_count);
        nvs_set_u64(h,  "fid_mask64",  s_cfg.fidget_enabled_mask);
        nvs_set_u64(h,  "fid_fav64",   s_cfg.fidget_fav_mask);
        if (has_settings) {
            nvs_set_u8(h, "volume",  s_cfg.volume);
            nvs_set_u8(h, "bright",  s_cfg.brightness);
            nvs_set_u8(h, "accent",  s_cfg.accent_idx);
            nvs_set_u8(h, "muted",   s_cfg.muted ? 1 : 0);
            nvs_set_u8(h, "sleep_m", s_cfg.sleep_mode);
            nvs_set_u8(h, "hap_en",  s_cfg.haptics_enabled ? 1 : 0);
            nvs_set_u8(h, "hap_int", s_cfg.haptics_intensity);
        }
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
