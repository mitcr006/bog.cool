#include "web/design_io.h"
#include "web/design_v2_io.h"
#include "web/ota_mgr.h"
#include "core/storage.h"
#include "core/haptics.h"
#include "core/power.h"
#include "core/nav.h"
#include "fidgets/fidget_catalogue.h"
#include "fidgets/fidget_custom.h"
#include "audio/audio_engine.h"
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_JSON_DEPTH 12

static void json_escape_str(char *dst, size_t dst_sz, const char *src)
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

int design_io_export_json(char *dst, size_t dst_sz)
{
    if (!dst || dst_sz < 512) return -1;
    const bog_config_t *cfg = storage_get();
    char fw_slot[20], fw_ver[32], fw_built[48];
    ota_mgr_get_info(fw_slot, sizeof(fw_slot), fw_ver, sizeof(fw_ver), fw_built, sizeof(fw_built));
    char efw[48];
    json_escape_str(efw, sizeof(efw), fw_ver);

    int pos = snprintf(dst, dst_sz,
        "{\"bog_design_version\":%d,\"firmware_version\":\"%s\","
        "\"settings\":{\"accent_idx\":%u,\"brightness\":%u,\"volume\":%u,"
        "\"muted\":%s,\"sleep_mode\":%u,\"haptics_enabled\":%s,\"haptics_intensity\":%u},"
        "\"fidgets\":{\"order\":[",
        BOG_DESIGN_VERSION, efw,
        (unsigned)cfg->accent_idx, (unsigned)cfg->brightness, (unsigned)cfg->volume,
        cfg->muted ? "true" : "false", (unsigned)cfg->sleep_mode,
        cfg->haptics_enabled ? "true" : "false", (unsigned)cfg->haptics_intensity);
    if (pos < 0 || (size_t)pos >= dst_sz - 32) return -1;

    for (int i = 0; i < cfg->fidget_order_count && i < BOG_MAX_FIDGETS; i++) {
        int n = snprintf(dst + pos, dst_sz - (size_t)pos, "%s%u", i ? "," : "", (unsigned)cfg->fidget_order[i]);
        if (n < 0 || (size_t)(pos + n) >= dst_sz - 32) return -1;
        pos += n;
    }

    int n = snprintf(dst + pos, dst_sz - (size_t)pos, "],\"enabled_ids\":[");
    if (n < 0 || (size_t)(pos + n) >= dst_sz - 32) return -1;
    pos += n;

    bool first = true;
    for (int i = 0; i < cfg->fidget_order_count && i < BOG_MAX_FIDGETS; i++) {
        uint8_t id = cfg->fidget_order[i];
        if (id < BOG_MAX_FIDGETS && (cfg->fidget_enabled_mask & (1ULL << id)) != 0) {
            n = snprintf(dst + pos, dst_sz - (size_t)pos, "%s%u", first ? "" : ",", (unsigned)id);
            if (n < 0 || (size_t)(pos + n) >= dst_sz - 32) return -1;
            pos += n;
            first = false;
        }
    }

    n = snprintf(dst + pos, dst_sz - (size_t)pos, "]},\"custom\":[");
    if (n < 0 || (size_t)(pos + n) >= dst_sz - 32) return -1;
    pos += n;

    first = true;
    for (int slot = 0; slot < BOG_MAX_CUSTOM; slot++) {
        const bog_custom_fidget_t *cf = &cfg->custom[slot];
        if (!cf->used) continue;
        char ename[40], eprompt[140];
        json_escape_str(ename, sizeof(ename), cf->name);
        json_escape_str(eprompt, sizeof(eprompt), cf->prompt);
        n = snprintf(dst + pos, dst_sz - (size_t)pos,
            "%s{\"slot\":%d,\"name\":\"%s\",\"prompt\":\"%s\","
            "\"engine\":%u,\"shape\":%u,\"sound\":%u,\"touch_mode\":%u,"
            "\"color1\":\"#%06lx\",\"color2\":\"#%06lx\",\"bg_hex\":\"#%06lx\","
            "\"count\":%u,\"speed\":%u,\"size\":%u,\"symmetry\":%u,"
            "\"tilt_react\":%u,\"glow\":%u,\"haptic\":\"%s\"}",
            first ? "" : ",", slot, ename, eprompt,
            (unsigned)cf->engine, (unsigned)cf->shape, (unsigned)cf->sound, (unsigned)cf->touch_mode,
            (unsigned long)cf->color1, (unsigned long)cf->color2, (unsigned long)cf->bg_hex,
            (unsigned)cf->count, (unsigned)cf->speed, (unsigned)cf->size, (unsigned)cf->symmetry,
            (unsigned)cf->tilt_react, (unsigned)cf->glow, haptics_effect_name((HapticEffect)cf->haptic));
        if (n < 0 || (size_t)(pos + n) >= dst_sz - 16) return -1;
        pos += n;
        first = false;
    }

    n = snprintf(dst + pos, dst_sz - (size_t)pos, "]}");
    if (n < 0 || (size_t)(pos + n) >= dst_sz) return -1;
    pos += n;
    return pos;
}

/* ---------- Strict bounded recursive-descent JSON parser for v1 import ---------- */

typedef struct {
    const char *s;
    size_t len;
    size_t pos;
    int depth;
    char err[112];
} jparse_t;

static void jerr(jparse_t *p, const char *msg)
{
    if (p->err[0] == '\0') {
        strlcpy(p->err, msg ? msg : "Invalid JSON", sizeof(p->err));
    }
}

static void jws(jparse_t *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static int jpeek(jparse_t *p)
{
    jws(p);
    return (p->pos < p->len) ? (unsigned char)p->s[p->pos] : -1;
}

static bool jparse_string(jparse_t *p, char *out, size_t out_sz)
{
    jws(p);
    if (p->pos >= p->len || p->s[p->pos] != '"') {
        jerr(p, "Expected string value");
        return false;
    }
    p->pos++;
    size_t o = 0;
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') {
            if (out && out_sz > 0) out[o] = '\0';
            return true;
        }
        if (c < 0x20) {
            jerr(p, "Unescaped control character in string");
            return false;
        }
        if (c == '\\') {
            if (p->pos >= p->len) {
                jerr(p, "Truncated string escape");
                return false;
            }
            char esc = p->s[p->pos++];
            char rep = esc;
            switch (esc) {
                case '"': case '\\': case '/': rep = esc; break;
                case 'b': case 'f': case 'n': case 'r': case 't': rep = ' '; break;
                case 'u': {
                    if (p->pos + 4 > p->len) {
                        jerr(p, "Truncated unicode escape");
                        return false;
                    }
                    unsigned val = 0;
                    for (int k = 0; k < 4; k++) {
                        char h = p->s[p->pos++];
                        if (!isxdigit((unsigned char)h)) {
                            jerr(p, "Invalid unicode escape");
                            return false;
                        }
                        val <<= 4;
                        if (h >= '0' && h <= '9') val |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') val |= (unsigned)(10 + h - 'a');
                        else val |= (unsigned)(10 + h - 'A');
                    }
                    rep = (val >= 0x20 && val < 0x7F) ? (char)val : ' ';
                    break;
                }
                default:
                    jerr(p, "Invalid escape sequence in string");
                    return false;
            }
            if (out && o + 1 < out_sz) out[o++] = rep;
        } else {
            if (out && o + 1 < out_sz) out[o++] = (char)c;
        }
    }
    jerr(p, "Unterminated string (file may be truncated)");
    return false;
}

static bool jparse_int(jparse_t *p, long *out)
{
    jws(p);
    if (p->pos >= p->len) {
        jerr(p, "Unexpected end of file while reading number");
        return false;
    }
    size_t start = p->pos;
    if (p->s[p->pos] == '-') p->pos++;
    if (p->pos >= p->len || !isdigit((unsigned char)p->s[p->pos])) {
        jerr(p, "Expected integer value");
        return false;
    }
    if (p->s[p->pos] == '0') {
        p->pos++;
        if (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) {
            jerr(p, "Invalid leading zero in number");
            return false;
        }
    } else {
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    if (p->pos < p->len && (p->s[p->pos] == '.' || p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        jerr(p, "Expected integer, found floating-point number");
        return false;
    }
    size_t nlen = p->pos - start;
    if (nlen == 0 || nlen > 18) {
        jerr(p, "Integer out of range");
        return false;
    }
    char tmp[24];
    memcpy(tmp, p->s + start, nlen);
    tmp[nlen] = '\0';
    char *end = NULL;
    long v = strtol(tmp, &end, 10);
    if (!end || *end != '\0') {
        jerr(p, "Malformed integer");
        return false;
    }
    if (out) *out = v;
    return true;
}

static bool jparse_bool(jparse_t *p, bool *out)
{
    jws(p);
    if (p->pos + 4 <= p->len && memcmp(p->s + p->pos, "true", 4) == 0) {
        p->pos += 4;
        if (out) *out = true;
        return true;
    }
    if (p->pos + 5 <= p->len && memcmp(p->s + p->pos, "false", 5) == 0) {
        p->pos += 5;
        if (out) *out = false;
        return true;
    }
    jerr(p, "Expected boolean value");
    return false;
}

static bool jskip_value(jparse_t *p);

static bool jskip_number(jparse_t *p)
{
    jws(p);
    if (p->pos < p->len && p->s[p->pos] == '-') p->pos++;
    if (p->pos >= p->len || !isdigit((unsigned char)p->s[p->pos])) {
        jerr(p, "Invalid number");
        return false;
    }
    if (p->s[p->pos] == '0') {
        p->pos++;
    } else {
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    if (p->pos < p->len && p->s[p->pos] == '.') {
        p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->s[p->pos])) {
            jerr(p, "Invalid decimal number");
            return false;
        }
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->s[p->pos])) {
            jerr(p, "Invalid exponent in number");
            return false;
        }
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    return true;
}

static bool jskip_value(jparse_t *p)
{
    int c = jpeek(p);
    if (c < 0) { jerr(p, "Unexpected end of JSON"); return false; }
    if (c == '"') return jparse_string(p, NULL, 0);
    if (c == '-' || isdigit(c)) return jskip_number(p);
    if (c == 't') {
        if (p->pos + 4 <= p->len && memcmp(p->s + p->pos, "true", 4) == 0) { p->pos += 4; return true; }
        jerr(p, "Invalid literal"); return false;
    }
    if (c == 'f') {
        if (p->pos + 5 <= p->len && memcmp(p->s + p->pos, "false", 5) == 0) { p->pos += 5; return true; }
        jerr(p, "Invalid literal"); return false;
    }
    if (c == 'n') {
        if (p->pos + 4 <= p->len && memcmp(p->s + p->pos, "null", 4) == 0) { p->pos += 4; return true; }
        jerr(p, "Invalid literal"); return false;
    }
    if (c == '[') {
        if (++p->depth > MAX_JSON_DEPTH) { jerr(p, "JSON nested too deeply"); return false; }
        p->pos++;
        if (jpeek(p) == ']') { p->pos++; p->depth--; return true; }
        while (1) {
            if (!jskip_value(p)) return false;
            int nc = jpeek(p);
            if (nc == ',') { p->pos++; continue; }
            if (nc == ']') { p->pos++; p->depth--; return true; }
            jerr(p, "Malformed JSON array"); return false;
        }
    }
    if (c == '{') {
        if (++p->depth > MAX_JSON_DEPTH) { jerr(p, "JSON nested too deeply"); return false; }
        p->pos++;
        if (jpeek(p) == '}') { p->pos++; p->depth--; return true; }
        while (1) {
            if (!jparse_string(p, NULL, 0)) return false;
            if (jpeek(p) != ':') { jerr(p, "Expected ':' in object"); return false; }
            p->pos++;
            if (!jskip_value(p)) return false;
            int nc = jpeek(p);
            if (nc == ',') { p->pos++; continue; }
            if (nc == '}') { p->pos++; p->depth--; return true; }
            jerr(p, "Malformed JSON object"); return false;
        }
    }
    jerr(p, "Unexpected token in JSON");
    return false;
}

static bool parse_hex_color(jparse_t *p, uint32_t *out)
{
    int c = jpeek(p);
    if (c == '"') {
        char buf[16] = {0};
        if (!jparse_string(p, buf, sizeof(buf))) return false;
        const char *q = buf;
        if (*q == '#') q++;
        if (strlen(q) != 6) return false;
        for (int i = 0; i < 6; i++) {
            if (!isxdigit((unsigned char)q[i])) return false;
        }
        *out = (uint32_t)strtoul(q, NULL, 16) & 0xFFFFFFU;
        return true;
    }
    if (c == '-' || isdigit(c)) {
        long v = 0;
        if (!jparse_int(p, &v) || v < 0 || v > 0xFFFFFFL) return false;
        *out = (uint32_t)v;
        return true;
    }
    return false;
}

typedef struct {
    bool has_version;
    long version;

    bool has_settings;
    bool has_accent, has_bright, has_vol;
    uint8_t accent_idx;
    uint8_t brightness;
    uint8_t volume;
    bool muted;
    uint8_t sleep_mode;
    bool haptics_enabled;
    uint8_t haptics_intensity;

    bool has_fidgets;
    bool has_order;
    bool has_enabled;
    uint8_t order[BOG_MAX_FIDGETS];
    int order_count;
    uint64_t enabled_mask;

    bog_custom_fidget_t customs[BOG_MAX_CUSTOM];
    bool custom_slot_taken[BOG_MAX_CUSTOM];
} design_draft_t;

static bool parse_settings_obj(jparse_t *p, design_draft_t *d)
{
    if (jpeek(p) != '{') { jerr(p, "'settings' must be a JSON object"); return false; }
    p->pos++;
    d->has_settings = true;
    if (jpeek(p) == '}') { p->pos++; return true; }

    while (1) {
        char key[32] = {0};
        if (!jparse_string(p, key, sizeof(key))) return false;
        if (jpeek(p) != ':') { jerr(p, "Expected ':' in settings"); return false; }
        p->pos++;

        long v = 0;
        bool b = false;
        if (strcmp(key, "accent_idx") == 0) {
            if (!jparse_int(p, &v) || v < 0 || v >= BOG_ACCENT_COUNT) {
                jerr(p, "Invalid settings.accent_idx"); return false;
            }
            d->accent_idx = (uint8_t)v;
            d->has_accent = true;
        } else if (strcmp(key, "brightness") == 0) {
            if (!jparse_int(p, &v) || v < 0 || v > 100) {
                jerr(p, "Invalid settings.brightness (expected 15-100)"); return false;
            }
            if (v < 15) v = 15;
            d->brightness = (uint8_t)v;
            d->has_bright = true;
        } else if (strcmp(key, "volume") == 0) {
            if (!jparse_int(p, &v) || v < 0 || v > 100) {
                jerr(p, "Invalid settings.volume (expected 0-100)"); return false;
            }
            d->volume = (uint8_t)v;
            d->has_vol = true;
        } else if (strcmp(key, "muted") == 0) {
            if (!jparse_bool(p, &b)) { jerr(p, "Invalid settings.muted"); return false; }
            d->muted = b;
        } else if (strcmp(key, "sleep_mode") == 0) {
            if (!jparse_int(p, &v) || v < 0 || v > 2) {
                jerr(p, "Invalid settings.sleep_mode (expected 0-2)"); return false;
            }
            d->sleep_mode = (uint8_t)v;
        } else if (strcmp(key, "haptics_enabled") == 0) {
            if (!jparse_bool(p, &b)) { jerr(p, "Invalid settings.haptics_enabled"); return false; }
            d->haptics_enabled = b;
        } else if (strcmp(key, "haptics_intensity") == 0) {
            if (!jparse_int(p, &v) || v < 0 || v > 100) {
                jerr(p, "Invalid settings.haptics_intensity (expected 0-100)"); return false;
            }
            d->haptics_intensity = (uint8_t)v;
        } else {
            /* Ignore unknown fields cleanly */
            if (!jskip_value(p)) return false;
        }

        int nc = jpeek(p);
        if (nc == ',') { p->pos++; continue; }
        if (nc == '}') { p->pos++; return true; }
        jerr(p, "Malformed settings object"); return false;
    }
}

static bool parse_id_array(jparse_t *p, uint8_t *out_order, int *out_cnt, uint64_t *out_mask)
{
    if (jpeek(p) != '[') { jerr(p, "Expected array of fidget IDs"); return false; }
    p->pos++;
    if (jpeek(p) == ']') { p->pos++; return true; }

    while (1) {
        int c = jpeek(p);
        if (c == '-' || isdigit(c)) {
            long id = -1;
            size_t saved = p->pos;
            if (jparse_int(p, &id)) {
                if (fidget_catalogue_is_valid_id((int)id)) {
                    if (out_order && out_cnt && *out_cnt < BOG_MAX_FIDGETS) {
                        out_order[(*out_cnt)++] = (uint8_t)id;
                    }
                    if (out_mask) {
                        *out_mask |= (1ULL << (uint64_t)id);
                    }
                }
            } else {
                /* Drop malformed numeric entry (e.g. float) if syntactically valid JSON number */
                p->pos = saved;
                p->err[0] = '\0';
                if (!jskip_value(p)) return false;
            }
        } else {
            /* Drop malformed non-integer array entry safely */
            if (!jskip_value(p)) return false;
        }

        int nc = jpeek(p);
        if (nc == ',') { p->pos++; continue; }
        if (nc == ']') { p->pos++; return true; }
        jerr(p, "Malformed fidget ID array"); return false;
    }
}

static bool parse_fidgets_obj(jparse_t *p, design_draft_t *d)
{
    if (jpeek(p) != '{') { jerr(p, "'fidgets' must be a JSON object"); return false; }
    p->pos++;
    d->has_fidgets = true;
    if (jpeek(p) == '}') { p->pos++; return true; }

    while (1) {
        char key[32] = {0};
        if (!jparse_string(p, key, sizeof(key))) return false;
        if (jpeek(p) != ':') { jerr(p, "Expected ':' in fidgets"); return false; }
        p->pos++;

        if (strcmp(key, "order") == 0) {
            d->order_count = 0;
            if (!parse_id_array(p, d->order, &d->order_count, NULL)) return false;
            d->has_order = true;
        } else if (strcmp(key, "enabled_ids") == 0) {
            d->enabled_mask = 0;
            if (!parse_id_array(p, NULL, NULL, &d->enabled_mask)) return false;
            d->has_enabled = true;
        } else {
            if (!jskip_value(p)) return false;
        }

        int nc = jpeek(p);
        if (nc == ',') { p->pos++; continue; }
        if (nc == '}') { p->pos++; return true; }
        jerr(p, "Malformed fidgets object"); return false;
    }
}

static bool parse_custom_entry(jparse_t *p, design_draft_t *d)
{
    if (jpeek(p) != '{') {
        /* Malformed entry in custom array -> drop cleanly */
        return jskip_value(p);
    }
    p->pos++;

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

    long slot = -1;
    bool valid_entry = true;
    bool has_name = false;

    if (jpeek(p) == '}') { p->pos++; return true; }

    while (1) {
        char key[32] = {0};
        if (!jparse_string(p, key, sizeof(key))) return false;
        if (jpeek(p) != ':') { jerr(p, "Expected ':' in custom fidget"); return false; }
        p->pos++;

        size_t val_pos = p->pos;
        long v = 0;
        if (strcmp(key, "slot") == 0) {
            if (jparse_int(p, &v) && v >= 0 && v < BOG_MAX_CUSTOM) {
                slot = v;
            } else {
                valid_entry = false;
                p->pos = val_pos; p->err[0] = '\0';
                if (!jskip_value(p)) return false;
            }
        } else if (strcmp(key, "name") == 0) {
            if (jpeek(p) == '"' && jparse_string(p, spec.name, sizeof(spec.name))) {
                has_name = (spec.name[0] != '\0');
            } else {
                valid_entry = false;
                p->pos = val_pos; p->err[0] = '\0';
                if (!jskip_value(p)) return false;
            }
        } else if (strcmp(key, "prompt") == 0) {
            if (jpeek(p) == '"') {
                if (!jparse_string(p, spec.prompt, sizeof(spec.prompt))) return false;
            } else {
                if (!jskip_value(p)) return false;
            }
        } else if (strcmp(key, "engine") == 0) {
            if (jparse_int(p, &v) && v >= 0 && v < CUSTOM_ENGINE_COUNT) spec.engine = (uint8_t)v;
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "shape") == 0) {
            if (jparse_int(p, &v) && v >= 0 && v < CUSTOM_SHAPE_COUNT) spec.shape = (uint8_t)v;
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "sound") == 0) {
            if (jparse_int(p, &v) && v >= 0 && v < CUSTOM_SOUND_COUNT) spec.sound = (uint8_t)v;
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "touch_mode") == 0) {
            if (jparse_int(p, &v) && v >= 0 && v < CUSTOM_TOUCH_COUNT) spec.touch_mode = (uint8_t)v;
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "color1") == 0) {
            if (!parse_hex_color(p, &spec.color1)) { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "color2") == 0) {
            if (!parse_hex_color(p, &spec.color2)) { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "bg_hex") == 0) {
            if (!parse_hex_color(p, &spec.bg_hex)) { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "count") == 0) {
            if (jparse_int(p, &v)) spec.count = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "speed") == 0) {
            if (jparse_int(p, &v)) spec.speed = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "size") == 0) {
            if (jparse_int(p, &v)) spec.size = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "symmetry") == 0) {
            if (jparse_int(p, &v)) spec.symmetry = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "tilt_react") == 0) {
            if (jparse_int(p, &v)) spec.tilt_react = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "glow") == 0) {
            if (jparse_int(p, &v)) spec.glow = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            else { p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false; }
        } else if (strcmp(key, "haptic") == 0) {
            if (jpeek(p) == '"') {
                char hname[24] = {0};
                if (jparse_string(p, hname, sizeof(hname))) {
                    spec.haptic = (uint8_t)haptics_effect_from_name(hname);
                } else { return false; }
            } else if (jparse_int(p, &v)) {
                spec.haptic = (v >= 0 && v < HAPTIC_COUNT) ? (uint8_t)v : 0;
            } else {
                p->pos = val_pos; p->err[0] = '\0'; if (!jskip_value(p)) return false;
            }
        } else {
            if (!jskip_value(p)) return false;
        }

        int nc = jpeek(p);
        if (nc == ',') { p->pos++; continue; }
        if (nc == '}') { p->pos++; break; }
        jerr(p, "Malformed custom fidget object"); return false;
    }

    if (valid_entry && has_name) {
        if (slot < 0) {
            for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
                if (!d->custom_slot_taken[i]) { slot = i; break; }
            }
        }
        if (slot >= 0 && slot < BOG_MAX_CUSTOM && !d->custom_slot_taken[slot]) {
            spec.used = 1;
            storage_clamp_custom(&spec);
            d->customs[slot] = spec;
            d->custom_slot_taken[slot] = true;
        }
    }
    return true;
}

static bool parse_custom_array(jparse_t *p, design_draft_t *d)
{
    if (jpeek(p) != '[') { jerr(p, "'custom' must be a JSON array"); return false; }
    p->pos++;
    if (jpeek(p) == ']') { p->pos++; return true; }

    while (1) {
        if (!parse_custom_entry(p, d)) return false;
        int nc = jpeek(p);
        if (nc == ',') { p->pos++; continue; }
        if (nc == ']') { p->pos++; return true; }
        jerr(p, "Malformed custom fidget array"); return false;
    }
}

/* Lightweight top-level peek for bog_design_version == 2 so V1 path stays untouched */
static bool json_is_v2_version(const char *json, size_t len)
{
    jparse_t p = { .s = json, .len = len, .pos = 0, .depth = 0, .err = {0} };
    if (jpeek(&p) != '{') return false;
    p.pos++;
    if (jpeek(&p) == '}') return false;
    while (1) {
        char key[36] = {0};
        if (!jparse_string(&p, key, sizeof(key))) return false;
        if (jpeek(&p) != ':') return false;
        p.pos++;
        if (strcmp(key, "bog_design_version") == 0) {
            long ver = 0;
            return jparse_int(&p, &ver) && ver == 2;
        }
        if (!jskip_value(&p)) return false;
        int nc = jpeek(&p);
        if (nc == ',') { p.pos++; continue; }
        return false;
    }
}

bool design_io_import_json(const char *json, size_t len,
                           char *err_msg, size_t err_sz,
                           int *out_custom_count, int *out_enabled_count)
{
    if (err_msg && err_sz > 0) err_msg[0] = '\0';
    if (!json || len == 0 || len > BOG_DESIGN_MAX_BYTES) {
        if (err_msg && err_sz > 0) strlcpy(err_msg, "Design file empty or exceeds 256 KB limit", err_sz);
        return false;
    }

    /* Additive V2 dispatch (V1 designs fall straight through to unmodified V1 parser) */
    if (json_is_v2_version(json, len)) {
        return design_v2_import_json(json, len, err_msg, err_sz, out_custom_count, out_enabled_count);
    }

    jparse_t p = { .s = json, .len = len, .pos = 0, .depth = 0, .err = {0} };
    const bog_config_t *cur = storage_get();

    design_draft_t *d = calloc(1, sizeof(design_draft_t));
    if (!d) {
        if (err_msg && err_sz > 0) strlcpy(err_msg, "Out of memory", err_sz);
        return false;
    }
    /* Defaults for optional settings keys preserve current device values */
    d->muted = cur->muted;
    d->sleep_mode = cur->sleep_mode;
    d->haptics_enabled = cur->haptics_enabled;
    d->haptics_intensity = cur->haptics_intensity;

    if (jpeek(&p) != '{') {
        jerr(&p, "Design file must be a JSON object");
        goto fail;
    }
    p.pos++;

    if (jpeek(&p) != '}') {
        while (1) {
            char key[36] = {0};
            if (!jparse_string(&p, key, sizeof(key))) goto fail;
            if (jpeek(&p) != ':') { jerr(&p, "Expected ':' after key"); goto fail; }
            p.pos++;

            if (strcmp(key, "bog_design_version") == 0) {
                if (!jparse_int(&p, &d->version)) {
                    jerr(&p, "bog_design_version must be an integer");
                    goto fail;
                }
                d->has_version = true;
            } else if (strcmp(key, "settings") == 0) {
                if (!parse_settings_obj(&p, d)) goto fail;
            } else if (strcmp(key, "fidgets") == 0) {
                if (!parse_fidgets_obj(&p, d)) goto fail;
            } else if (strcmp(key, "custom") == 0) {
                if (!parse_custom_array(&p, d)) goto fail;
            } else {
                /* Unknown top-level keys (including firmware_version or ignored fields) skipped safely */
                if (!jskip_value(&p)) goto fail;
            }

            int nc = jpeek(&p);
            if (nc == ',') { p.pos++; continue; }
            if (nc == '}') { p.pos++; break; }
            jerr(&p, "Malformed top-level JSON object");
            goto fail;
        }
    } else {
        p.pos++;
    }

    if (jpeek(&p) != -1) {
        jerr(&p, "Unexpected trailing data after JSON object");
        goto fail;
    }

    /* Validate required v1 schema fields */
    if (!d->has_version || d->version != BOG_DESIGN_VERSION) {
        jerr(&p, "Unsupported or missing bog_design_version (expected 1)");
        goto fail;
    }
    if (!d->has_settings || !d->has_accent || !d->has_bright || !d->has_vol) {
        jerr(&p, "Missing required settings (accent_idx, brightness, volume)");
        goto fail;
    }
    if (!d->has_fidgets || !d->has_order || !d->has_enabled) {
        jerr(&p, "Missing required fidgets layout (order, enabled_ids)");
        goto fail;
    }

    /* All checks passed -> atomically apply to NVS & live subsystems */
    bool was_hap = cur->haptics_enabled;
    storage_apply_design(d->order, d->order_count, d->enabled_mask, d->customs,
                         d->volume, d->brightness, d->accent_idx,
                         d->muted, d->sleep_mode,
                         d->haptics_enabled, d->haptics_intensity);

    const bog_config_t *applied = storage_get();
    display_request_brightness(applied->brightness);
    audio_set_volume(applied->volume);
    audio_set_muted(applied->muted);
    haptics_set_intensity(applied->haptics_intensity);
    haptics_set_enabled(applied->haptics_enabled, (!was_hap && applied->haptics_enabled));

    fidget_custom_sync_descs();
    nav_request_reload();
    audio_play_sfx(SFX_SUCCESS, 1.08f, 0.72f);

    if (out_custom_count) *out_custom_count = storage_custom_count();
    if (out_enabled_count) {
        int en = 0;
        for (int i = 0; i < applied->fidget_order_count && i < BOG_MAX_FIDGETS; i++) {
            uint8_t id = applied->fidget_order[i];
            if (id < BOG_MAX_FIDGETS && (applied->fidget_enabled_mask & (1ULL << id))) en++;
        }
        *out_enabled_count = en;
    }

    free(d);
    return true;

fail:
    if (err_msg && err_sz > 0) {
        strlcpy(err_msg, p.err[0] ? p.err : "Invalid design file", err_sz);
    }
    free(d);
    return false;
}
