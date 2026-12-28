#include "web/web_server.h"
#include "web/wifi_prov.h"
#include "web/ota_mgr.h"
#include "web/design_io.h"
#include "web/design_v2_io.h"
#include "core/storage.h"
#include "core/auth.h"
#include "core/power.h"
#include "core/haptics.h"
#include "core/bogpass.h"
#include "core/nav.h"
#include "fidgets/fidget_catalogue.h"
#include "fidgets/fidget_custom.h"
#include "fidgets/fidget_v2.h"
#include "audio/audio_engine.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_secure_boot.h"
#include "esp_efuse.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_log.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STATE_JSON_BUF_SIZE 16384

static const char *TAG = "bog_web";
static httpd_handle_t s_srv = NULL;
static esp_timer_handle_t s_factory_reboot_timer = NULL;

static void factory_reboot_timer_cb(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "Rebooting after Studio factory reset...");
    esp_restart();
}

/* Embedded bog_studio.html from flash (zero RAM copy!) */
extern const uint8_t bog_studio_html_start[] asm("_binary_bog_studio_html_start");
extern const uint8_t bog_studio_html_end[]   asm("_binary_bog_studio_html_end");

static void secure_memzero(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

static bool req_has_valid_token(httpd_req_t *req)
{
    char tok[BOG_AUTH_TOKEN_HEX_LEN + 8] = {0};
    if (httpd_req_get_hdr_value_str(req, "X-Bog-Token", tok, sizeof(tok)) != ESP_OK) {
        return false;
    }
    bool ok = auth_check_token(tok);
    secure_memzero(tok, sizeof(tok));
    return ok;
}

static bool is_req_from_setup_ap(httpd_req_t *req)
{
    if (!wifi_is_ap_mode() || wifi_is_connected()) {
        return false;
    }
    int sock = httpd_req_to_sockfd(req);
    if (sock < 0) return false;

    struct sockaddr_storage addr;
    socklen_t addr_len = sizeof(addr);
    if (getpeername(sock, (struct sockaddr *)&addr, &addr_len) != 0) {
        return false;
    }

    uint32_t ipv4_net = 0;
    if (addr.ss_family == AF_INET) {
        ipv4_net = ((struct sockaddr_in *)&addr)->sin_addr.s_addr;
    } else if (addr.ss_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&addr;
        const uint8_t *b = s6->sin6_addr.s6_addr;
        /* IPv4-mapped IPv6 address ::ffff:a.b.c.d */
        if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0 &&
            b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] == 0 &&
            b[8] == 0 && b[9] == 0 && b[10] == 0xFF && b[11] == 0xFF) {
            memcpy(&ipv4_net, b + 12, 4);
        } else {
            return false;
        }
    } else {
        return false;
    }

    uint32_t ip = ntohl(ipv4_net);
    /* 192.168.4.0/24 */
    return (ip & 0xFFFFFF00U) == 0xC0A80400U;
}

static bool require_auth(httpd_req_t *req, bool allow_setup_ap)
{
    if (req_has_valid_token(req)) {
        return true;
    }
    if (allow_setup_ap && is_req_from_setup_ap(req)) {
        return true;
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":false,\"auth_required\":true,\"error\":\"Enter the 6-digit PIN shown on Bog's screen\"}");
    return false;
}

static void json_escape(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) return;
    size_t o = 0;
    if (!src) src = "";
    for (size_t i = 0; src[i] != '\0' && o + 1 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (o + 2 >= dst_sz) break;
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c < 0x20) {
            dst[o++] = ' ';
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

static const char *find_json_key(const char *json, const char *key)
{
    if (!json || !key) return NULL;
    size_t klen = strlen(key);
    const char *p = json;
    while (*p) {
        if (*p == '"') {
            p++;
            const char *ks = p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                p++;
            }
            size_t len = (size_t)(p - ks);
            if (*p == '"') p++;
            const char *after = p;
            while (*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n') after++;
            if (*after == ':' && len == klen && strncmp(ks, key, klen) == 0) {
                after++;
                while (*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n') after++;
                return after;
            }
        } else {
            p++;
        }
    }
    return NULL;
}

static bool json_get_int(const char *json, const char *key, long *out)
{
    const char *p = find_json_key(json, key);
    if (!p) return false;
    if (*p == 't') { *out = 1; return true; }
    if (*p == 'f') { *out = 0; return true; }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    *out = v;
    return true;
}

static bool json_get_str(const char *json, const char *key, char *out, size_t out_sz)
{
    if (!out || out_sz == 0) return false;
    const char *p = find_json_key(json, key);
    if (!p || *p != '"') return false;
    p++;
    size_t o = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            char esc = *p++;
            if (esc == 'n' || esc == 'r' || esc == 't') c = ' ';
            else c = esc;
        }
        if ((unsigned char)c < 0x20) c = ' ';
        if (o + 1 < out_sz) out[o++] = c;
    }
    out[o] = '\0';
    return true;
}

static bool json_get_hex(const char *json, const char *key, uint32_t *out)
{
    const char *p = find_json_key(json, key);
    if (!p) return false;
    if (*p == '"') {
        p++;
        if (*p == '#') p++;
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 16);
        if (end == p) return false;
        *out = (uint32_t)(v & 0xFFFFFFUL);
        return true;
    }
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) return false;
    *out = (uint32_t)(v & 0xFFFFFFUL);
    return true;
}

static bool json_get_u64_ids(const char *json, const char *key, uint64_t *out_mask)
{
    const char *p = find_json_key(json, key);
    if (!p || *p != '[') return false;
    p++;
    uint64_t mask = 0;
    while (*p && *p != ']') {
        while (*p == ' ' || *p == ',' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == ']') break;
        char *end = NULL;
        long id = strtol(p, &end, 10);
        if (end == p) break;
        if (fidget_catalogue_is_valid_id((int)id)) {
            mask |= (1ULL << (uint64_t)id);
        }
        p = end;
    }
    *out_mask = mask;
    return true;
}

static esp_err_t handle_index(httpd_req_t *req)
{
    size_t len = (size_t)(bog_studio_html_end - bog_studio_html_start);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)bog_studio_html_start, (ssize_t)len);
}

static esp_err_t handle_get_state(httpd_req_t *req)
{
    fidget_custom_sync_descs();
    const bog_config_t *cfg = storage_get();
    const bog_power_status_t *pwr = power_get_status();
    char dev_id[24], ip[20], fqdn[32];
    wifi_get_device_id(dev_id, sizeof(dev_id));
    wifi_get_ip_str(ip, sizeof(ip));
    wifi_get_fqdn(fqdn, sizeof(fqdn));

    char *buf = malloc(STATE_JSON_BUF_SIZE);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_FAIL;
    }

    char es_ssid[140], es_nick[48];
    json_escape(es_ssid, sizeof(es_ssid), cfg->wifi_ssid);
    json_escape(es_nick, sizeof(es_nick), cfg->bogpass_nick);

    char fw_slot[20], fw_ver[32], fw_built[48];
    ota_mgr_get_info(fw_slot, sizeof(fw_slot), fw_ver, sizeof(fw_ver), fw_built, sizeof(fw_built));
    bool nvs_enc = false;
#ifdef CONFIG_NVS_ENCRYPTION
    nvs_enc = true;
#endif
    bool authed = req_has_valid_token(req);

    bool star_face_u    = storage_has_unlock(BOG_UNLOCK_STAR_FACE);
    bool gold_bubbles_u = storage_has_unlock(BOG_UNLOCK_GOLD_BUBBLES);
    bool gold_accent_u  = storage_has_unlock(BOG_UNLOCK_GOLD_ACCENT);
    const bog_personality_info_t *pinfo = cfg->hatched ? storage_personality_info(cfg->personality) : NULL;

    int pos = snprintf(buf, STATE_JSON_BUF_SIZE,
        "{\"device_id\":\"%s\",\"ip\":\"%s\",\"hostname\":\"%s\",\"bog_alias\":%s,"
        "\"fw_slot\":\"%s\",\"fw_ver\":\"%s\",\"fw_built\":\"%s\","
        "\"wifi_connected\":%s,\"wifi_ssid\":\"%s\",\"ap_mode\":%s,\"ap_ssid\":\"%s\","
        "\"battery\":%d,\"charging\":%s,\"finding\":%s,"
        "\"hatched\":%s,\"personality\":%u,\"personality_name\":\"%s\","
        "\"personality_egg\":\"%s\",\"personality_hex\":\"#%06lx\",\"personality_rare\":%s,"
        "\"onboarding_done\":%s,\"haptics_fitted\":%s,"
        "\"flappy_best\":%ld,\"total_fidgets\":%lu,"
        "\"custom_count\":%d,\"custom_max\":%d,\"fav_max\":%d,\"bogpass_met\":%d,"
        "\"unlockables\":{\"total_taps\":%lu,\"streak_days\":%lu,\"last_used_day\":%lu,"
        "\"star_face\":%s,\"gold_bubbles\":%s,\"gold_accent\":%s,"
        "\"taps_star_face\":%u,\"taps_gold_bubbles\":%u,\"days_gold_accent\":%u},"
        "\"security\":{\"nvs_encrypted\":%s,\"ap_wpa2\":true,\"secure_boot\":%s,\"flash_encrypted\":%s,\"authenticated\":%s},"
        "\"settings\":{\"volume\":%u,\"brightness\":%u,\"accent_idx\":%u,\"muted\":%s,\"boot_sound\":%s,\"sleep_mode\":%u,"
        "\"haptics_enabled\":%s,\"haptics_intensity\":%u,\"button_control\":%s,"
        "\"bogpass_enabled\":%s,\"bogpass_nick\":\"%s\"},"
        "\"fidgets\":[",
        dev_id, ip, fqdn, wifi_has_bog_alias() ? "true" : "false",
        fw_slot, fw_ver, fw_built,
        wifi_is_connected() ? "true" : "false", es_ssid,
        wifi_is_ap_mode() ? "true" : "false", BOG_AP_SSID,
        pwr->battery_pct, pwr->plugged_charging ? "true" : "false",
        nav_is_finding() ? "true" : "false",
        cfg->hatched ? "true" : "false",
        (unsigned)(cfg->hatched ? cfg->personality : 0),
        pinfo ? pinfo->name : "",
        pinfo ? pinfo->egg_colour : "",
        (unsigned long)(pinfo ? pinfo->accent_hex : 0x35C74AU),
        (pinfo && pinfo->is_rare) ? "true" : "false",
        cfg->onboarding_done ? "true" : "false",
        haptics_is_fitted() ? "true" : "false",
        (long)cfg->flappy_best, (unsigned long)cfg->total_fidgets,
        storage_custom_count(), BOG_MAX_CUSTOM, BOG_MAX_FAVOURITES, bogpass_get_passport_count(),
        (unsigned long)cfg->total_taps, (unsigned long)cfg->streak_days, (unsigned long)cfg->last_used_day,
        star_face_u ? "true" : "false",
        gold_bubbles_u ? "true" : "false",
        gold_accent_u ? "true" : "false",
        (unsigned)BOG_TAPS_STAR_FACE, (unsigned)BOG_TAPS_GOLD_BUBBLES, (unsigned)BOG_DAYS_GOLD_ACCENT,
        nvs_enc ? "true" : "false",
        esp_secure_boot_enabled() ? "true" : "false",
        esp_efuse_is_flash_encryption_enabled() ? "true" : "false",
        authed ? "true" : "false",
        cfg->volume, cfg->brightness, cfg->accent_idx,
        cfg->muted ? "true" : "false",
        cfg->boot_sound_enabled ? "true" : "false",
        cfg->sleep_mode,
        cfg->haptics_enabled ? "true" : "false", (unsigned)cfg->haptics_intensity,
        cfg->button_control ? "true" : "false",
        cfg->bogpass_enabled ? "true" : "false", es_nick);
    if (pos < 0 || pos >= STATE_JSON_BUF_SIZE) pos = STATE_JSON_BUF_SIZE - 1;

    bool first = true;
    for (int i = 0; i < cfg->fidget_order_count && i < BOG_MAX_FIDGETS && pos < STATE_JSON_BUF_SIZE - 16; i++) {
        uint8_t id = cfg->fidget_order[i];
        const fidget_desc_t *f = fidget_catalogue_get_by_id(id);
        if (!f) continue;

        bool en  = (cfg->fidget_enabled_mask & (1ULL << id)) != 0;
        bool fav = (cfg->fidget_fav_mask & (1ULL << id)) != 0;
        uint32_t uflag = 0, utaps = 0;
        int n = 0;
        if (BOG_IS_CUSTOM_ID(id)) {
            int slot = BOG_CUSTOM_SLOT(id);
            if (fidget_v2_slot_used(slot)) {
                const bog_fidget_v2_spec_t *v2 = fidget_v2_get_spec(slot);
                char ename[64], eprompt[240];
                json_escape(ename, sizeof(ename), v2->name);
                json_escape(eprompt, sizeof(eprompt), v2->prompt);
                n = snprintf(buf + pos, (size_t)(STATE_JSON_BUF_SIZE - pos),
                    "%s{\"id\":%u,\"slot\":%d,\"name\":\"%s\",\"cat\":\"Custom\",\"color\":\"#%06lx\","
                    "\"enabled\":%s,\"fav\":%s,\"custom\":true,\"v2\":true,\"prompt\":\"%s\","
                    "\"v2_meta\":{\"actors\":%u,\"particles\":%u,\"rim\":%u,\"face\":%u}}",
                    first ? "" : ",", (unsigned)id, slot, ename,
                    (unsigned long)v2->accent_color, en ? "true" : "false", fav ? "true" : "false",
                    eprompt, (unsigned)v2->actor_count, (unsigned)v2->particle_budget,
                    (unsigned)v2->rim_behavior, (unsigned)v2->face_mode);
            } else {
                const bog_custom_fidget_t *cf = &cfg->custom[slot];
                char ename[40], eprompt[140];
                json_escape(ename, sizeof(ename), cf->name);
                json_escape(eprompt, sizeof(eprompt), cf->prompt);
                n = snprintf(buf + pos, (size_t)(STATE_JSON_BUF_SIZE - pos),
                    "%s{\"id\":%u,\"slot\":%d,\"name\":\"%s\",\"cat\":\"Custom\",\"color\":\"#%06lx\","
                    "\"enabled\":%s,\"fav\":%s,\"custom\":true,\"v2\":false,\"prompt\":\"%s\","
                    "\"spec\":{\"name\":\"%s\",\"prompt\":\"%s\",\"engine\":%u,\"shape\":%u,"
                    "\"sound\":%u,\"touch_mode\":%u,\"color1\":\"#%06lx\",\"color2\":\"#%06lx\","
                    "\"bg_hex\":\"#%06lx\",\"count\":%u,\"speed\":%u,\"size\":%u,"
                    "\"symmetry\":%u,\"tilt_react\":%u,\"glow\":%u,\"haptic\":\"%s\"}}",
                    first ? "" : ",", (unsigned)id, slot, ename,
                    (unsigned long)cf->color1, en ? "true" : "false", fav ? "true" : "false", eprompt,
                    ename, eprompt, (unsigned)cf->engine, (unsigned)cf->shape,
                    (unsigned)cf->sound, (unsigned)cf->touch_mode,
                    (unsigned long)cf->color1, (unsigned long)cf->color2,
                    (unsigned long)cf->bg_hex, (unsigned)cf->count, (unsigned)cf->speed,
                    (unsigned)cf->size, (unsigned)cf->symmetry, (unsigned)cf->tilt_react,
                    (unsigned)cf->glow, haptics_effect_name((HapticEffect)cf->haptic));
            }
        } else if (fidget_catalogue_is_unlockable(id, &uflag, &utaps)) {
            const char *cat = fidget_catalogue_category_by_id(id);
            char ename[40];
            json_escape(ename, sizeof(ename), f->name);
            bool locked = !storage_has_unlock(uflag);
            n = snprintf(buf + pos, (size_t)(STATE_JSON_BUF_SIZE - pos),
                "%s{\"id\":%u,\"name\":\"%s\",\"cat\":\"%s\",\"color\":\"#%06lx\","
                "\"enabled\":%s,\"fav\":%s,\"custom\":false,\"unlockable\":true,\"locked\":%s,\"unlock_taps\":%u}",
                first ? "" : ",", (unsigned)id, ename, cat,
                (unsigned long)f->accent_hex, (en && !locked) ? "true" : "false",
                (fav && !locked) ? "true" : "false",
                locked ? "true" : "false", (unsigned)utaps);
        } else {
            const char *cat = fidget_catalogue_category_by_id(id);
            char ename[40];
            json_escape(ename, sizeof(ename), f->name);
            n = snprintf(buf + pos, (size_t)(STATE_JSON_BUF_SIZE - pos),
                "%s{\"id\":%u,\"name\":\"%s\",\"cat\":\"%s\",\"color\":\"#%06lx\",\"enabled\":%s,\"fav\":%s,\"custom\":false}",
                first ? "" : ",", (unsigned)id, ename, cat,
                (unsigned long)f->accent_hex, en ? "true" : "false", fav ? "true" : "false");
        }
        if (n < 0 || pos + n >= STATE_JSON_BUF_SIZE - 4) break;
        pos += n;
        first = false;
    }

    if (pos < STATE_JSON_BUF_SIZE - 3) {
        int tail = snprintf(buf + pos, (size_t)(STATE_JSON_BUF_SIZE - pos), "]}");
        if (tail > 0 && pos + tail < STATE_JSON_BUF_SIZE) pos += tail;
    }

    httpd_resp_set_type(req, "application/json");
    esp_err_t ret = httpd_resp_send(req, buf, pos);
    free(buf);
    return ret;
}

static bool read_body(httpd_req_t *req, char *dst, size_t max_len)
{
    int tot = req->content_len;
    if (tot <= 0 || (size_t)tot >= max_len) return false;
    int got = 0;
    while (got < tot) {
        int r = httpd_req_recv(req, dst + got, tot - got);
        if (r <= 0) return false;
        got += r;
    }
    dst[got] = '\0';
    return true;
}

static esp_err_t handle_post_fidgets(httpd_req_t *req)
{
    char body[1024];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }

    uint8_t order[BOG_MAX_FIDGETS];
    int count = 0;
    const char *p = find_json_key(body, "order");
    if (p && *p == '[') {
        p++;
        while (*p && *p != ']' && count < BOG_MAX_FIDGETS) {
            while (*p == ' ' || *p == ',' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            if (*p == ']') break;
            char *end = NULL;
            long v = strtol(p, &end, 10);
            if (end == p) break;
            if (fidget_catalogue_is_valid_id((int)v)) {
                order[count++] = (uint8_t)v;
            }
            p = end;
        }
    }

    uint64_t mask = storage_get()->fidget_enabled_mask;
    if (!json_get_u64_ids(body, "enabled_ids", &mask)) {
        const char *mp = find_json_key(body, "mask");
        if (mp) {
            mask = (uint64_t)strtoull(mp, NULL, 10);
        }
    }

    uint64_t fav_mask = storage_get()->fidget_fav_mask;
    bool has_fav = json_get_u64_ids(body, "fav_ids", &fav_mask);
    if (has_fav && __builtin_popcountll(fav_mask) > BOG_MAX_FAVOURITES) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"12 favourites max — the button cycle gets silly beyond that\"}");
    }

    storage_set_fidget_layout_ex((count > 0) ? order : NULL, count, mask, has_fav, fav_mask);
    nav_request_reload();
    audio_play_sfx(SFX_POP, 1.15f, 0.55f);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_fidgets_reset(httpd_req_t *req)
{
    storage_reset_fidget_layout();
    nav_request_reload();
    audio_play_sfx(SFX_POP, 1.15f, 0.55f);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_custom(httpd_req_t *req)
{
    char body[1024];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }

    long slot = -1;
    long launch = 1;
    json_get_int(body, "slot", &slot);
    json_get_int(body, "launch", &launch);

    bog_custom_fidget_t spec;
    memset(&spec, 0, sizeof(spec));
    strlcpy(spec.name, "Custom", sizeof(spec.name));
    spec.engine = CUSTOM_ENGINE_ORBIT;
    spec.shape = CUSTOM_SHAPE_CIRCLE;
    spec.sound = CUSTOM_SOUND_CHIME;
    spec.touch_mode = CUSTOM_TOUCH_ATTRACT;
    spec.color1 = 0x00F5D4;
    spec.color2 = 0xA78BFA;
    spec.bg_hex = 0x050914;
    spec.count = 18;
    spec.speed = 55;
    spec.size = 50;
    spec.symmetry = 1;
    spec.tilt_react = 50;
    spec.glow = 65;

    long v = 0;
    json_get_str(body, "name", spec.name, sizeof(spec.name));
    json_get_str(body, "prompt", spec.prompt, sizeof(spec.prompt));
    if (json_get_int(body, "engine", &v))     spec.engine = (uint8_t)v;
    if (json_get_int(body, "shape", &v))      spec.shape = (uint8_t)v;
    if (json_get_int(body, "sound", &v))      spec.sound = (uint8_t)v;
    if (json_get_int(body, "touch_mode", &v)) spec.touch_mode = (uint8_t)v;
    json_get_hex(body, "color1", &spec.color1);
    json_get_hex(body, "color2", &spec.color2);
    json_get_hex(body, "bg_hex", &spec.bg_hex);
    if (json_get_int(body, "count", &v))      spec.count = (uint8_t)v;
    if (json_get_int(body, "speed", &v))      spec.speed = (uint8_t)v;
    if (json_get_int(body, "size", &v))       spec.size = (uint8_t)v;
    if (json_get_int(body, "symmetry", &v))   spec.symmetry = (uint8_t)v;
    if (json_get_int(body, "tilt_react", &v)) spec.tilt_react = (uint8_t)v;
    if (json_get_int(body, "glow", &v))       spec.glow = (uint8_t)v;
    char hap_str[24] = {0};
    if (json_get_str(body, "haptic", hap_str, sizeof(hap_str))) {
        spec.haptic = (uint8_t)haptics_effect_from_name(hap_str);
    } else if (json_get_int(body, "haptic", &v)) {
        spec.haptic = (v >= 0 && v < HAPTIC_COUNT) ? (uint8_t)v : 0;
    }

    int saved = storage_save_custom_fidget((int)slot, &spec);
    if (saved < 0) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"All 8 custom slots are full\"}");
    }

    int fid = BOG_CUSTOM_ID_BASE + saved;
    fidget_custom_sync_descs();
    nav_request_reload();
    if (launch != 0) {
        nav_request_launch(fid);
        power_wake_now();
    }
    audio_play_sfx(SFX_SUCCESS, 1.08f, 0.70f);

    char resp[64];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"slot\":%d,\"id\":%d}", saved, fid);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t handle_post_custom_v2(httpd_req_t *req)
{
    int total = req->content_len;
    if (total <= 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Empty V2 design\"}");
    }
    if (total > BOG_DESIGN_MAX_BYTES) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"V2 design exceeds 256 KB limit\"}");
    }

    char *buf = heap_caps_malloc((size_t)total + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc((size_t)total + 1);
    if (!buf) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Out of memory\"}");
    }

    int got = 0, timeouts = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, (size_t)(total - got));
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 6) {
                free(buf);
                httpd_resp_set_status(req, "408 Request Timeout");
                httpd_resp_set_type(req, "application/json");
                return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Upload timed out\"}");
            }
            continue;
        }
        if (r <= 0) {
            free(buf);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_set_type(req, "application/json");
            return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Truncated upload\"}");
        }
        got += r;
        timeouts = 0;
    }
    buf[got] = '\0';

    int launch = 1;
    int launch_slot = -1;
    char qbuf[64] = {0};
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) == ESP_OK) {
        char val[16] = {0};
        if (httpd_query_key_value(qbuf, "launch", val, sizeof(val)) == ESP_OK) {
            launch = atoi(val);
        }
        if (httpd_query_key_value(qbuf, "slot", val, sizeof(val)) == ESP_OK) {
            launch_slot = atoi(val);
        }
    }

    char err_msg[160] = {0};
    int custom_cnt = 0, enabled_cnt = 0;
    bool ok = design_v2_import_json(buf, (size_t)got, err_msg, sizeof(err_msg), &custom_cnt, &enabled_cnt);
    free(buf);

    if (!ok) {
        char eerr[220], resp[280];
        json_escape(eerr, sizeof(eerr), err_msg[0] ? err_msg : "Invalid V2 design");
        snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"%s\"}", eerr);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, resp);
    }

    if (launch != 0 && launch_slot >= 0 && launch_slot < BOG_MAX_CUSTOM && fidget_v2_slot_used(launch_slot)) {
        nav_request_launch(BOG_CUSTOM_ID_BASE + launch_slot);
        power_wake_now();
    }

    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"slot\":%d,\"id\":%d,\"custom_count\":%d}",
             launch_slot, (launch_slot >= 0) ? (BOG_CUSTOM_ID_BASE + launch_slot) : -1, custom_cnt);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t handle_post_custom_delete(httpd_req_t *req)
{
    char body[128];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }

    long slot = -1;
    if (!json_get_int(body, "slot", &slot) || !storage_delete_custom_fidget((int)slot)) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Invalid slot\"}");
    }

    fidget_custom_sync_descs();
    nav_request_reload();
    audio_play_sfx(SFX_POP, 0.85f, 0.60f);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

/* Strict JSON string extractor that preserves control chars & full length for validation */
static bool json_get_str_strict(const char *json, const char *key, char *out, size_t out_sz, bool *truncated)
{
    if (!out || out_sz == 0) return false;
    if (truncated) *truncated = false;
    const char *p = find_json_key(json, key);
    if (!p || *p != '"') return false;
    p++;
    size_t o = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\' && *p) {
            char esc = *p++;
            if (esc == 'n') c = '\n';
            else if (esc == 'r') c = '\r';
            else if (esc == 't') c = '\t';
            else if (esc == 'b') c = '\b';
            else if (esc == 'f') c = '\f';
            else if (esc == 'u' && p[0] && p[1] && p[2] && p[3]) {
                char hex[5] = { p[0], p[1], p[2], p[3], '\0' };
                unsigned long cp = strtoul(hex, NULL, 16);
                p += 4;
                c = (cp <= 0x7F) ? (unsigned char)cp : 0x7F;
            } else {
                c = (unsigned char)esc;
            }
        }
        if (o + 1 < out_sz) {
            out[o++] = (char)c;
        } else if (truncated) {
            *truncated = true;
        }
    }
    out[o] = '\0';
    return true;
}

static esp_err_t handle_post_settings(httpd_req_t *req)
{
    char body[512];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }

    const bog_config_t *c = storage_get();
    long vol = c->volume, bright = c->brightness, accent = c->accent_idx, muted = c->muted ? 1 : 0, slp = c->sleep_mode;
    long boot_snd = c->boot_sound_enabled ? 1 : 0;
    long hap_en = c->haptics_enabled ? 1 : 0;
    long hap_int = c->haptics_intensity;
    long btn_ctrl = c->button_control ? 1 : 0;
    long bp_en = c->bogpass_enabled ? 1 : 0;
    bool was_hap_en = c->haptics_enabled;

    json_get_int(body, "volume",            &vol);
    json_get_int(body, "brightness",        &bright);
    json_get_int(body, "accent_idx",        &accent);
    json_get_int(body, "muted",             &muted);
    json_get_int(body, "boot_sound",        &boot_snd);
    json_get_int(body, "sleep_mode",        &slp);
    json_get_int(body, "haptics_enabled",   &hap_en);
    json_get_int(body, "haptics_intensity", &hap_int);
    json_get_int(body, "button_control",    &btn_ctrl);
    json_get_int(body, "bogpass_enabled",   &bp_en);

    char nick_buf[40] = {0};
    bool nick_trunc = false;
    bool has_nick = json_get_str_strict(body, "bogpass_nick", nick_buf, sizeof(nick_buf), &nick_trunc);
    if (has_nick) {
        char nerr[96] = {0};
        if (nick_trunc || !storage_validate_bogpass_nick(nick_buf, nerr, sizeof(nerr))) {
            char eerr[140], resp[200];
            json_escape(eerr, sizeof(eerr), nick_trunc ? "Name must be 16 characters or fewer." : nerr);
            snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"%s\"}", eerr);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_set_type(req, "application/json");
            return httpd_resp_sendstr(req, resp);
        }
        storage_set_bogpass_nick(nick_buf);
    }

    storage_set_prefs((uint8_t)vol, (uint8_t)bright, (uint8_t)accent, muted != 0, (uint8_t)slp);
    storage_set_boot_sound(boot_snd != 0);
    storage_set_button_control(btn_ctrl != 0);
    storage_set_bogpass_enabled(bp_en != 0);
    bogpass_notify_config_changed();
    haptics_set_intensity((uint8_t)hap_int);
    haptics_set_enabled(hap_en != 0, (!was_hap_en && hap_en != 0));
    display_request_brightness(storage_get()->brightness);
    audio_set_volume(storage_get()->volume);
    audio_set_muted(storage_get()->muted);
    audio_play_sfx(SFX_CLICK, 1.10f, 0.55f);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_get_passport(httpd_req_t *req)
{
    bogpass_status_t st;
    bogpass_get_status(&st);

    bogpass_entry_t *entries = heap_caps_malloc(sizeof(bogpass_entry_t) * BOGPASS_MAX_ENTRIES,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!entries) entries = malloc(sizeof(bogpass_entry_t) * BOGPASS_MAX_ENTRIES);
    char *buf = heap_caps_malloc(20480, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc(20480);
    if (!entries || !buf) {
        free(entries);
        free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_FAIL;
    }

    int count = bogpass_copy_entries(entries, BOGPASS_MAX_ENTRIES);
    const bog_config_t *cfg = storage_get();
    char enick[48], ehi[48];
    json_escape(enick, sizeof(enick), cfg->bogpass_nick);
    json_escape(ehi, sizeof(ehi), st.highest_peer_nick);

    int pos = snprintf(buf, 20480,
        "{\"enabled\":%s,\"suspended\":%s,\"nickname\":\"%s\","
        "\"total_met\":%d,\"max_entries\":%d,"
        "\"highest_peer_met\":%u,\"highest_peer_nick\":\"%s\","
        "\"entries\":[",
        st.enabled ? "true" : "false",
        st.suspended ? "true" : "false",
        enick, count, BOGPASS_MAX_ENTRIES,
        (unsigned)st.highest_peer_met, ehi);
    if (pos < 0 || pos >= 20400) pos = 20400;

    for (int i = 0; i < count && pos < 20200; i++) {
        char id_hex[33], pnick[48], pfav[40];
        bogpass_id_to_hex(entries[i].bog_id, id_hex);
        json_escape(pnick, sizeof(pnick), entries[i].nickname);
        json_escape(pfav, sizeof(pfav), entries[i].fav_fidget);
        int n = snprintf(buf + pos, (size_t)(20480 - pos),
            "%s{\"id\":\"%s\",\"nickname\":\"%s\",\"fav_fidget\":\"%s\","
            "\"first_met\":%lu,\"last_met\":%lu,\"meet_count\":%u,\"peer_total_met\":%u}",
            (i > 0) ? "," : "", id_hex, pnick, pfav,
            (unsigned long)entries[i].first_met_ts,
            (unsigned long)entries[i].last_met_ts,
            (unsigned)entries[i].meet_count,
            (unsigned)entries[i].peer_total_met);
        if (n < 0 || pos + n >= 20470) break;
        pos += n;
    }

    int tail = snprintf(buf + pos, (size_t)(20480 - pos), "]}");
    if (tail > 0 && pos + tail < 20480) pos += tail;

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t ret = httpd_resp_send(req, buf, pos);
    free(entries);
    free(buf);
    return ret;
}

static esp_err_t handle_post_passport_forget(httpd_req_t *req)
{
    char body[128];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }
    char id_hex[40] = {0};
    if (!json_get_str(body, "id", id_hex, sizeof(id_hex)) || !bogpass_forget_entry_hex(id_hex)) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Passport entry not found\"}");
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_passport_reset(httpd_req_t *req)
{
    bogpass_reset_identity();
    audio_play_sfx(SFX_POP, 0.90f, 0.55f);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_launch(httpd_req_t *req)
{
    char body[128];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }
    long id = -1;
    json_get_int(body, "id", &id);
    if (!fidget_catalogue_is_unlocked(id)) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Locked — unlocks at 5,000 taps\"}");
    }
    nav_request_launch((int)id);
    power_wake_now();

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_onboarding(httpd_req_t *req)
{
    char body[256] = {0};
    if (req->content_len > 0 && !read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }

    char cue[24] = {0};
    if (json_get_str(body, "cue", cue, sizeof(cue))) {
        if (strcmp(cue, "welcome") == 0) {
            nav_request_onboarding_cue(ONB_CUE_WELCOME);
        } else if (strcmp(cue, "wifi_ok") == 0) {
            nav_request_onboarding_cue(ONB_CUE_WIFI_OK);
        } else if (strcmp(cue, "try_click") == 0) {
            haptics_play_test_click();
            audio_play_sfx(SFX_CLICK, 1.15f, 0.55f);
        } else if (strcmp(cue, "done") == 0) {
            nav_request_onboarding_cue(ONB_CUE_DONE);
        }
    }

    bool favs_seeded = false;
    long seed_favs = 0;
    if (json_get_int(body, "ensure_default_favs", &seed_favs) && seed_favs != 0) {
        favs_seeded = storage_seed_default_favourites_if_empty();
        if (favs_seeded) {
            nav_request_reload();
        }
    }

    long start_tour = 0;
    if (json_get_int(body, "tour", &start_tour) && start_tour != 0) {
        nav_request_tutorial_start();
        power_wake_now();
    }

    long done = -1;
    if (json_get_int(body, "done", &done) && done >= 0) {
        storage_set_onboarding_done(done != 0);
    }

    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"onboarding_done\":%s,\"favs_seeded\":%s}",
             storage_get()->onboarding_done ? "true" : "false",
             favs_seeded ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t handle_post_find(httpd_req_t *req)
{
    /* Intentionally unauthenticated on LAN: if Bog is lost, the owner cannot read
     * a PIN off its screen. Non-destructive (changes no NVS/settings/Wi-Fi). */
    if (ota_mgr_is_active()) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"OTA update in progress\"}");
    }

    if (nav_is_finding()) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":true,\"already_finding\":true,\"duration_s\":30}");
    }

    nav_request_find_start();
    ESP_LOGI(TAG, "Find-my-Bog triggered from Studio");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"duration_s\":30}");
}

static esp_err_t handle_get_design_export(httpd_req_t *req)
{
    char *buf = malloc(12288);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_FAIL;
    }
    int len = design_io_export_json(buf, 12288);
    if (len < 0) {
        free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Export failed");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"bog-design.json\"");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t ret = httpd_resp_send(req, buf, len);
    free(buf);
    return ret;
}

static esp_err_t handle_post_design_import(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;

    int total = req->content_len;
    if (total <= 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Empty design file\"}");
    }
    if (total > BOG_DESIGN_MAX_BYTES) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Design file exceeds 256 KB limit\"}");
    }

    char *buf = heap_caps_malloc((size_t)total + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc((size_t)total + 1);
    if (!buf) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Out of memory\"}");
    }

    int got = 0;
    int timeouts = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, (size_t)(total - got));
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 6) {
                free(buf);
                httpd_resp_set_status(req, "408 Request Timeout");
                httpd_resp_set_type(req, "application/json");
                return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Upload timed out\"}");
            }
            continue;
        }
        if (r <= 0) {
            free(buf);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_set_type(req, "application/json");
            return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Truncated upload — layout unchanged\"}");
        }
        got += r;
        timeouts = 0;
    }
    buf[got] = '\0';

    char err_msg[128] = {0};
    int custom_cnt = 0, enabled_cnt = 0;
    bool ok = design_io_import_json(buf, (size_t)got, err_msg, sizeof(err_msg), &custom_cnt, &enabled_cnt);
    free(buf);

    if (!ok) {
        char eerr[200], resp[256];
        json_escape(eerr, sizeof(eerr), err_msg[0] ? err_msg : "Invalid design file");
        snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"%s\"}", eerr);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, resp);
    }

    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"custom_imported\":%d,\"enabled_count\":%d}",
             custom_cnt, enabled_cnt);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t handle_get_wifi_scan(httpd_req_t *req)
{
    bog_wifi_ap_t aps[16];
    int n = wifi_scan_networks(aps, 16);

    char *buf = malloc(2048);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_FAIL;
    }

    int pos = snprintf(buf, 2048, "{\"ok\":true,\"networks\":[");
    for (int i = 0; i < n && pos < 1960; i++) {
        char essid[80];
        json_escape(essid, sizeof(essid), aps[i].ssid);
        int wrote = snprintf(buf + pos, (size_t)(2048 - pos),
            "%s{\"ssid\":\"%s\",\"rssi\":%d,\"secured\":%s}",
            (i > 0) ? "," : "", essid, (int)aps[i].rssi, aps[i].secured ? "true" : "false");
        if (wrote < 0 || pos + wrote >= 2040) break;
        pos += wrote;
    }
    pos += snprintf(buf + pos, (size_t)(2048 - pos), "]}");

    httpd_resp_set_type(req, "application/json");
    esp_err_t ret = httpd_resp_send(req, buf, pos);
    free(buf);
    return ret;
}

static esp_err_t handle_post_wifi_connect(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;

    char body[256];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad body");
        return ESP_FAIL;
    }

    char ssid[64] = {0};
    char pass[64] = {0};
    json_get_str(body, "ssid", ssid, sizeof(ssid));
    json_get_str(body, "pass", pass, sizeof(pass));

    if (ssid[0] == '\0') {
        secure_memzero(pass, sizeof(pass));
        secure_memzero(body, sizeof(body));
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"SSID is required\"}");
    }

    wifi_connect_credentials(ssid, pass);
    secure_memzero(pass, sizeof(pass));
    secure_memzero(body, sizeof(body));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_get_wifi_status(httpd_req_t *req)
{
    char ip[20], fqdn[32], err_msg[64], essid[140], eerr[140];
    wifi_get_ip_str(ip, sizeof(ip));
    wifi_get_fqdn(fqdn, sizeof(fqdn));
    wifi_prov_status_t st = wifi_get_prov_status(err_msg, sizeof(err_msg));
    const char *st_str = (st == WIFI_PROV_CONNECTING) ? "connecting" :
                         (st == WIFI_PROV_CONNECTED)  ? "connected"  :
                         (st == WIFI_PROV_FAILED)     ? "failed"     : "idle";

    json_escape(essid, sizeof(essid), storage_get()->wifi_ssid);
    json_escape(eerr, sizeof(eerr), err_msg);

    char buf[512];
    int len = snprintf(buf, sizeof(buf),
        "{\"connected\":%s,\"ap_mode\":%s,\"ap_ssid\":\"%s\","
        "\"ssid\":\"%s\",\"ip\":\"%s\",\"hostname\":\"%s\","
        "\"status\":\"%s\",\"error\":\"%s\"}",
        wifi_is_connected() ? "true" : "false",
        wifi_is_ap_mode() ? "true" : "false",
        BOG_AP_SSID, essid, ip, fqdn, st_str, eerr);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, len);
}

static esp_err_t handle_post_wifi_setup(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;

    char body[128];
    long enable = 1;
    if (read_body(req, body, sizeof(body))) {
        json_get_int(body, "enable", &enable);
    }

    if (enable != 0) wifi_start_setup_ap();
    else             wifi_stop_setup_ap();

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_wifi_forget(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;

    wifi_forget_and_setup();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_factory_reset(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;

    if (ota_mgr_is_active()) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"OTA update in progress\"}");
    }

    ESP_LOGW(TAG, "Factory reset triggered from Bog Studio");
    storage_factory_reset();
    auth_revoke();
    audio_play_sfx(SFX_POP, 0.75f, 0.65f);

    httpd_resp_set_type(req, "application/json");
    esp_err_t ret = httpd_resp_sendstr(req, "{\"ok\":true,\"rebooting\":true}");

    if (!s_factory_reboot_timer) {
        esp_timer_create_args_t args = {
            .callback = factory_reboot_timer_cb,
            .name = "bog_factory_rst",
        };
        if (esp_timer_create(&args, &s_factory_reboot_timer) != ESP_OK) {
            esp_restart();
            return ret;
        }
    }
    esp_timer_stop(s_factory_reboot_timer);
    esp_timer_start_once(s_factory_reboot_timer, 700ULL * 1000ULL);
    return ret;
}

static esp_err_t handle_post_auth_request(httpd_req_t *req)
{
    char body[128] = {0};
    char action[24] = "PROTECTED ACTION";
    if (req->content_len > 0 && read_body(req, body, sizeof(body))) {
        json_get_str(body, "action", action, sizeof(action));
    }

    esp_err_t err = auth_request_pin(action);
    if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Update already in progress\"}");
    }

    char resp[64];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"expires_in\":%d}", (int)BOG_AUTH_PIN_TTL_S);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t handle_post_auth_verify(httpd_req_t *req)
{
    char body[128];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Bad body\"}");
    }

    char pin[16] = {0};
    char token[BOG_AUTH_TOKEN_HEX_LEN + 1] = {0};
    int attempts_left = 0;
    json_get_str(body, "pin", pin, sizeof(pin));

    bool ok = auth_verify_pin(pin, token, sizeof(token), &attempts_left);
    secure_memzero(pin, sizeof(pin));
    secure_memzero(body, sizeof(body));

    if (!ok) {
        char resp[128];
        snprintf(resp, sizeof(resp),
            "{\"ok\":false,\"error\":\"%s\",\"attempts_left\":%d}",
            (attempts_left > 0) ? "Invalid PIN" : "PIN expired or locked — request a new one",
            attempts_left);
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, resp);
    }

    char resp[128];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"token\":\"%s\",\"expires_in\":%d}",
             token, (int)BOG_AUTH_TOKEN_TTL_S);
    secure_memzero(token, sizeof(token));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t handle_post_auth_logout(httpd_req_t *req)
{
    auth_revoke();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_post_ota(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;

    if (ota_mgr_is_active()) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Update already in progress\"}");
    }

    int total = req->content_len;
    if (total <= 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Empty firmware upload\"}");
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"No OTA partition found\"}");
    }
    if ((size_t)total > part->size) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Firmware larger than OTA slot\"}");
    }

    uint8_t *buf = malloc(4096);
    if (!buf) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Out of memory\"}");
    }

    esp_ota_handle_t ota_h = 0;
    bool begun = false;
    int received = 0;
    int timeouts = 0;
    int chunks = 0;

    while (received < total) {
        int to_read = total - received;
        if (to_read > 4096) to_read = 4096;
        int r = httpd_req_recv(req, (char *)buf, (size_t)to_read);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 8) {
                if (begun) esp_ota_abort(ota_h);
                ota_mgr_fail_ui("Upload timed out");
                free(buf);
                httpd_resp_set_status(req, "408 Request Timeout");
                httpd_resp_set_type(req, "application/json");
                return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Upload timed out\"}");
            }
            continue;
        }
        if (r <= 0) {
            if (begun) esp_ota_abort(ota_h);
            ota_mgr_fail_ui("Upload interrupted");
            free(buf);
            return ESP_FAIL;
        }
        timeouts = 0;

        if (!begun) {
            if (buf[0] != 0xE9) {
                free(buf);
                httpd_resp_set_status(req, "400 Bad Request");
                httpd_resp_set_type(req, "application/json");
                return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Invalid firmware file (not an ESP32 .bin)\"}");
            }
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota_h) != ESP_OK) {
                free(buf);
                httpd_resp_set_status(req, "500 Internal Server Error");
                httpd_resp_set_type(req, "application/json");
                return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"esp_ota_begin failed\"}");
            }
            begun = true;
            ota_mgr_begin_ui("FLASHING...");
        }

        if (esp_ota_write(ota_h, buf, (size_t)r) != ESP_OK) {
            esp_ota_abort(ota_h);
            ota_mgr_fail_ui("Flash write error");
            free(buf);
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_set_type(req, "application/json");
            return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Flash write failed\"}");
        }

        received += r;
        chunks++;
        int pct = (int)(((int64_t)received * 98) / total);
        ota_mgr_update_ui(pct, "FLASHING...");
        if ((chunks & 7) == 0) vTaskDelay(1);
    }

    free(buf);
    ota_mgr_update_ui(99, "VERIFYING...");

    if (!begun || esp_ota_end(ota_h) != ESP_OK) {
        ota_mgr_fail_ui("Firmware verification failed");
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Firmware verification failed\"}");
    }

    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        ota_mgr_fail_ui("Failed to switch boot slot");
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Failed to switch boot slot\"}");
    }

    ota_mgr_update_ui(100, "REBOOTING!");
    audio_play_sfx(SFX_SUCCESS, 1.05f, 0.80f);
    ESP_LOGI(TAG, "Local OTA complete (%d bytes -> %s)", received, part->label);

    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"rebooting\":true,\"next_slot\":\"%s\"}", part->label);
    httpd_resp_set_type(req, "application/json");
    esp_err_t ret = httpd_resp_sendstr(req, resp);
    ota_mgr_schedule_reboot(800);
    return ret;
}

static esp_err_t handle_post_ota_url(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;

    char body[576];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Bad body\"}");
    }

    char url[512] = {0};
    json_get_str(body, "url", url, sizeof(url));
    esp_err_t err = ota_mgr_start_url(url);
    if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Update already in progress\"}");
    }
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Enter a valid http:// or https:// .bin URL\"}");
    }

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_get_ota_status(httpd_req_t *req)
{
    char e_st[80], e_err[200];
    json_escape(e_st, sizeof(e_st), ota_mgr_get_status());
    json_escape(e_err, sizeof(e_err), ota_mgr_get_error());

    char buf[360];
    int len = snprintf(buf, sizeof(buf),
        "{\"active\":%s,\"progress\":%d,\"status\":\"%s\",\"error\":\"%s\"}",
        ota_mgr_is_active() ? "true" : "false",
        ota_mgr_get_progress(), e_st, e_err);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, len);
}

static esp_err_t handle_not_found(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    const char *uri = req->uri;
    bool is_captive = wifi_is_ap_mode() ||
                      strcmp(uri, "/generate_204") == 0 ||
                      strcmp(uri, "/gen_204") == 0 ||
                      strcmp(uri, "/hotspot-detect.html") == 0 ||
                      strcmp(uri, "/canonical.html") == 0 ||
                      strcmp(uri, "/connecttest.txt") == 0 ||
                      strcmp(uri, "/ncsi.txt") == 0 ||
                      strcmp(uri, "/fwlink") == 0;
    if (is_captive) {
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "http://bog.fidget/");
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_sendstr(req,
            "<!DOCTYPE html><html><head><meta http-equiv='refresh' content='0;url=http://bog.fidget/'></head>"
            "<body><a href='http://bog.fidget/'>Open Bog Studio Setup</a></body></html>");
    }
    httpd_resp_send_404(req);
    return ESP_FAIL;
}

void web_server_start(void)
{
    if (s_srv) return;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 32;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 15;
    cfg.lru_purge_enable = true;

    if (httpd_start(&s_srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server");
        return;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",                  .method = HTTP_GET,  .handler = handle_index },
        { .uri = "/api/state",         .method = HTTP_GET,  .handler = handle_get_state },
        { .uri = "/api/fidgets",       .method = HTTP_POST, .handler = handle_post_fidgets },
        { .uri = "/api/fidgets/reset", .method = HTTP_POST, .handler = handle_post_fidgets_reset },
        { .uri = "/api/custom",        .method = HTTP_POST, .handler = handle_post_custom },
        { .uri = "/api/custom/v2",     .method = HTTP_POST, .handler = handle_post_custom_v2 },
        { .uri = "/api/custom/delete", .method = HTTP_POST, .handler = handle_post_custom_delete },
        { .uri = "/api/settings",      .method = HTTP_POST, .handler = handle_post_settings },
        { .uri = "/api/launch",        .method = HTTP_POST, .handler = handle_post_launch },
        { .uri = "/api/onboarding",    .method = HTTP_POST, .handler = handle_post_onboarding },
        { .uri = "/api/find",          .method = HTTP_POST, .handler = handle_post_find },
        { .uri = "/api/passport",        .method = HTTP_GET,  .handler = handle_get_passport },
        { .uri = "/api/passport/forget", .method = HTTP_POST, .handler = handle_post_passport_forget },
        { .uri = "/api/passport/reset",  .method = HTTP_POST, .handler = handle_post_passport_reset },
        { .uri = "/api/design/export", .method = HTTP_GET,  .handler = handle_get_design_export },
        { .uri = "/api/design/import", .method = HTTP_POST, .handler = handle_post_design_import },
        { .uri = "/api/wifi/scan",     .method = HTTP_GET,  .handler = handle_get_wifi_scan },
        { .uri = "/api/wifi/connect",  .method = HTTP_POST, .handler = handle_post_wifi_connect },
        { .uri = "/api/wifi/status",   .method = HTTP_GET,  .handler = handle_get_wifi_status },
        { .uri = "/api/wifi/setup",    .method = HTTP_POST, .handler = handle_post_wifi_setup },
        { .uri = "/api/wifi/forget",   .method = HTTP_POST, .handler = handle_post_wifi_forget },
        { .uri = "/api/factory-reset", .method = HTTP_POST, .handler = handle_post_factory_reset },
        { .uri = "/api/ota",           .method = HTTP_POST, .handler = handle_post_ota },
        { .uri = "/api/ota/url",       .method = HTTP_POST, .handler = handle_post_ota_url },
        { .uri = "/api/ota/status",    .method = HTTP_GET,  .handler = handle_get_ota_status },
        { .uri = "/api/auth/request",  .method = HTTP_POST, .handler = handle_post_auth_request },
        { .uri = "/api/auth/verify",   .method = HTTP_POST, .handler = handle_post_auth_verify },
        { .uri = "/api/auth/logout",   .method = HTTP_POST, .handler = handle_post_auth_logout },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_srv, &uris[i]);
    }
    httpd_register_err_handler(s_srv, HTTPD_404_NOT_FOUND, handle_not_found);

    char ip[20], fqdn[32];
    wifi_get_ip_str(ip, sizeof(ip));
    wifi_get_fqdn(fqdn, sizeof(fqdn));
    ESP_LOGI(TAG, "Bog Studio web app live at http://%s/ (http://%s/)", fqdn, ip);
}

void web_server_stop(void)
{
    if (s_srv) {
        httpd_stop(s_srv);
        s_srv = NULL;
    }
}
