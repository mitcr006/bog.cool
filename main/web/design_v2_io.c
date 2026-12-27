/*
 * On-device defence-in-depth validator & compiler for bog_design_version 2.
 *
 * Zero external JSON library dependencies: uses a bounded PSRAM-arena RFC 8259
 * recursive-descent JSON parser (max depth 12, max 2048 nodes, strict integer /
 * finite-number / UTF-8 string checks, zero heap fragmentation).
 *
 * Mirrors every schema, budget, security, and fidget-ethos check of
 * v2/describe_a_fidget/tools/validate_design.py so malformed or hostile
 * payloads are rejected cleanly before touching NVS or live state.
 */

#include "web/design_v2_io.h"
#include "web/design_io.h"
#include "fidgets/fidget_v2.h"
#include "fidgets/fidget_custom.h"
#include "fidgets/fidget_catalogue.h"
#include "core/storage.h"
#include "core/haptics.h"
#include "core/power.h"
#include "core/display_hw.h"
#include "core/nav.h"
#include "audio/audio_engine.h"
#include "face/face_engine.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define V2_MAX_JSON_DEPTH  12
#define V2_MAX_JSON_NODES  2048
#define V2_MAX_STR_ARENA   32768
#define V2_MAX_SLUG_LEN    24

static const char *TAG = "bog_v2_io";

typedef struct {
    char err[160];
} v2_ctx_t;

static bool v2_fail(v2_ctx_t *c, const char *fmt, ...)
{
    if (c->err[0] == '\0') {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(c->err, sizeof(c->err), fmt, ap);
        va_end(ap);
    }
    return false;
}

/* ---------- Bounded Zero-Dependency PSRAM-Arena JSON DOM Parser ---------- */

typedef enum {
    JT_NULL = 0,
    JT_BOOL,
    JT_INT,
    JT_NUM,
    JT_STR,
    JT_ARR,
    JT_OBJ
} jtype_t;

typedef struct jnode_s {
    jtype_t         type;
    const char     *key;        /* non-NULL for object children */
    struct jnode_s *next;       /* sibling in array/object */
    struct jnode_s *child;      /* first child for array/object */
    int             count;      /* child count for array/object */
    bool            bval;
    int             ival;
    double          dval;
    const char     *sval;
} jnode_t;

typedef struct {
    const char *s;
    size_t      len;
    size_t      pos;
    int         depth;
    int         node_used;
    size_t      str_used;
    jnode_t     nodes[V2_MAX_JSON_NODES];
    char        strings[V2_MAX_STR_ARENA];
} jdom_t;

static jnode_t *jd_alloc_node(jdom_t *d, jtype_t t, v2_ctx_t *c)
{
    if (d->node_used >= V2_MAX_JSON_NODES) {
        v2_fail(c, "JSON node count exceeds maximum (%d)", V2_MAX_JSON_NODES);
        return NULL;
    }
    jnode_t *n = &d->nodes[d->node_used++];
    memset(n, 0, sizeof(*n));
    n->type = t;
    return n;
}

static void jd_ws(jdom_t *d)
{
    while (d->pos < d->len) {
        char ch = d->s[d->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') d->pos++;
        else break;
    }
}

static int jd_peek(jdom_t *d)
{
    jd_ws(d);
    return (d->pos < d->len) ? (unsigned char)d->s[d->pos] : -1;
}

static const char *jd_parse_str(jdom_t *d, v2_ctx_t *c)
{
    jd_ws(d);
    if (d->pos >= d->len || d->s[d->pos] != '"') {
        v2_fail(c, "Expected JSON string");
        return NULL;
    }
    d->pos++;
    size_t start = d->str_used;
    while (d->pos < d->len) {
        unsigned char ch = (unsigned char)d->s[d->pos++];
        if (ch == '"') {
            if (d->str_used >= V2_MAX_STR_ARENA) {
                v2_fail(c, "JSON string arena exceeded");
                return NULL;
            }
            d->strings[d->str_used++] = '\0';
            return &d->strings[start];
        }
        if (ch < 0x20) {
            v2_fail(c, "Unescaped control character in JSON string");
            return NULL;
        }
        char out_ch = (char)ch;
        if (ch == '\\') {
            if (d->pos >= d->len) { v2_fail(c, "Truncated string escape"); return NULL; }
            char esc = d->s[d->pos++];
            switch (esc) {
            case '"': case '\\': case '/': out_ch = esc; break;
            case 'b': case 'f': case 'n': case 'r': case 't': out_ch = ' '; break;
            case 'u': {
                if (d->pos + 4 > d->len) { v2_fail(c, "Truncated unicode escape"); return NULL; }
                unsigned val = 0;
                for (int k = 0; k < 4; k++) {
                    char h = d->s[d->pos++];
                    if (!isxdigit((unsigned char)h)) { v2_fail(c, "Invalid unicode escape"); return NULL; }
                    val <<= 4;
                    if (h >= '0' && h <= '9') val |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') val |= (unsigned)(10 + h - 'a');
                    else val |= (unsigned)(10 + h - 'A');
                }
                out_ch = (val >= 0x20 && val < 0x7F) ? (char)val : ' ';
                break;
            }
            default:
                v2_fail(c, "Invalid escape sequence in string");
                return NULL;
            }
        }
        if (d->str_used + 2 >= V2_MAX_STR_ARENA) {
            v2_fail(c, "JSON string arena exceeded");
            return NULL;
        }
        d->strings[d->str_used++] = out_ch;
    }
    v2_fail(c, "Unterminated JSON string");
    return NULL;
}

static jnode_t *jd_parse_val(jdom_t *d, v2_ctx_t *c);

static jnode_t *jd_parse_num(jdom_t *d, v2_ctx_t *c)
{
    jd_ws(d);
    size_t start = d->pos;
    bool is_float = false;
    if (d->pos < d->len && d->s[d->pos] == '-') d->pos++;
    if (d->pos >= d->len || !isdigit((unsigned char)d->s[d->pos])) {
        v2_fail(c, "Invalid JSON number");
        return NULL;
    }
    if (d->s[d->pos] == '0') {
        d->pos++;
        if (d->pos < d->len && isdigit((unsigned char)d->s[d->pos])) {
            v2_fail(c, "Invalid leading zero in JSON number");
            return NULL;
        }
    } else {
        while (d->pos < d->len && isdigit((unsigned char)d->s[d->pos])) d->pos++;
    }
    if (d->pos < d->len && d->s[d->pos] == '.') {
        is_float = true;
        d->pos++;
        if (d->pos >= d->len || !isdigit((unsigned char)d->s[d->pos])) {
            v2_fail(c, "Invalid decimal JSON number");
            return NULL;
        }
        while (d->pos < d->len && isdigit((unsigned char)d->s[d->pos])) d->pos++;
    }
    if (d->pos < d->len && (d->s[d->pos] == 'e' || d->s[d->pos] == 'E')) {
        is_float = true;
        d->pos++;
        if (d->pos < d->len && (d->s[d->pos] == '+' || d->s[d->pos] == '-')) d->pos++;
        if (d->pos >= d->len || !isdigit((unsigned char)d->s[d->pos])) {
            v2_fail(c, "Invalid exponent in JSON number");
            return NULL;
        }
        while (d->pos < d->len && isdigit((unsigned char)d->s[d->pos])) d->pos++;
    }
    size_t nlen = d->pos - start;
    if (nlen == 0 || nlen > 48) { v2_fail(c, "JSON number token too long"); return NULL; }
    char tmp[52];
    memcpy(tmp, d->s + start, nlen);
    tmp[nlen] = '\0';

    char *end = NULL;
    double dv = strtod(tmp, &end);
    if (!end || *end != '\0' || !isfinite(dv)) {
        v2_fail(c, "Malformed or non-finite JSON number");
        return NULL;
    }

    jnode_t *n = jd_alloc_node(d, is_float ? JT_NUM : JT_INT, c);
    if (!n) return NULL;
    n->dval = dv;
    if (!is_float) {
        if (dv < -2147483648.0 || dv > 2147483647.0) {
            v2_fail(c, "JSON integer out of 32-bit range");
            return NULL;
        }
        n->ival = (int)strtol(tmp, NULL, 10);
    }
    return n;
}

static jnode_t *jd_parse_val(jdom_t *d, v2_ctx_t *c)
{
    int ch = jd_peek(d);
    if (ch < 0) { v2_fail(c, "Unexpected end of JSON"); return NULL; }
    if (ch == '"') {
        const char *sv = jd_parse_str(d, c);
        if (!sv) return NULL;
        jnode_t *n = jd_alloc_node(d, JT_STR, c);
        if (n) n->sval = sv;
        return n;
    }
    if (ch == '-' || isdigit(ch)) {
        return jd_parse_num(d, c);
    }
    if (ch == 't' && d->pos + 4 <= d->len && memcmp(d->s + d->pos, "true", 4) == 0) {
        d->pos += 4;
        jnode_t *n = jd_alloc_node(d, JT_BOOL, c);
        if (n) n->bval = true;
        return n;
    }
    if (ch == 'f' && d->pos + 5 <= d->len && memcmp(d->s + d->pos, "false", 5) == 0) {
        d->pos += 5;
        jnode_t *n = jd_alloc_node(d, JT_BOOL, c);
        if (n) n->bval = false;
        return n;
    }
    if (ch == 'n' && d->pos + 4 <= d->len && memcmp(d->s + d->pos, "null", 4) == 0) {
        d->pos += 4;
        return jd_alloc_node(d, JT_NULL, c);
    }
    if (ch == '[') {
        if (++d->depth > V2_MAX_JSON_DEPTH) {
            v2_fail(c, "JSON nesting depth exceeds maximum (%d)", V2_MAX_JSON_DEPTH);
            return NULL;
        }
        d->pos++;
        jnode_t *arr = jd_alloc_node(d, JT_ARR, c);
        if (!arr) return NULL;
        if (jd_peek(d) == ']') { d->pos++; d->depth--; return arr; }
        jnode_t *tail = NULL;
        while (1) {
            jnode_t *item = jd_parse_val(d, c);
            if (!item) return NULL;
            if (!arr->child) arr->child = item;
            else tail->next = item;
            tail = item;
            arr->count++;
            int nc = jd_peek(d);
            if (nc == ',') { d->pos++; continue; }
            if (nc == ']') { d->pos++; d->depth--; return arr; }
            v2_fail(c, "Malformed JSON array");
            return NULL;
        }
    }
    if (ch == '{') {
        if (++d->depth > V2_MAX_JSON_DEPTH) {
            v2_fail(c, "JSON nesting depth exceeds maximum (%d)", V2_MAX_JSON_DEPTH);
            return NULL;
        }
        d->pos++;
        jnode_t *obj = jd_alloc_node(d, JT_OBJ, c);
        if (!obj) return NULL;
        if (jd_peek(d) == '}') { d->pos++; d->depth--; return obj; }
        jnode_t *tail = NULL;
        while (1) {
            const char *key = jd_parse_str(d, c);
            if (!key) return NULL;
            if (jd_peek(d) != ':') { v2_fail(c, "Expected ':' after JSON key"); return NULL; }
            d->pos++;
            jnode_t *val = jd_parse_val(d, c);
            if (!val) return NULL;
            val->key = key;
            if (!obj->child) obj->child = val;
            else tail->next = val;
            tail = val;
            obj->count++;
            int nc = jd_peek(d);
            if (nc == ',') { d->pos++; continue; }
            if (nc == '}') { d->pos++; d->depth--; return obj; }
            v2_fail(c, "Malformed JSON object");
            return NULL;
        }
    }
    v2_fail(c, "Unexpected token in JSON");
    return NULL;
}

static const jnode_t *jobj_get(const jnode_t *obj, const char *key)
{
    if (!obj || obj->type != JT_OBJ) return NULL;
    for (const jnode_t *ch = obj->child; ch; ch = ch->next) {
        if (ch->key && strcmp(ch->key, key) == 0) return ch;
    }
    return NULL;
}

static const jnode_t *jarr_at(const jnode_t *arr, int idx)
{
    if (!arr || arr->type != JT_ARR || idx < 0) return NULL;
    int i = 0;
    for (const jnode_t *ch = arr->child; ch; ch = ch->next, i++) {
        if (i == idx) return ch;
    }
    return NULL;
}

/* ---------- Security, Anti-Scripting & Ethos Denylists ---------- */

static bool str_in_list_ci(const char *s, const char *const *list)
{
    for (int i = 0; list[i] != NULL; i++) {
        if (strcasecmp(s, list[i]) == 0) return true;
    }
    return false;
}

static bool has_substr_ci(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0) return false;
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

static bool check_forbidden_key(const char *k, v2_ctx_t *c)
{
    static const char *const k_id[] = {
        "wifi", "wifi_ssid", "wifi_pass", "ssid", "password", "passphrase", "psk",
        "bssid", "mac", "mac_address", "ip", "ip_address", "hostname", "network",
        "bog_id", "bogpass", "bogpass_nick", "bogpass_enabled", "nick", "nickname",
        "pin", "auth_pin", "token", "access_token", "secret", "api_key", "auth",
        "credentials", "serial", "serial_number", "device_id", "owner", "email",
        "user_id", "username", "account", "phone", NULL
    };
    static const char *const k_script[] = {
        "script", "scripts", "code", "js", "lua", "python", "eval", "exec",
        "expr", "expression", "formula", "fn", "func", "function", "callback",
        "handler", "wasm", "bytecode", "shader", "glsl", "svg", "image", "img",
        "sprite", "spritesheet", "texture", "bitmap", "audio_file", "sound_file",
        "wav", "mp3", "ogg", "font", "asset", "assets", "url", "uri", "href",
        "src", "endpoint", "webhook", "fetch", "http", "https", NULL
    };
    static const char *const k_game[] = {
        "level", "levels", "stage_next", "unlock", "unlocks", "unlock_chain",
        "unlock_at", "unlock_flags", "streak", "streaks", "streak_days", "win",
        "win_state", "win_condition", "lose", "lose_state", "fail_state",
        "game_over", "score", "scores", "highscore", "high_score", "leaderboard",
        "lives", "health_fail", "xp", "experience", "quest", "quests", "mission",
        "missions", "reward", "rewards", "achievement", "achievements", "badge",
        "badges", "currency", "coins", "points", "goal", "objective", "tier", NULL
    };

    if (str_in_list_ci(k, k_id) || strncasecmp(k, "wifi_", 5) == 0 || strncasecmp(k, "bogpass", 7) == 0) {
        return v2_fail(c, "Forbidden identity/Wi-Fi key '%s'", k);
    }
    if (str_in_list_ci(k, k_script)) {
        return v2_fail(c, "Forbidden script/asset key '%s'", k);
    }
    if (str_in_list_ci(k, k_game)) {
        return v2_fail(c, "Forbidden game-mechanic key '%s' (fidget, not game)", k);
    }
    return true;
}

static bool scan_tree_safety(const jnode_t *node, v2_ctx_t *c)
{
    if (!node) return true;
    if (node->type == JT_STR && node->sval) {
        const char *s = node->sval;
        if (has_substr_ci(s, "http://") || has_substr_ci(s, "https://") ||
            has_substr_ci(s, "data:") || has_substr_ci(s, "javascript:") ||
            has_substr_ci(s, "<script") || has_substr_ci(s, "eval(") ||
            has_substr_ci(s, "function(") || strstr(s, "=>") || strstr(s, "${")) {
            return v2_fail(c, "Forbidden URL, script, or expression in string value");
        }
    } else if (node->type == JT_OBJ) {
        for (const jnode_t *ch = node->child; ch; ch = ch->next) {
            if (!ch->key) return v2_fail(c, "Missing key name in JSON object");
            for (const jnode_t *other = ch->next; other; other = other->next) {
                if (other->key && strcmp(ch->key, other->key) == 0) {
                    return v2_fail(c, "Duplicate JSON key '%s'", ch->key);
                }
            }
            if (!scan_tree_safety(ch, c)) return false;
        }
    } else if (node->type == JT_ARR) {
        for (const jnode_t *ch = node->child; ch; ch = ch->next) {
            if (!scan_tree_safety(ch, c)) return false;
        }
    }
    return true;
}

static bool check_allowed_keys(const jnode_t *obj, const char *const *allowed, const char *where, v2_ctx_t *c)
{
    for (const jnode_t *ch = obj->child; ch; ch = ch->next) {
        bool ok = false;
        for (int i = 0; allowed[i] != NULL; i++) {
            if (strcmp(ch->key, allowed[i]) == 0) { ok = true; break; }
        }
        if (!ok) {
            if (!check_forbidden_key(ch->key, c)) return false;
            return v2_fail(c, "Unknown key '%s' in %s", ch->key, where);
        }
    }
    return true;
}

/* ---------- Strict Typed Field Readers ---------- */

static bool req_int(const jnode_t *obj, const char *k, int lo, int hi, bool required, int def, int *out, const char *where, v2_ctx_t *c)
{
    const jnode_t *it = jobj_get(obj, k);
    if (!it) {
        if (required) return v2_fail(c, "Missing required integer '%s' in %s", k, where);
        *out = def;
        return true;
    }
    if (it->type != JT_INT) return v2_fail(c, "'%s' in %s must be an integer", k, where);
    if (it->ival < lo || it->ival > hi) return v2_fail(c, "'%s'=%d in %s out of range [%d,%d]", k, it->ival, where, lo, hi);
    *out = it->ival;
    return true;
}

static bool req_num(const jnode_t *obj, const char *k, float lo, float hi, bool required, float def, float *out, const char *where, v2_ctx_t *c)
{
    const jnode_t *it = jobj_get(obj, k);
    if (!it) {
        if (required) return v2_fail(c, "Missing required number '%s' in %s", k, where);
        *out = def;
        return true;
    }
    if ((it->type != JT_INT && it->type != JT_NUM) || !isfinite(it->dval)) {
        return v2_fail(c, "'%s' in %s must be a finite number", k, where);
    }
    float v = (float)it->dval;
    if (v < lo - 1e-5f || v > hi + 1e-5f) {
        return v2_fail(c, "'%s'=%.3f in %s out of range [%.2f,%.2f]", k, v, where, lo, hi);
    }
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    *out = v;
    return true;
}

static bool req_bool(const jnode_t *obj, const char *k, bool required, bool def, bool *out, const char *where, v2_ctx_t *c)
{
    const jnode_t *it = jobj_get(obj, k);
    if (!it) {
        if (required) return v2_fail(c, "Missing required boolean '%s' in %s", k, where);
        *out = def;
        return true;
    }
    if (it->type != JT_BOOL) return v2_fail(c, "'%s' in %s must be boolean", k, where);
    *out = it->bval;
    return true;
}

static bool parse_hex_str(const char *s, uint32_t *out)
{
    if (!s || s[0] != '#' || strlen(s) != 7) return false;
    for (int i = 1; i <= 6; i++) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    *out = (uint32_t)strtoul(s + 1, NULL, 16) & 0xFFFFFFU;
    return true;
}

static bool req_hex(const jnode_t *obj, const char *k, bool required, uint32_t def, uint32_t *out, bool *present, const char *where, v2_ctx_t *c)
{
    const jnode_t *it = jobj_get(obj, k);
    if (!it) {
        if (present) *present = false;
        if (required) return v2_fail(c, "Missing required color '%s' in %s", k, where);
        *out = def;
        return true;
    }
    if (it->type != JT_STR || !parse_hex_str(it->sval, out)) {
        return v2_fail(c, "Invalid #RRGGBB color '%s' in %s", k, where);
    }
    if (present) *present = true;
    return true;
}

static bool is_valid_slug(const char *s)
{
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 1 || n > V2_MAX_SLUG_LEN) return false;
    if (s[0] < 'a' || s[0] > 'z') return false;
    for (size_t i = 1; i < n; i++) {
        char ch = s[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) return false;
    }
    return true;
}

static bool is_safe_name(const char *s)
{
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 1 || n > BOG_V2_NAME_MAX - 1) return false;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == ' ' || ch == '_' ||
                  ch == '\'' || ch == '.' || ch == ',' || ch == '!' ||
                  ch == '?' || ch == '(' || ch == ')' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

static bool is_safe_prompt(const char *s)
{
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 1 || n > BOG_V2_PROMPT_MAX - 1) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch > 0x7E) return false;
    }
    return true;
}

static int lookup_enum(const char *s, const char *const *table, int count)
{
    if (!s) return -1;
    for (int i = 0; i < count; i++) {
        if (strcmp(s, table[i]) == 0) return i;
    }
    return -1;
}

static bool req_enum(const jnode_t *obj, const char *k, const char *const *table, int count,
                     bool required, int def, uint8_t *out, const char *where, v2_ctx_t *c)
{
    const jnode_t *it = jobj_get(obj, k);
    if (!it) {
        if (required) return v2_fail(c, "Missing required enum '%s' in %s", k, where);
        *out = (uint8_t)def;
        return true;
    }
    if (it->type != JT_STR) return v2_fail(c, "'%s' in %s must be a string enum", k, where);
    int idx = lookup_enum(it->sval, table, count);
    if (idx < 0) return v2_fail(c, "Invalid enum '%s'='%s' in %s", k, it->sval, where);
    *out = (uint8_t)idx;
    return true;
}

static bool parse_face_glyph_field(const jnode_t *obj, const char *k, uint8_t *out_zzz, const char *where, v2_ctx_t *c)
{
    const jnode_t *it = jobj_get(obj, k);
    if (!it) { *out_zzz = 0; return true; }
    if (it->type != JT_STR) return v2_fail(c, "'%s' in %s must be string", k, where);
    if (strcmp(it->sval, "none") == 0) { *out_zzz = 0; return true; }
    if (strcmp(it->sval, "zzz") == 0)  { *out_zzz = 1; return true; }
    if (strcmp(it->sval, "low_battery") == 0 || strcmp(it->sval, "met_bog") == 0) {
        return v2_fail(c, "Face glyph '%s' is reserved for firmware system state", it->sval);
    }
    return v2_fail(c, "Invalid face glyph '%s' in %s (use 'none' or 'zzz')", it->sval, where);
}

/* ---------- Enum Name Tables ---------- */

static const char *const k_bg_types[V2_BG_COUNT] = { "solid", "radial_gradient", "vignette" };
static const char *const k_rim_behaviors[V2_RIM_COUNT] = { "bounce", "wrap", "absorb", "pockets" };
static const char *const k_grav_modes[V2_GRAV_COUNT] = { "none", "down", "tilt", "radial_in", "radial_out" };
static const char *const k_shapes[V2_SHAPE_COUNT] = {
    "circle", "ring", "ellipse", "rounded_rect", "square", "diamond",
    "triangle", "star", "heart", "capsule", "arc", "teardrop"
};
static const char *const k_part_shapes[] = { "circle", "ring", "diamond", "star", "square", "heart" };
static const uint8_t k_part_shape_map[] = {
    V2_SHAPE_CIRCLE, V2_SHAPE_RING, V2_SHAPE_DIAMOND, V2_SHAPE_STAR, V2_SHAPE_SQUARE, V2_SHAPE_HEART
};
static const char *const k_styles[V2_STYLE_COUNT] = { "solid", "outline", "glossy", "bubble", "glow" };
static const char *const k_motions[V2_MOTION_COUNT] = { "static", "dynamic", "spring_anchor", "orbit", "pendulum", "bob" };
static const char *const k_bind_props[V2_BIND_COUNT] = { "scale", "alpha", "glow", "wobble", "color_mix", "y_offset_px" };
static const char *const k_curves[V2_CURVE_COUNT] = { "linear", "ease_in", "ease_out", "smoothstep" };
static const char *const k_mdisps[V2_MDISP_COUNT] = { "none", "rim_arc", "soft_glow" };
static const char *const k_cdisps[V2_CDISP_COUNT] = { "none", "subtle_dots", "corner_tally" };
static const char *const k_face_modes[V2_FACE_MODE_COUNT] = { "none", "peek_top", "overlay_top", "overlay_center", "overlay_bottom" };
static const char *const k_face_looks[V2_LOOK_COUNT] = { "none", "touch", "tilt", "primary_actor" };
static const char *const k_gestures[V2_GEST_COUNT] = { "tap", "drag", "flick", "hold", "shake", "tilt", "release" };
static const char *const k_events[V2_EV_COUNT] = { "actor_collide", "rim_collide", "pocket_enter", "meter_gte", "meter_lte" };
static const char *const k_actions[V2_ACT_COUNT] = {
    "spawn_particles", "meter_delta", "meter_set", "increment_counter",
    "actor_impulse", "actor_respawn", "play_sound", "play_haptic", "face_react"
};
static const char *const k_spawn_at[V2_SPAWN_COUNT] = { "touch", "actor", "center", "collision" };
static const char *const k_impulses[V2_IMP_COUNT] = {
    "radial_out", "radial_in", "flick_vel", "scatter", "nudge_up", "wobble", "grab_drag"
};
static const char *const k_idle_motions[V2_IDLE_COUNT] = { "none", "gentle_breathe", "slow_drift", "flicker", "settle" };

/* ---------- Symbol Table for Cross-Reference Resolution ---------- */

typedef struct {
    char actor_ids[BOG_V2_MAX_ACTORS][V2_MAX_SLUG_LEN + 1];
    char emitter_ids[BOG_V2_MAX_EMITTERS][V2_MAX_SLUG_LEN + 1];
    char meter_ids[BOG_V2_MAX_METERS][V2_MAX_SLUG_LEN + 1];
    char counter_ids[BOG_V2_MAX_COUNTERS][V2_MAX_SLUG_LEN + 1];
} v2_symtab_t;

static int find_sym(const char (*tab)[V2_MAX_SLUG_LEN + 1], int n, const char *id)
{
    if (!id) return -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(tab[i], id) == 0) return i;
    }
    return -1;
}

/* ---------- Action Compiler ---------- */

static bool compile_action(const jnode_t *act, bog_fidget_v2_spec_t *sp, const v2_symtab_t *sym,
                           bool is_gesture, uint8_t ctx_type, bool *out_sensory, v2_ctx_t *c)
{
    if (!act || act->type != JT_OBJ) return v2_fail(c, "Action must be an object");
    if (sp->action_count >= BOG_V2_MAX_TOTAL_ACTIONS) {
        return v2_fail(c, "Total compiled actions exceeds budget (%d)", BOG_V2_MAX_TOTAL_ACTIONS);
    }

    uint8_t kind = 0;
    if (!req_enum(act, "kind", k_actions, V2_ACT_COUNT, true, 0, &kind, "action", c)) return false;

    v2_action_spec_t *a = &sp->actions[sp->action_count];
    memset(a, 0, sizeof(*a));
    a->kind = kind;
    a->i8_c = -1;

    switch (kind) {
    case V2_ACT_SPAWN_PARTICLES: {
        static const char *const allowed[] = { "kind", "emitter_id", "count", "at", "actor_id", NULL };
        if (!check_allowed_keys(act, allowed, "spawn_particles", c)) return false;
        const jnode_t *ej = jobj_get(act, "emitter_id");
        if (!ej || ej->type != JT_STR || !is_valid_slug(ej->sval)) return v2_fail(c, "Invalid emitter_id");
        int eidx = find_sym(sym->emitter_ids, sp->emitter_count, ej->sval);
        if (eidx < 0) return v2_fail(c, "Unknown emitter_id '%s'", ej->sval);
        a->u8_a = (uint8_t)eidx;

        int cnt = 1;
        if (!req_int(act, "count", 1, 24, true, 1, &cnt, "spawn_particles", c)) return false;
        a->f_a = (float)cnt;

        if (!req_enum(act, "at", k_spawn_at, V2_SPAWN_COUNT, false, V2_SPAWN_TOUCH, &a->u8_b, "spawn_particles", c)) return false;
        if (a->u8_b == V2_SPAWN_COLLISION && (is_gesture || (ctx_type != V2_EV_ACTOR_COLLIDE && ctx_type != V2_EV_RIM_COLLIDE))) {
            return v2_fail(c, "at='collision' only valid in collision events");
        }
        const jnode_t *aj = jobj_get(act, "actor_id");
        if (aj) {
            if (aj->type != JT_STR || !is_valid_slug(aj->sval)) return v2_fail(c, "Invalid spawn_particles.actor_id");
            int aidx = find_sym(sym->actor_ids, sp->actor_count, aj->sval);
            if (aidx < 0) return v2_fail(c, "Unknown spawn_particles.actor_id '%s'", aj->sval);
            a->i8_c = (int8_t)aidx;
        }
        *out_sensory = true;
        break;
    }
    case V2_ACT_METER_DELTA: {
        static const char *const allowed[] = { "kind", "meter_id", "delta", "continuous", NULL };
        if (!check_allowed_keys(act, allowed, "meter_delta", c)) return false;
        const jnode_t *mj = jobj_get(act, "meter_id");
        if (!mj || mj->type != JT_STR) return v2_fail(c, "Missing meter_delta.meter_id");
        int midx = find_sym(sym->meter_ids, sp->meter_count, mj->sval);
        if (midx < 0) return v2_fail(c, "Unknown meter_id '%s'", mj->sval);
        a->u8_a = (uint8_t)midx;
        if (!req_num(act, "delta", -1.0f, 1.0f, true, 0.0f, &a->f_a, "meter_delta", c)) return false;
        bool cont = false;
        if (!req_bool(act, "continuous", false, false, &cont, "meter_delta", c)) return false;
        if (cont) {
            if (!is_gesture || (ctx_type != V2_GEST_HOLD && ctx_type != V2_GEST_DRAG && ctx_type != V2_GEST_TILT)) {
                return v2_fail(c, "meter_delta continuous=true only allowed on hold/drag/tilt");
            }
            a->u8_b |= V2_ACT_FLAG_CONTINUOUS;
        }
        break;
    }
    case V2_ACT_METER_SET: {
        static const char *const allowed[] = { "kind", "meter_id", "value", NULL };
        if (!check_allowed_keys(act, allowed, "meter_set", c)) return false;
        const jnode_t *mj = jobj_get(act, "meter_id");
        if (!mj || mj->type != JT_STR) return v2_fail(c, "Missing meter_set.meter_id");
        int midx = find_sym(sym->meter_ids, sp->meter_count, mj->sval);
        if (midx < 0) return v2_fail(c, "Unknown meter_id '%s'", mj->sval);
        a->u8_a = (uint8_t)midx;
        if (!req_num(act, "value", 0.0f, 1.0f, true, 0.0f, &a->f_a, "meter_set", c)) return false;
        break;
    }
    case V2_ACT_INC_COUNTER: {
        static const char *const allowed[] = { "kind", "counter_id", "by", NULL };
        if (!check_allowed_keys(act, allowed, "increment_counter", c)) return false;
        const jnode_t *cj = jobj_get(act, "counter_id");
        if (!cj || cj->type != JT_STR) return v2_fail(c, "Missing increment_counter.counter_id");
        int cidx = find_sym(sym->counter_ids, sp->counter_count, cj->sval);
        if (cidx < 0) return v2_fail(c, "Unknown counter_id '%s'", cj->sval);
        a->u8_a = (uint8_t)cidx;
        int by = 1;
        if (!req_int(act, "by", 1, 5, false, 1, &by, "increment_counter", c)) return false;
        a->u8_b = (uint8_t)by;
        break;
    }
    case V2_ACT_ACTOR_IMPULSE: {
        static const char *const allowed[] = { "kind", "target", "mode", "strength", NULL };
        if (!check_allowed_keys(act, allowed, "actor_impulse", c)) return false;
        const jnode_t *tj = jobj_get(act, "target");
        if (!tj || tj->type != JT_STR) return v2_fail(c, "Missing actor_impulse.target");
        if (strcmp(tj->sval, "touched") == 0) {
            a->u8_a = V2_ATGT_TOUCHED;
        } else if (strcmp(tj->sval, "all_dynamic") == 0) {
            a->u8_a = V2_ATGT_ALL_DYNAMIC;
        } else if (strncmp(tj->sval, "actor:", 6) == 0) {
            int aidx = find_sym(sym->actor_ids, sp->actor_count, tj->sval + 6);
            if (aidx < 0) return v2_fail(c, "Unknown actor target '%s'", tj->sval);
            a->u8_a = V2_ATGT_ACTOR_IDX;
            a->i8_c = (int8_t)aidx;
        } else {
            return v2_fail(c, "Invalid actor_impulse.target '%s'", tj->sval);
        }
        if (!req_enum(act, "mode", k_impulses, V2_IMP_COUNT, true, 0, &a->u8_b, "actor_impulse", c)) return false;
        if (!req_num(act, "strength", 0.0f, 1.0f, true, 0.5f, &a->f_a, "actor_impulse", c)) return false;
        break;
    }
    case V2_ACT_ACTOR_RESPAWN: {
        static const char *const allowed[] = { "kind", "target", "delay_s", NULL };
        if (!check_allowed_keys(act, allowed, "actor_respawn", c)) return false;
        const jnode_t *tj = jobj_get(act, "target");
        if (!tj || tj->type != JT_STR) return v2_fail(c, "Missing actor_respawn.target");
        if (strcmp(tj->sval, "touched") == 0) {
            a->u8_a = V2_ATGT_TOUCHED;
        } else if (strcmp(tj->sval, "all_dynamic") == 0) {
            a->u8_a = V2_ATGT_ALL_DYNAMIC;
        } else if (strncmp(tj->sval, "actor:", 6) == 0) {
            int aidx = find_sym(sym->actor_ids, sp->actor_count, tj->sval + 6);
            if (aidx < 0) return v2_fail(c, "Unknown actor target '%s'", tj->sval);
            a->u8_a = V2_ATGT_ACTOR_IDX;
            a->i8_c = (int8_t)aidx;
        } else {
            return v2_fail(c, "Invalid actor_respawn.target '%s'", tj->sval);
        }
        if (!req_num(act, "delay_s", 0.0f, 2.0f, true, 0.5f, &a->f_a, "actor_respawn", c)) return false;
        break;
    }
    case V2_ACT_PLAY_SOUND: {
        static const char *const allowed[] = { "kind", "sound", "pitch", "pitch_jitter", "volume", "scale_by_impact", "pitch_by_meter", NULL };
        if (!check_allowed_keys(act, allowed, "play_sound", c)) return false;
        const jnode_t *sj = jobj_get(act, "sound");
        if (!sj || sj->type != JT_STR) return v2_fail(c, "Missing play_sound.sound");
        sfx_id_t sid = SFX_CLICK;
        bool silent = false;
        if (!audio_sfx_from_name(sj->sval, &sid, &silent)) {
            return v2_fail(c, "Unknown built-in sound '%s'", sj->sval);
        }
        a->u8_a = (uint8_t)sid;
        if (silent) a->u8_b |= V2_ACT_FLAG_SOUND_SILENT;
        if (!req_num(act, "pitch", 0.5f, 2.0f, false, 1.0f, &a->f_a, "play_sound", c)) return false;
        if (!req_num(act, "pitch_jitter", 0.0f, 0.4f, false, 0.0f, &a->f_b, "play_sound", c)) return false;
        if (!req_num(act, "volume", 0.0f, 1.0f, false, 0.7f, &a->f_c, "play_sound", c)) return false;
        bool sbi = false;
        if (!req_bool(act, "scale_by_impact", false, false, &sbi, "play_sound", c)) return false;
        if (sbi) {
            bool ok_ctx = (!is_gesture && (ctx_type == V2_EV_ACTOR_COLLIDE || ctx_type == V2_EV_RIM_COLLIDE)) ||
                          (is_gesture && ctx_type == V2_GEST_FLICK);
            if (!ok_ctx) return v2_fail(c, "play_sound.scale_by_impact only valid on collisions or flick");
            a->u8_b |= V2_ACT_FLAG_SCALE_BY_IMPACT;
        }
        const jnode_t *pbm = jobj_get(act, "pitch_by_meter");
        if (pbm) {
            if (pbm->type != JT_STR) return v2_fail(c, "pitch_by_meter must be a meter slug");
            int midx = find_sym(sym->meter_ids, sp->meter_count, pbm->sval);
            if (midx < 0) return v2_fail(c, "Unknown pitch_by_meter '%s'", pbm->sval);
            a->i8_c = (int8_t)midx;
        }
        if (!silent) *out_sensory = true;
        break;
    }
    case V2_ACT_PLAY_HAPTIC: {
        static const char *const allowed[] = { "kind", "effect", "scale", "scale_by_impact", NULL };
        if (!check_allowed_keys(act, allowed, "play_haptic", c)) return false;
        const jnode_t *hj = jobj_get(act, "effect");
        if (!hj || hj->type != JT_STR) return v2_fail(c, "Missing play_haptic.effect");
        HapticEffect he = HAPTIC_NONE;
        bool matched = false;
        for (int e = 0; e < HAPTIC_COUNT; e++) {
            if (strcmp(hj->sval, haptics_effect_name((HapticEffect)e)) == 0) {
                he = (HapticEffect)e;
                matched = true;
                break;
            }
        }
        if (!matched) return v2_fail(c, "Unknown haptic effect '%s'", hj->sval);
        a->u8_a = (uint8_t)he;
        if (!req_num(act, "scale", 0.15f, 1.0f, false, 1.0f, &a->f_a, "play_haptic", c)) return false;
        bool sbi = false;
        if (!req_bool(act, "scale_by_impact", false, false, &sbi, "play_haptic", c)) return false;
        if (sbi) {
            bool ok_ctx = (!is_gesture && (ctx_type == V2_EV_ACTOR_COLLIDE || ctx_type == V2_EV_RIM_COLLIDE)) ||
                          (is_gesture && ctx_type == V2_GEST_FLICK);
            if (!ok_ctx) return v2_fail(c, "play_haptic.scale_by_impact only valid on collisions or flick");
            a->u8_b |= V2_ACT_FLAG_SCALE_BY_IMPACT;
        }
        if (he != HAPTIC_NONE) *out_sensory = true;
        break;
    }
    case V2_ACT_FACE_REACT: {
        static const char *const allowed[] = { "kind", "expr", "hold_s", "glyph", "squash", "sparkles", NULL };
        if (!check_allowed_keys(act, allowed, "face_react", c)) return false;
        if (sp->face_mode == V2_FACE_NONE) {
            return v2_fail(c, "face_react used while face.mode is 'none'");
        }
        const jnode_t *ej = jobj_get(act, "expr");
        face_expr_t expr = FACE_NEUTRAL;
        if (!ej || ej->type != JT_STR || !face_expr_from_name(ej->sval, &expr)) {
            return v2_fail(c, "Invalid face_react.expr");
        }
        a->u8_a = (uint8_t)expr;
        if (!req_num(act, "hold_s", 0.3f, 8.0f, true, 1.5f, &a->f_a, "face_react", c)) return false;
        uint8_t zzz = 0;
        if (!parse_face_glyph_field(act, "glyph", &zzz, "face_react", c)) return false;
        if (zzz) a->u8_b |= V2_ACT_FLAG_GLYPH_ZZZ;
        if (!req_num(act, "squash", 0.0f, 1.0f, false, 0.0f, &a->f_b, "face_react", c)) return false;
        bool spk = false;
        if (!req_bool(act, "sparkles", false, false, &spk, "face_react", c)) return false;
        if (spk) a->u8_b |= V2_ACT_FLAG_SPARKLES;
        break;
    }
    default:
        return v2_fail(c, "Unsupported action kind");
    }

    sp->action_count++;
    return true;
}

/* ---------- Single FidgetV2 Compiler ---------- */

static bool compile_fidget_v2(const jnode_t *f, bog_fidget_v2_spec_t *out, int *out_slot, v2_ctx_t *c)
{
    if (!f || f->type != JT_OBJ) return v2_fail(c, "fidgets_v2 item must be an object");
    static const char *const f_allowed[] = {
        "slot", "name", "prompt", "accent_color", "stage", "physics",
        "actors", "particles", "quiet_state", "face", "gestures", "events", "idle", NULL
    };
    if (!check_allowed_keys(f, f_allowed, "fidgets_v2", c)) return false;

    memset(out, 0, sizeof(*out));
    v2_symtab_t sym;
    memset(&sym, 0, sizeof(sym));

    int slot = -1;
    if (!req_int(f, "slot", 0, BOG_V2_MAX_SLOTS - 1, true, 0, &slot, "fidgets_v2", c)) return false;
    *out_slot = slot;

    const jnode_t *nj = jobj_get(f, "name");
    if (!nj || nj->type != JT_STR || !is_safe_name(nj->sval)) {
        return v2_fail(c, "Invalid or missing fidgets_v2.name (1-24 safe ASCII chars)");
    }
    strlcpy(out->name, nj->sval, sizeof(out->name));

    const jnode_t *pj = jobj_get(f, "prompt");
    if (!pj || pj->type != JT_STR || !is_safe_prompt(pj->sval)) {
        return v2_fail(c, "Invalid or missing fidgets_v2.prompt (1-160 printable ASCII chars)");
    }
    strlcpy(out->prompt, pj->sval, sizeof(out->prompt));

    if (!req_hex(f, "accent_color", true, 0x35C74A, &out->accent_color, NULL, "fidgets_v2", c)) return false;

    /* 1. Stage */
    const jnode_t *stage = jobj_get(f, "stage");
    if (!stage || stage->type != JT_OBJ) return v2_fail(c, "Missing required 'stage' object");
    static const char *const st_allowed[] = { "background", "rim", NULL };
    if (!check_allowed_keys(stage, st_allowed, "stage", c)) return false;

    const jnode_t *bg = jobj_get(stage, "background");
    if (!bg || bg->type != JT_OBJ) return v2_fail(c, "Missing required 'stage.background'");
    static const char *const bg_allowed[] = { "type", "color", "color_edge", NULL };
    if (!check_allowed_keys(bg, bg_allowed, "stage.background", c)) return false;
    if (!req_enum(bg, "type", k_bg_types, V2_BG_COUNT, true, 0, &out->bg_type, "stage.background", c)) return false;
    if (!req_hex(bg, "color", true, 0x050914, &out->bg_color, NULL, "stage.background", c)) return false;
    if (!req_hex(bg, "color_edge", false, out->bg_color, &out->bg_edge_color, NULL, "stage.background", c)) return false;

    const jnode_t *rim = jobj_get(stage, "rim");
    if (!rim || rim->type != JT_OBJ) return v2_fail(c, "Missing required 'stage.rim'");
    static const char *const rim_allowed[] = {
        "behavior", "arena_radius_px", "restitution", "pocket_count", "pocket_radius_px", "ring_color", "ring_alpha", NULL
    };
    if (!check_allowed_keys(rim, rim_allowed, "stage.rim", c)) return false;
    if (!req_enum(rim, "behavior", k_rim_behaviors, V2_RIM_COUNT, true, 0, &out->rim_behavior, "stage.rim", c)) return false;
    int ar = 202, pc = 0, pr = 20, ra = 60;
    if (!req_int(rim, "arena_radius_px", 140, 210, false, 202, &ar, "stage.rim", c)) return false;
    if (!req_num(rim, "restitution", 0.0f, 1.0f, false, 0.75f, &out->rim_restitution, "stage.rim", c)) return false;
    if (!req_int(rim, "pocket_count", 0, 8, false, 0, &pc, "stage.rim", c)) return false;
    if (!req_int(rim, "pocket_radius_px", 12, 32, false, 20, &pr, "stage.rim", c)) return false;
    bool has_rc = false;
    if (!req_hex(rim, "ring_color", false, 0, &out->rim_ring_color, &has_rc, "stage.rim", c)) return false;
    if (!req_int(rim, "ring_alpha", 0, 255, false, 60, &ra, "stage.rim", c)) return false;
    if (out->rim_behavior == V2_RIM_POCKETS && pc < 1) {
        return v2_fail(c, "rim.behavior='pockets' requires pocket_count 1..8");
    }
    if (out->rim_behavior != V2_RIM_POCKETS && pc > 0) {
        return v2_fail(c, "rim.pocket_count > 0 only allowed when rim.behavior='pockets'");
    }
    out->arena_radius_px = (uint16_t)ar;
    out->pocket_count = (uint8_t)pc;
    out->pocket_radius_px = (uint8_t)pr;
    out->has_rim_ring_color = has_rc ? 1 : 0;
    out->rim_ring_alpha = (uint8_t)ra;

    /* 2. Physics */
    const jnode_t *phys = jobj_get(f, "physics");
    if (!phys || phys->type != JT_OBJ) return v2_fail(c, "Missing required 'physics'");
    static const char *const ph_allowed[] = {
        "gravity_mode", "gravity_strength", "tilt_strength", "damping",
        "max_speed_px_s", "actor_collisions", "actor_restitution",
        "spring_stiffness", "spring_damping", NULL
    };
    if (!check_allowed_keys(phys, ph_allowed, "physics", c)) return false;
    if (!req_enum(phys, "gravity_mode", k_grav_modes, V2_GRAV_COUNT, true, 0, &out->gravity_mode, "physics", c)) return false;
    if (!req_num(phys, "gravity_strength", 0.0f, 1.0f, false, 0.0f, &out->gravity_strength, "physics", c)) return false;
    if (!req_num(phys, "tilt_strength", 0.0f, 1.0f, false, 0.0f, &out->tilt_strength, "physics", c)) return false;
    if (!req_num(phys, "damping", 0.0f, 1.0f, true, 0.08f, &out->damping, "physics", c)) return false;
    if (!req_num(phys, "max_speed_px_s", 20.0f, 1200.0f, false, 600.0f, &out->max_speed_px_s, "physics", c)) return false;
    bool acoll = false;
    if (!req_bool(phys, "actor_collisions", false, false, &acoll, "physics", c)) return false;
    out->actor_collisions = acoll ? 1 : 0;
    if (!req_num(phys, "actor_restitution", 0.0f, 1.0f, false, 0.85f, &out->actor_restitution, "physics", c)) return false;
    if (!req_num(phys, "spring_stiffness", 0.0f, 1.0f, false, 0.5f, &out->spring_stiffness, "physics", c)) return false;
    if (!req_num(phys, "spring_damping", 0.0f, 1.0f, false, 0.4f, &out->spring_damping, "physics", c)) return false;

    /* 3. Quiet State */
    const jnode_t *qs = jobj_get(f, "quiet_state");
    if (qs) {
        if (qs->type != JT_OBJ) return v2_fail(c, "'quiet_state' must be an object");
        static const char *const qs_allowed[] = { "meters", "counters", NULL };
        if (!check_allowed_keys(qs, qs_allowed, "quiet_state", c)) return false;

        const jnode_t *ms = jobj_get(qs, "meters");
        if (ms) {
            if (ms->type != JT_ARR) return v2_fail(c, "quiet_state.meters must be an array");
            if (ms->count > BOG_V2_MAX_METERS) return v2_fail(c, "Too many meters (%d > %d)", ms->count, BOG_V2_MAX_METERS);
            static const char *const m_allowed[] = {
                "id", "initial", "min", "max", "decay_per_s", "recover_per_s", "rest_value", "display", "display_color", NULL
            };
            for (const jnode_t *m = ms->child; m; m = m->next) {
                if (m->type != JT_OBJ) return v2_fail(c, "Meter must be an object");
                if (!check_allowed_keys(m, m_allowed, "meter", c)) return false;
                const jnode_t *idj = jobj_get(m, "id");
                if (!idj || idj->type != JT_STR || !is_valid_slug(idj->sval)) return v2_fail(c, "Invalid meter.id");
                if (find_sym(sym.meter_ids, out->meter_count, idj->sval) >= 0) {
                    return v2_fail(c, "Duplicate meter id '%s'", idj->sval);
                }
                strlcpy(sym.meter_ids[out->meter_count], idj->sval, V2_MAX_SLUG_LEN + 1);
                v2_meter_spec_t *dst = &out->meters[out->meter_count];
                if (!req_num(m, "min", 0.0f, 1.0f, false, 0.0f, &dst->min_val, "meter", c)) return false;
                if (!req_num(m, "max", 0.0f, 1.0f, false, 1.0f, &dst->max_val, "meter", c)) return false;
                if (dst->min_val >= dst->max_val) return v2_fail(c, "meter.min must be < meter.max");
                if (!req_num(m, "initial", dst->min_val, dst->max_val, true, 0.0f, &dst->initial, "meter", c)) return false;
                if (!req_num(m, "decay_per_s", 0.0f, 1.0f, false, 0.0f, &dst->decay_per_s, "meter", c)) return false;
                if (!req_num(m, "recover_per_s", 0.0f, 1.0f, false, 0.0f, &dst->recover_per_s, "meter", c)) return false;
                if (!req_num(m, "rest_value", dst->min_val, dst->max_val, false, dst->min_val, &dst->rest_value, "meter", c)) return false;
                if (!req_enum(m, "display", k_mdisps, V2_MDISP_COUNT, false, V2_MDISP_NONE, &dst->display, "meter", c)) return false;
                bool has_c = false;
                if (!req_hex(m, "display_color", false, 0, &dst->display_color, &has_c, "meter", c)) return false;
                dst->has_color = has_c ? 1 : 0;
                out->meter_count++;
            }
        }

        const jnode_t *cs = jobj_get(qs, "counters");
        if (cs) {
            if (cs->type != JT_ARR) return v2_fail(c, "quiet_state.counters must be an array");
            if (cs->count > BOG_V2_MAX_COUNTERS) return v2_fail(c, "Too many counters (%d > %d)", cs->count, BOG_V2_MAX_COUNTERS);
            static const char *const c_allowed[] = { "id", "wrap_at", "display", "display_color", NULL };
            for (const jnode_t *co = cs->child; co; co = co->next) {
                if (co->type != JT_OBJ) return v2_fail(c, "Counter must be an object");
                if (!check_allowed_keys(co, c_allowed, "counter", c)) return false;
                const jnode_t *idj = jobj_get(co, "id");
                if (!idj || idj->type != JT_STR || !is_valid_slug(idj->sval)) return v2_fail(c, "Invalid counter.id");
                if (find_sym(sym.counter_ids, out->counter_count, idj->sval) >= 0 ||
                    find_sym(sym.meter_ids, out->meter_count, idj->sval) >= 0) {
                    return v2_fail(c, "Duplicate quiet_state id '%s'", idj->sval);
                }
                strlcpy(sym.counter_ids[out->counter_count], idj->sval, V2_MAX_SLUG_LEN + 1);
                v2_counter_spec_t *dst = &out->counters[out->counter_count];
                int wrap = 0;
                if (!req_int(co, "wrap_at", 0, 24, false, 0, &wrap, "counter", c)) return false;
                if (wrap >= 1 && wrap <= 3) return v2_fail(c, "counter.wrap_at must be 0 or 4..24");
                dst->wrap_at = (uint8_t)wrap;
                if (!req_enum(co, "display", k_cdisps, V2_CDISP_COUNT, false, V2_CDISP_NONE, &dst->display, "counter", c)) return false;
                bool has_c = false;
                if (!req_hex(co, "display_color", false, 0, &dst->display_color, &has_c, "counter", c)) return false;
                dst->has_color = has_c ? 1 : 0;
                out->counter_count++;
            }
        }

        if ((out->meter_count + out->counter_count) > BOG_V2_MAX_QUIET_TOTAL) {
            return v2_fail(c, "Total quiet_state entries exceeds %d", BOG_V2_MAX_QUIET_TOTAL);
        }
    }

    /* 4. Actors (1..16) */
    const jnode_t *actors = jobj_get(f, "actors");
    if (!actors || actors->type != JT_ARR) return v2_fail(c, "Missing required 'actors' array");
    if (actors->count < 1 || actors->count > BOG_V2_MAX_ACTORS) {
        return v2_fail(c, "Actor count %d outside budget [1,%d]", actors->count, BOG_V2_MAX_ACTORS);
    }
    static const char *const act_allowed[] = {
        "id", "shape", "style", "color", "color_alt", "alpha", "glow",
        "x", "y", "radius_px", "aspect", "rotation_deg", "layer",
        "motion", "collidable", "draggable", "mass",
        "motion_speed", "motion_amplitude_px", "meter_bindings", NULL
    };
    int ai = 0;
    for (const jnode_t *ao = actors->child; ao; ao = ao->next, ai++) {
        if (ao->type != JT_OBJ) return v2_fail(c, "Actor[%d] must be an object", ai);
        if (!check_allowed_keys(ao, act_allowed, "actor", c)) return false;
        const jnode_t *idj = jobj_get(ao, "id");
        if (!idj || idj->type != JT_STR || !is_valid_slug(idj->sval)) return v2_fail(c, "Invalid actor[%d].id", ai);
        if (find_sym(sym.actor_ids, out->actor_count, idj->sval) >= 0) {
            return v2_fail(c, "Duplicate actor id '%s'", idj->sval);
        }
        strlcpy(sym.actor_ids[out->actor_count], idj->sval, V2_MAX_SLUG_LEN + 1);
        v2_actor_spec_t *dst = &out->actors[out->actor_count];

        if (!req_enum(ao, "shape", k_shapes, V2_SHAPE_COUNT, true, 0, &dst->shape, "actor", c)) return false;
        if (!req_enum(ao, "style", k_styles, V2_STYLE_COUNT, false, V2_STYLE_SOLID, &dst->style, "actor", c)) return false;
        if (!req_hex(ao, "color", true, 0xFFFFFF, &dst->color, NULL, "actor", c)) return false;
        bool has_alt = false;
        if (!req_hex(ao, "color_alt", false, dst->color, &dst->color_alt, &has_alt, "actor", c)) return false;
        if (has_alt) dst->flags |= V2_ACTOR_FLAG_HAS_COLOR_ALT;
        int alpha = 255, glow = 0, layer = 2;
        if (!req_int(ao, "alpha", 0, 255, false, 255, &alpha, "actor", c)) return false;
        if (!req_int(ao, "glow", 0, 100, false, 0, &glow, "actor", c)) return false;
        if (!req_int(ao, "layer", 0, 7, false, 2, &layer, "actor", c)) return false;
        dst->alpha = (uint8_t)alpha;
        dst->glow = (uint8_t)glow;
        dst->layer = (uint8_t)layer;
        if (!req_num(ao, "x", -1.0f, 1.0f, true, 0.0f, &dst->x, "actor", c)) return false;
        if (!req_num(ao, "y", -1.0f, 1.0f, true, 0.0f, &dst->y, "actor", c)) return false;
        if (!req_num(ao, "radius_px", 4.0f, 120.0f, true, 20.0f, &dst->radius_px, "actor", c)) return false;
        if (!req_num(ao, "aspect", 0.2f, 5.0f, false, 1.0f, &dst->aspect, "actor", c)) return false;
        if (!req_num(ao, "rotation_deg", -180.0f, 180.0f, false, 0.0f, &dst->rotation_deg, "actor", c)) return false;
        if (!req_enum(ao, "motion", k_motions, V2_MOTION_COUNT, true, 0, &dst->motion, "actor", c)) return false;
        bool coll = false, drag = false;
        if (!req_bool(ao, "collidable", false, false, &coll, "actor", c)) return false;
        if (!req_bool(ao, "draggable", false, false, &drag, "actor", c)) return false;
        if (coll) dst->flags |= V2_ACTOR_FLAG_COLLIDABLE;
        if (drag) dst->flags |= V2_ACTOR_FLAG_DRAGGABLE;
        if (!req_num(ao, "mass", 0.1f, 10.0f, false, 1.0f, &dst->mass, "actor", c)) return false;
        if (!req_num(ao, "motion_speed", 0.0f, 4.0f, false, 1.0f, &dst->motion_speed, "actor", c)) return false;
        if (!req_num(ao, "motion_amplitude_px", 0.0f, 80.0f, false, 8.0f, &dst->motion_amplitude_px, "actor", c)) return false;

        const jnode_t *mbs = jobj_get(ao, "meter_bindings");
        if (mbs) {
            if (mbs->type != JT_ARR) return v2_fail(c, "actor.meter_bindings must be an array");
            if (mbs->count > BOG_V2_MAX_BINDINGS_PER_ACTOR) {
                return v2_fail(c, "actor.meter_bindings exceeds %d", BOG_V2_MAX_BINDINGS_PER_ACTOR);
            }
            static const char *const mb_allowed[] = { "meter_id", "property", "at_min", "at_max", "curve", NULL };
            static const float prop_lo[V2_BIND_COUNT] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -120.0f };
            static const float prop_hi[V2_BIND_COUNT] = { 5.0f, 255.0f, 100.0f, 1.0f, 1.0f, 120.0f };
            for (const jnode_t *mb = mbs->child; mb; mb = mb->next) {
                if (mb->type != JT_OBJ) return v2_fail(c, "meter_binding must be an object");
                if (!check_allowed_keys(mb, mb_allowed, "meter_binding", c)) return false;
                const jnode_t *mj = jobj_get(mb, "meter_id");
                if (!mj || mj->type != JT_STR) return v2_fail(c, "Missing meter_binding.meter_id");
                int midx = find_sym(sym.meter_ids, out->meter_count, mj->sval);
                if (midx < 0) return v2_fail(c, "meter_binding references unknown meter '%s'", mj->sval);
                v2_meter_binding_t *bd = &dst->bindings[dst->binding_count];
                bd->meter_idx = (uint8_t)midx;
                if (!req_enum(mb, "property", k_bind_props, V2_BIND_COUNT, true, 0, &bd->property, "meter_binding", c)) return false;
                if (!req_enum(mb, "curve", k_curves, V2_CURVE_COUNT, false, V2_CURVE_LINEAR, &bd->curve, "meter_binding", c)) return false;
                if (!req_num(mb, "at_min", prop_lo[bd->property], prop_hi[bd->property], true, 0.0f, &bd->at_min, "meter_binding", c)) return false;
                if (!req_num(mb, "at_max", prop_lo[bd->property], prop_hi[bd->property], true, 1.0f, &bd->at_max, "meter_binding", c)) return false;
                if (bd->property == V2_BIND_COLOR_MIX && !has_alt) {
                    return v2_fail(c, "color_mix binding requires actor.color_alt");
                }
                dst->binding_count++;
            }
        }
        out->actor_count++;
    }

    /* 5. Particles (budget <= 64, emitters <= 4) */
    const jnode_t *parts = jobj_get(f, "particles");
    if (parts) {
        if (parts->type != JT_OBJ) return v2_fail(c, "'particles' must be an object");
        static const char *const p_allowed[] = { "budget", "emitters", NULL };
        if (!check_allowed_keys(parts, p_allowed, "particles", c)) return false;
        int budget = 0;
        if (!req_int(parts, "budget", 0, BOG_V2_MAX_PARTICLES, true, 0, &budget, "particles", c)) return false;
        out->particle_budget = (uint8_t)budget;

        const jnode_t *ems = jobj_get(parts, "emitters");
        if (!ems || ems->type != JT_ARR) return v2_fail(c, "particles.emitters must be an array");
        if (ems->count > BOG_V2_MAX_EMITTERS) return v2_fail(c, "Too many emitters (%d > %d)", ems->count, BOG_V2_MAX_EMITTERS);

        static const char *const em_allowed[] = {
            "id", "shape", "color_start", "color_end", "max_particles",
            "size_px_min", "size_px_max", "life_s_min", "life_s_max",
            "speed_px_s_min", "speed_px_s_max", "angle_deg", "spread_deg",
            "gravity_y", "drag", "glow", "ambient_rate_per_s",
            "ambient_meter_id", "anchor_actor_id", NULL
        };
        int sum_mp = 0;
        for (const jnode_t *eo = ems->child; eo; eo = eo->next) {
            if (eo->type != JT_OBJ) return v2_fail(c, "Emitter must be an object");
            if (!check_allowed_keys(eo, em_allowed, "emitter", c)) return false;
            const jnode_t *idj = jobj_get(eo, "id");
            if (!idj || idj->type != JT_STR || !is_valid_slug(idj->sval)) return v2_fail(c, "Invalid emitter.id");
            if (find_sym(sym.emitter_ids, out->emitter_count, idj->sval) >= 0) {
                return v2_fail(c, "Duplicate emitter id '%s'", idj->sval);
            }
            strlcpy(sym.emitter_ids[out->emitter_count], idj->sval, V2_MAX_SLUG_LEN + 1);
            v2_emitter_spec_t *dst = &out->emitters[out->emitter_count];
            dst->ambient_meter_idx = -1;
            dst->anchor_actor_idx = -1;

            uint8_t ps_idx = 0;
            if (!req_enum(eo, "shape", k_part_shapes, 6, true, 0, &ps_idx, "emitter", c)) return false;
            dst->shape = k_part_shape_map[ps_idx];
            if (!req_hex(eo, "color_start", true, 0xFFFFFF, &dst->color_start, NULL, "emitter", c)) return false;
            if (!req_hex(eo, "color_end", true, 0xFFFFFF, &dst->color_end, NULL, "emitter", c)) return false;
            int mp = 1, glow = 40;
            if (!req_int(eo, "max_particles", 1, BOG_V2_MAX_PARTICLES, true, 16, &mp, "emitter", c)) return false;
            sum_mp += mp;
            dst->max_particles = (uint8_t)mp;
            if (!req_num(eo, "size_px_min", 1.0f, 16.0f, true, 2.0f, &dst->size_min, "emitter", c)) return false;
            if (!req_num(eo, "size_px_max", 1.0f, 20.0f, true, 5.0f, &dst->size_max, "emitter", c)) return false;
            if (dst->size_min > dst->size_max) return v2_fail(c, "emitter size_px_min > size_px_max");
            if (!req_num(eo, "life_s_min", 0.1f, 4.0f, true, 0.4f, &dst->life_min, "emitter", c)) return false;
            if (!req_num(eo, "life_s_max", 0.1f, 5.0f, true, 1.0f, &dst->life_max, "emitter", c)) return false;
            if (dst->life_min > dst->life_max) return v2_fail(c, "emitter life_s_min > life_s_max");
            if (!req_num(eo, "speed_px_s_min", 0.0f, 400.0f, true, 20.0f, &dst->speed_min, "emitter", c)) return false;
            if (!req_num(eo, "speed_px_s_max", 0.0f, 500.0f, true, 120.0f, &dst->speed_max, "emitter", c)) return false;
            if (dst->speed_min > dst->speed_max) return v2_fail(c, "emitter speed_px_s_min > speed_px_s_max");
            if (!req_num(eo, "angle_deg", -180.0f, 180.0f, true, 0.0f, &dst->angle_deg, "emitter", c)) return false;
            if (!req_num(eo, "spread_deg", 0.0f, 360.0f, true, 360.0f, &dst->spread_deg, "emitter", c)) return false;
            if (!req_num(eo, "gravity_y", -1.0f, 1.0f, false, 0.0f, &dst->gravity_y, "emitter", c)) return false;
            if (!req_num(eo, "drag", 0.0f, 1.0f, false, 0.1f, &dst->drag, "emitter", c)) return false;
            if (!req_int(eo, "glow", 0, 100, false, 40, &glow, "emitter", c)) return false;
            dst->glow = (uint8_t)glow;
            if (!req_num(eo, "ambient_rate_per_s", 0.0f, 20.0f, false, 0.0f, &dst->ambient_rate_per_s, "emitter", c)) return false;

            const jnode_t *am = jobj_get(eo, "ambient_meter_id");
            if (am) {
                if (am->type != JT_STR) return v2_fail(c, "ambient_meter_id must be a string");
                int midx = find_sym(sym.meter_ids, out->meter_count, am->sval);
                if (midx < 0) return v2_fail(c, "Unknown ambient_meter_id '%s'", am->sval);
                dst->ambient_meter_idx = (int8_t)midx;
            }
            const jnode_t *aa = jobj_get(eo, "anchor_actor_id");
            if (aa) {
                if (aa->type != JT_STR) return v2_fail(c, "anchor_actor_id must be a string");
                int aidx = find_sym(sym.actor_ids, out->actor_count, aa->sval);
                if (aidx < 0) return v2_fail(c, "Unknown anchor_actor_id '%s'", aa->sval);
                dst->anchor_actor_idx = (int8_t)aidx;
            }
            out->emitter_count++;
        }
        if (sum_mp > budget || sum_mp > BOG_V2_MAX_PARTICLES) {
            return v2_fail(c, "Sum of emitter max_particles (%d) exceeds particle budget (%d)", sum_mp, budget);
        }
    }

    /* 6. Face Config */
    out->face_mode = V2_FACE_NONE;
    out->face_scale = 0.55f;
    out->face_default_expr = FACE_NEUTRAL;
    out->face_look_at = V2_LOOK_TOUCH;
    const jnode_t *face = jobj_get(f, "face");
    if (face) {
        if (face->type != JT_OBJ) return v2_fail(c, "'face' must be an object");
        static const char *const fc_allowed[] = { "mode", "scale", "default_expr", "look_at", "tint_color", NULL };
        if (!check_allowed_keys(face, fc_allowed, "face", c)) return false;
        if (!req_enum(face, "mode", k_face_modes, V2_FACE_MODE_COUNT, true, V2_FACE_NONE, &out->face_mode, "face", c)) return false;
        if (!req_num(face, "scale", 0.35f, 1.0f, false, 0.55f, &out->face_scale, "face", c)) return false;
        const jnode_t *de = jobj_get(face, "default_expr");
        if (de) {
            face_expr_t ex = FACE_NEUTRAL;
            if (de->type != JT_STR || !face_expr_from_name(de->sval, &ex)) {
                return v2_fail(c, "Invalid face.default_expr");
            }
            out->face_default_expr = (uint8_t)ex;
        }
        if (!req_enum(face, "look_at", k_face_looks, V2_LOOK_COUNT, false, V2_LOOK_TOUCH, &out->face_look_at, "face", c)) return false;
        bool has_tint = false;
        if (!req_hex(face, "tint_color", false, 0, &out->face_tint_color, &has_tint, "face", c)) return false;
        out->face_has_tint = has_tint ? 1 : 0;
    }

    /* 7. Gestures (1..12) */
    const jnode_t *gests = jobj_get(f, "gestures");
    if (!gests || gests->type != JT_ARR) return v2_fail(c, "Missing required 'gestures' array");
    if (gests->count < 1 || gests->count > BOG_V2_MAX_GESTURES) {
        return v2_fail(c, "Gesture count %d outside [1,%d]", gests->count, BOG_V2_MAX_GESTURES);
    }
    static const char *const g_allowed[] = { "type", "target", "cooldown_ms", "hold_min_s", "actions", NULL };
    for (const jnode_t *go = gests->child; go; go = go->next) {
        if (go->type != JT_OBJ) return v2_fail(c, "Gesture must be an object");
        if (!check_allowed_keys(go, g_allowed, "gesture", c)) return false;
        v2_gesture_spec_t *dst = &out->gestures[out->gesture_count];
        dst->target_kind = V2_TGT_STAGE;
        dst->target_actor_idx = -1;
        if (!req_enum(go, "type", k_gestures, V2_GEST_COUNT, true, 0, &dst->type, "gesture", c)) return false;
        const jnode_t *tj = jobj_get(go, "target");
        if (tj) {
            if (tj->type != JT_STR) return v2_fail(c, "gesture.target must be string");
            if (strcmp(tj->sval, "stage") == 0) {
                dst->target_kind = V2_TGT_STAGE;
            } else if (strcmp(tj->sval, "any_actor") == 0) {
                dst->target_kind = V2_TGT_ANY_ACTOR;
            } else if (strncmp(tj->sval, "actor:", 6) == 0) {
                int aidx = find_sym(sym.actor_ids, out->actor_count, tj->sval + 6);
                if (aidx < 0) return v2_fail(c, "Unknown gesture target '%s'", tj->sval);
                dst->target_kind = V2_TGT_ACTOR_IDX;
                dst->target_actor_idx = (int8_t)aidx;
            } else {
                return v2_fail(c, "Invalid gesture target '%s'", tj->sval);
            }
        }
        int cd = 0;
        if (!req_int(go, "cooldown_ms", 0, 5000, false, 0, &cd, "gesture", c)) return false;
        dst->cooldown_ms = (uint16_t)cd;
        if (!req_num(go, "hold_min_s", 0.0f, 5.0f, false, 0.0f, &dst->hold_min_s, "gesture", c)) return false;

        const jnode_t *acts = jobj_get(go, "actions");
        if (!acts || acts->type != JT_ARR) return v2_fail(c, "gesture.actions must be an array");
        if (acts->count < 1 || acts->count > BOG_V2_MAX_ACTIONS_PER_RULE) {
            return v2_fail(c, "gesture.actions count %d outside [1,%d]", acts->count, BOG_V2_MAX_ACTIONS_PER_RULE);
        }
        dst->action_start = out->action_count;
        bool has_sensory = false;
        for (const jnode_t *act = acts->child; act; act = act->next) {
            bool s = false;
            if (!compile_action(act, out, &sym, true, dst->type, &s, c)) return false;
            if (s) has_sensory = true;
        }
        dst->action_count = (uint8_t)acts->count;
        bool is_cont = (dst->type == V2_GEST_DRAG || dst->type == V2_GEST_HOLD || dst->type == V2_GEST_TILT);
        if (is_cont && has_sensory && cd < BOG_V2_MIN_REPEAT_COOLDOWN_MS) {
            return v2_fail(c, "Continuous gesture with sound/haptic/particles requires cooldown_ms >= %d", BOG_V2_MIN_REPEAT_COOLDOWN_MS);
        }
        out->gesture_count++;
    }

    /* 8. Events (0..12) */
    const jnode_t *evs = jobj_get(f, "events");
    if (evs) {
        if (evs->type != JT_ARR) return v2_fail(c, "'events' must be an array");
        if (evs->count > BOG_V2_MAX_EVENTS) return v2_fail(c, "Event count %d exceeds %d", evs->count, BOG_V2_MAX_EVENTS);
        static const char *const ev_allowed[] = {
            "trigger", "actor_id", "min_impact_speed", "meter_id", "threshold", "edge_only", "cooldown_ms", "actions", NULL
        };
        for (const jnode_t *eo = evs->child; eo; eo = eo->next) {
            if (eo->type != JT_OBJ) return v2_fail(c, "Event must be an object");
            if (!check_allowed_keys(eo, ev_allowed, "event", c)) return false;
            v2_event_spec_t *dst = &out->events[out->event_count];
            dst->actor_idx = -1;
            dst->meter_idx = -1;
            if (!req_enum(eo, "trigger", k_events, V2_EV_COUNT, true, 0, &dst->trigger, "event", c)) return false;
            if (dst->trigger == V2_EV_POCKET_ENTER && out->rim_behavior != V2_RIM_POCKETS) {
                return v2_fail(c, "pocket_enter event requires rim.behavior='pockets'");
            }
            const jnode_t *aj = jobj_get(eo, "actor_id");
            if (aj) {
                if (aj->type != JT_STR) return v2_fail(c, "event.actor_id must be string");
                int aidx = find_sym(sym.actor_ids, out->actor_count, aj->sval);
                if (aidx < 0) return v2_fail(c, "Unknown event.actor_id '%s'", aj->sval);
                dst->actor_idx = (int8_t)aidx;
            }
            bool is_m = (dst->trigger == V2_EV_METER_GTE || dst->trigger == V2_EV_METER_LTE);
            if (is_m) {
                const jnode_t *mj = jobj_get(eo, "meter_id");
                if (!mj || mj->type != JT_STR) return v2_fail(c, "meter event requires meter_id");
                int midx = find_sym(sym.meter_ids, out->meter_count, mj->sval);
                if (midx < 0) return v2_fail(c, "Unknown event.meter_id '%s'", mj->sval);
                dst->meter_idx = (int8_t)midx;
                if (!req_num(eo, "threshold", 0.0f, 1.0f, true, 0.5f, &dst->threshold_or_speed, "event", c)) return false;
            } else {
                if (!req_num(eo, "min_impact_speed", 10.0f, 600.0f, false, 40.0f, &dst->threshold_or_speed, "event", c)) return false;
            }
            bool eo_flag = true;
            if (!req_bool(eo, "edge_only", false, true, &eo_flag, "event", c)) return false;
            dst->edge_only = eo_flag ? 1 : 0;
            int cd = 100;
            if (!req_int(eo, "cooldown_ms", BOG_V2_MIN_REPEAT_COOLDOWN_MS, 10000, false, 100, &cd, "event", c)) return false;
            dst->cooldown_ms = (uint16_t)cd;

            const jnode_t *acts = jobj_get(eo, "actions");
            if (!acts || acts->type != JT_ARR) return v2_fail(c, "event.actions must be an array");
            if (acts->count < 1 || acts->count > BOG_V2_MAX_ACTIONS_PER_RULE) {
                return v2_fail(c, "event.actions count %d outside [1,%d]", acts->count, BOG_V2_MAX_ACTIONS_PER_RULE);
            }
            dst->action_start = out->action_count;
            for (const jnode_t *act = acts->child; act; act = act->next) {
                bool s = false;
                if (!compile_action(act, out, &sym, false, dst->trigger, &s, c)) return false;
            }
            dst->action_count = (uint8_t)acts->count;
            out->event_count++;
        }
    }

    /* 9. Idle Behaviour */
    out->idle_enabled = 0;
    out->idle_face_expr = -1;
    out->idle_sound_silent = 1;
    out->idle_dim_factor = 1.0f;
    const jnode_t *idle = jobj_get(f, "idle");
    if (idle) {
        if (idle->type != JT_OBJ) return v2_fail(c, "'idle' must be an object");
        static const char *const id_allowed[] = {
            "after_s", "ambient_motion", "ambient_strength", "face_expr", "face_glyph", "sound_on_enter", "dim_factor", NULL
        };
        if (!check_allowed_keys(idle, id_allowed, "idle", c)) return false;
        out->idle_enabled = 1;
        if (!req_num(idle, "after_s", 2.0f, 60.0f, true, 10.0f, &out->idle_after_s, "idle", c)) return false;
        if (!req_enum(idle, "ambient_motion", k_idle_motions, V2_IDLE_COUNT, true, 0, &out->idle_motion, "idle", c)) return false;
        if (!req_num(idle, "ambient_strength", 0.0f, 1.0f, false, 0.4f, &out->idle_strength, "idle", c)) return false;
        const jnode_t *fe = jobj_get(idle, "face_expr");
        if (fe) {
            face_expr_t ex = FACE_NEUTRAL;
            if (fe->type != JT_STR || !face_expr_from_name(fe->sval, &ex)) {
                return v2_fail(c, "Invalid idle.face_expr");
            }
            out->idle_face_expr = (int8_t)ex;
        }
        if (!parse_face_glyph_field(idle, "face_glyph", &out->idle_face_glyph, "idle", c)) return false;
        if (out->face_mode == V2_FACE_NONE && (out->idle_face_expr >= 0 || out->idle_face_glyph != 0)) {
            return v2_fail(c, "idle sets face_expr/face_glyph while face.mode is 'none'");
        }
        const jnode_t *se = jobj_get(idle, "sound_on_enter");
        if (se) {
            sfx_id_t sid = SFX_CLICK;
            bool silent = true;
            if (se->type != JT_STR || !audio_sfx_from_name(se->sval, &sid, &silent)) {
                return v2_fail(c, "Invalid idle.sound_on_enter");
            }
            out->idle_sound = (uint8_t)sid;
            out->idle_sound_silent = silent ? 1 : 0;
        }
        if (!req_num(idle, "dim_factor", 0.3f, 1.0f, false, 1.0f, &out->idle_dim_factor, "idle", c)) return false;
    }

    out->used = 1;
    return true;
}

/* ---------- Optional V1 Sections Inside Additive V2 Bundles ---------- */

typedef struct {
    bool has_settings;
    uint8_t accent_idx, brightness, volume, sleep_mode, haptics_intensity;
    bool muted, haptics_enabled;

    bool has_fidgets;
    uint8_t order[BOG_MAX_FIDGETS];
    int order_count;
    uint64_t enabled_mask;

    bool has_v1_custom;
    bog_custom_fidget_t v1_customs[BOG_MAX_CUSTOM];
    bool v1_slot_used[BOG_MAX_CUSTOM];

    bog_fidget_v2_spec_t v2_specs[BOG_V2_MAX_SLOTS];
    bool v2_slot_used[BOG_V2_MAX_SLOTS];
} v2_import_draft_t;

static bool parse_opt_v1_settings(const jnode_t *st, v2_import_draft_t *d, v2_ctx_t *c)
{
    if (st->type != JT_OBJ) return v2_fail(c, "'settings' must be an object");
    static const char *const allowed[] = {
        "accent_idx", "brightness", "volume", "muted", "sleep_mode", "haptics_enabled", "haptics_intensity", NULL
    };
    if (!check_allowed_keys(st, allowed, "settings", c)) return false;
    int acc = 0, br = 90, vol = 68, slp = 0, hi = 80;
    if (!req_int(st, "accent_idx", 0, BOG_ACCENT_COUNT - 1, true, 0, &acc, "settings", c)) return false;
    if (!req_int(st, "brightness", 15, 100, true, 90, &br, "settings", c)) return false;
    if (!req_int(st, "volume", 0, 100, true, 68, &vol, "settings", c)) return false;
    if (!req_bool(st, "muted", false, d->muted, &d->muted, "settings", c)) return false;
    if (!req_int(st, "sleep_mode", 0, 2, false, (int)d->sleep_mode, &slp, "settings", c)) return false;
    if (!req_bool(st, "haptics_enabled", false, d->haptics_enabled, &d->haptics_enabled, "settings", c)) return false;
    if (!req_int(st, "haptics_intensity", 0, 100, false, (int)d->haptics_intensity, &hi, "settings", c)) return false;
    d->accent_idx = (uint8_t)acc;
    d->brightness = (uint8_t)br;
    d->volume = (uint8_t)vol;
    d->sleep_mode = (uint8_t)slp;
    d->haptics_intensity = (uint8_t)hi;
    d->has_settings = true;
    return true;
}

static bool parse_opt_v1_fidgets(const jnode_t *fg, v2_import_draft_t *d, v2_ctx_t *c)
{
    if (fg->type != JT_OBJ) return v2_fail(c, "'fidgets' must be an object");
    static const char *const allowed[] = { "order", "enabled_ids", NULL };
    if (!check_allowed_keys(fg, allowed, "fidgets", c)) return false;
    const jnode_t *ord = jobj_get(fg, "order");
    const jnode_t *ena = jobj_get(fg, "enabled_ids");
    if (!ord || ord->type != JT_ARR || !ena || ena->type != JT_ARR) {
        return v2_fail(c, "'fidgets' requires 'order' and 'enabled_ids' arrays");
    }
    if (ord->count > BOG_MAX_FIDGETS || ena->count > BOG_MAX_FIDGETS) return v2_fail(c, "fidgets ID array exceeds 64");
    d->order_count = 0;
    for (const jnode_t *it = ord->child; it; it = it->next) {
        if (it->type != JT_INT || it->ival < 0 || it->ival >= BOG_MAX_FIDGETS) {
            return v2_fail(c, "Invalid fidget ID in fidgets.order");
        }
        if (fidget_catalogue_is_valid_id(it->ival)) d->order[d->order_count++] = (uint8_t)it->ival;
    }
    d->enabled_mask = 0;
    for (const jnode_t *it = ena->child; it; it = it->next) {
        if (it->type != JT_INT || it->ival < 0 || it->ival >= BOG_MAX_FIDGETS) {
            return v2_fail(c, "Invalid fidget ID in fidgets.enabled_ids");
        }
        if (fidget_catalogue_is_valid_id(it->ival)) d->enabled_mask |= (1ULL << (uint64_t)it->ival);
    }
    d->has_fidgets = true;
    return true;
}

static bool parse_opt_v1_custom(const jnode_t *arr, v2_import_draft_t *d, v2_ctx_t *c)
{
    if (arr->type != JT_ARR) return v2_fail(c, "'custom' must be an array");
    if (arr->count > BOG_MAX_CUSTOM) return v2_fail(c, "'custom' exceeds %d slots", BOG_MAX_CUSTOM);
    static const char *const allowed[] = {
        "slot", "name", "prompt", "engine", "shape", "sound", "touch_mode",
        "color1", "color2", "bg_hex", "count", "speed", "size", "symmetry",
        "tilt_react", "glow", "haptic", NULL
    };
    int i = 0;
    for (const jnode_t *e = arr->child; e; e = e->next, i++) {
        if (e->type != JT_OBJ) return v2_fail(c, "custom[%d] must be an object", i);
        if (!check_allowed_keys(e, allowed, "custom", c)) return false;
        int slot = i;
        if (!req_int(e, "slot", 0, BOG_MAX_CUSTOM - 1, false, i, &slot, "custom", c)) return false;
        if (d->v1_slot_used[slot]) return v2_fail(c, "Duplicate V1 custom slot %d", slot);
        const jnode_t *nj = jobj_get(e, "name");
        if (!nj || nj->type != JT_STR || strlen(nj->sval) < 1 || strlen(nj->sval) > 15) {
            return v2_fail(c, "custom[%d].name must be 1..15 chars", i);
        }
        bog_custom_fidget_t sp;
        memset(&sp, 0, sizeof(sp));
        sp.used = 1;
        strlcpy(sp.name, nj->sval, sizeof(sp.name));
        const jnode_t *pj = jobj_get(e, "prompt");
        if (pj) {
            if (pj->type != JT_STR || strlen(pj->sval) > 63) return v2_fail(c, "custom.prompt > 63 chars");
            strlcpy(sp.prompt, pj->sval, sizeof(sp.prompt));
        }
        int eng = 0, shp = 0, snd = 0, tm = 0, cnt = 18, spd = 55, sz = 50, sym = 1, tr = 50, gl = 65;
        if (!req_int(e, "engine", 0, CUSTOM_ENGINE_COUNT - 1, false, 0, &eng, "custom", c)) return false;
        if (!req_int(e, "shape", 0, CUSTOM_SHAPE_COUNT - 1, false, 0, &shp, "custom", c)) return false;
        if (!req_int(e, "sound", 0, CUSTOM_SOUND_COUNT - 1, false, 0, &snd, "custom", c)) return false;
        if (!req_int(e, "touch_mode", 0, CUSTOM_TOUCH_COUNT - 1, false, 0, &tm, "custom", c)) return false;
        if (!req_hex(e, "color1", false, 0x00F5D4, &sp.color1, NULL, "custom", c)) return false;
        if (!req_hex(e, "color2", false, 0xA78BFA, &sp.color2, NULL, "custom", c)) return false;
        if (!req_hex(e, "bg_hex", false, 0x050914, &sp.bg_hex, NULL, "custom", c)) return false;
        if (!req_int(e, "count", 0, 255, false, 18, &cnt, "custom", c)) return false;
        if (!req_int(e, "speed", 0, 255, false, 55, &spd, "custom", c)) return false;
        if (!req_int(e, "size", 0, 255, false, 50, &sz, "custom", c)) return false;
        if (!req_int(e, "symmetry", 0, 255, false, 1, &sym, "custom", c)) return false;
        if (!req_int(e, "tilt_react", 0, 255, false, 50, &tr, "custom", c)) return false;
        if (!req_int(e, "glow", 0, 255, false, 65, &gl, "custom", c)) return false;
        sp.engine = (uint8_t)eng; sp.shape = (uint8_t)shp; sp.sound = (uint8_t)snd; sp.touch_mode = (uint8_t)tm;
        sp.count = (uint8_t)cnt; sp.speed = (uint8_t)spd; sp.size = (uint8_t)sz;
        sp.symmetry = (uint8_t)sym; sp.tilt_react = (uint8_t)tr; sp.glow = (uint8_t)gl;
        const jnode_t *hj = jobj_get(e, "haptic");
        if (hj) {
            if (hj->type != JT_STR) return v2_fail(c, "custom.haptic must be a string");
            bool ok_h = false;
            for (int k = 0; k < HAPTIC_COUNT; k++) {
                if (strcmp(hj->sval, haptics_effect_name((HapticEffect)k)) == 0) {
                    sp.haptic = (uint8_t)k;
                    ok_h = true;
                    break;
                }
            }
            if (!ok_h) return v2_fail(c, "Invalid custom.haptic '%s'", hj->sval);
        }
        storage_clamp_custom(&sp);
        d->v1_customs[slot] = sp;
        d->v1_slot_used[slot] = true;
    }
    d->has_v1_custom = true;
    return true;
}

/* ---------- Public Entry Point ---------- */

bool design_v2_import_json(const char *json, size_t len,
                           char *err_msg, size_t err_sz,
                           int *out_custom_count, int *out_enabled_count)
{
    if (err_msg && err_sz > 0) err_msg[0] = '\0';
    v2_ctx_t ctx = { .err = {0} };

    if (!json || len == 0 || len > BOG_DESIGN_MAX_BYTES) {
        if (err_msg && err_sz > 0) strlcpy(err_msg, "Design file empty or exceeds 256 KB limit", err_sz);
        return false;
    }

    jdom_t *dom = heap_caps_calloc(1, sizeof(jdom_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!dom) dom = calloc(1, sizeof(jdom_t));
    if (!dom) {
        if (err_msg && err_sz > 0) strlcpy(err_msg, "Out of memory", err_sz);
        return false;
    }
    dom->s = json;
    dom->len = len;

    const jnode_t *root = jd_parse_val(dom, &ctx);
    if (!root || jd_peek(dom) != -1) {
        if (ctx.err[0] == '\0') v2_fail(&ctx, "Malformed JSON or unexpected trailing data");
        free(dom);
        ESP_LOGW(TAG, "Rejected V2 design (%u B): %s", (unsigned)len, ctx.err);
        if (err_msg && err_sz > 0) strlcpy(err_msg, ctx.err, err_sz);
        return false;
    }

    v2_import_draft_t *d = heap_caps_calloc(1, sizeof(v2_import_draft_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!d) d = calloc(1, sizeof(v2_import_draft_t));
    if (!d) {
        free(dom);
        if (err_msg && err_sz > 0) strlcpy(err_msg, "Out of memory", err_sz);
        return false;
    }

    const bog_config_t *cur = storage_get();
    d->muted = cur->muted;
    d->sleep_mode = cur->sleep_mode;
    d->haptics_enabled = cur->haptics_enabled;
    d->haptics_intensity = cur->haptics_intensity;

    bool ok = true;
    if (root->type != JT_OBJ) {
        ok = v2_fail(&ctx, "Top-level JSON must be an object");
    }
    if (ok) ok = scan_tree_safety(root, &ctx);

    static const char *const top_allowed[] = {
        "bog_design_version", "firmware_version", "settings", "fidgets", "custom", "fidgets_v2", NULL
    };
    if (ok) ok = check_allowed_keys(root, top_allowed, "root", &ctx);

    int ver = 0;
    if (ok) ok = req_int(root, "bog_design_version", 2, 2, true, 0, &ver, "root", &ctx);

    const jnode_t *fw = jobj_get(root, "firmware_version");
    if (ok && fw && (fw->type != JT_STR || strlen(fw->sval) > 32)) {
        ok = v2_fail(&ctx, "firmware_version must be string <= 32 chars");
    }

    const jnode_t *st = jobj_get(root, "settings");
    if (ok && st) ok = parse_opt_v1_settings(st, d, &ctx);

    const jnode_t *fg = jobj_get(root, "fidgets");
    if (ok && fg) ok = parse_opt_v1_fidgets(fg, d, &ctx);

    const jnode_t *cu = jobj_get(root, "custom");
    if (ok && cu) ok = parse_opt_v1_custom(cu, d, &ctx);

    const jnode_t *f2 = jobj_get(root, "fidgets_v2");
    if (ok) {
        if (!f2 || f2->type != JT_ARR) {
            ok = v2_fail(&ctx, "V2 design requires 'fidgets_v2' array");
        } else {
            if (f2->count < 1 || f2->count > BOG_V2_MAX_SLOTS) {
                ok = v2_fail(&ctx, "fidgets_v2 must have 1..%d entries (got %d)", BOG_V2_MAX_SLOTS, f2->count);
            }
            for (int i = 0; ok && i < f2->count; i++) {
                bog_fidget_v2_spec_t *tmp_spec = heap_caps_calloc(1, sizeof(bog_fidget_v2_spec_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!tmp_spec) tmp_spec = calloc(1, sizeof(bog_fidget_v2_spec_t));
                if (!tmp_spec) { ok = v2_fail(&ctx, "Out of memory"); break; }
                int slot = -1;
                if (compile_fidget_v2(jarr_at(f2, i), tmp_spec, &slot, &ctx)) {
                    if (d->v2_slot_used[slot]) {
                        ok = v2_fail(&ctx, "Duplicate fidgets_v2 slot %d", slot);
                    } else if (d->v1_slot_used[slot]) {
                        ok = v2_fail(&ctx, "Slot collision on slot %d between custom[] and fidgets_v2[]", slot);
                    } else {
                        d->v2_specs[slot] = *tmp_spec;
                        d->v2_slot_used[slot] = true;
                    }
                } else {
                    ok = false;
                }
                free(tmp_spec);
            }
        }
    }

    free(dom);

    if (!ok) {
        ESP_LOGW(TAG, "Rejected V2 design (%u B): %s", (unsigned)len, ctx.err);
        if (err_msg && err_sz > 0) strlcpy(err_msg, ctx.err[0] ? ctx.err : "Invalid V2 design", err_sz);
        free(d);
        return false;
    }

    bool full_replace = d->has_settings || d->has_fidgets || d->has_v1_custom;
    if (!fidget_v2_commit_slots(d->v2_specs, d->v2_slot_used, full_replace, ctx.err, sizeof(ctx.err))) {
        if (err_msg && err_sz > 0) strlcpy(err_msg, ctx.err[0] ? ctx.err : "Failed saving V2 slots", err_sz);
        free(d);
        return false;
    }

    bool was_hap = cur->haptics_enabled;
    storage_apply_design_v2(
        d->has_fidgets, d->order, d->order_count, d->enabled_mask,
        d->has_v1_custom, d->v1_customs,
        d->v2_slot_used,
        d->has_settings, d->volume, d->brightness, d->accent_idx,
        d->muted, d->sleep_mode, d->haptics_enabled, d->haptics_intensity
    );

    const bog_config_t *applied = storage_get();
    if (d->has_settings) {
        display_request_brightness(applied->brightness);
        audio_set_volume(applied->volume);
        audio_set_muted(applied->muted);
        haptics_set_intensity(applied->haptics_intensity);
        haptics_set_enabled(applied->haptics_enabled, (!was_hap && applied->haptics_enabled));
    }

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
}
