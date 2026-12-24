#include "core/bogpass.h"
#include "core/storage.h"
#include "core/power.h"
#include "core/usb_cap.h"
#include "fidgets/fidget_catalogue.h"
#include "web/ota_mgr.h"
#include "web/wifi_prov.h"

#include "nvs.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/ble_att.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "bogpass";
static const char *NVS_BP_NS = "bog_pass";

/* Protocol constants */
#define BP_WIRE_MAGIC_0           'B'
#define BP_WIRE_MAGIC_1           'P'
#define BP_EPHEM_ROTATE_S         900LL        /* 15 minutes */
#define BP_PEER_COOLDOWN_S        86400LL      /* 24 hours per unique bog_id */
#define BP_GLOBAL_LOCKOUT_S       300LL        /* 5 minutes global rate limit */
#define BP_RSSI_THRESHOLD         (-70)        /* >= -70 dBm required */
#define BP_SUSTAIN_WINDOWS        2            /* 2 consecutive scan windows */
#define BP_CONN_TIMEOUT_MS        2000LL       /* hard 2 s handshake timeout */
#define BP_AWAKE_SCAN_DUR_MS      1000         /* 1 s scan window while awake */
#define BP_AWAKE_SCAN_PERIOD_MS   10000LL      /* every 10 s while awake */
#define BP_SLEEP_SCAN_DUR_MS      2000         /* 2 s scan window while asleep */
#define BP_SLEEP_SCAN_PERIOD_MS   120000LL     /* every 2 min while asleep */
#define BP_AWAKE_ADV_MIN          160          /* 100 ms (0.625 ms units) */
#define BP_AWAKE_ADV_MAX          176          /* 110 ms */
#define BP_SLEEP_ADV_MIN          1600         /* 1000 ms */
#define BP_SLEEP_ADV_MAX          1680         /* 1050 ms */
#define BP_MAX_CANDIDATES         16
#define BP_MAX_EPHEM_SKIP         16
#define BP_CHUNK_SIZE             50           /* 50 * 60B = 3000B per NVS blob */

/* 128-bit little-endian UUID bytes for:
 * Service: 7f3c9a42-6e1b-4c8d-9a5e-2b4d8f1c3e7a
 * Char:    7f3c9a43-6e1b-4c8d-9a5e-2b4d8f1c3e7a */
static const uint8_t s_svc_uuid_bytes[16] = {
    0x7a, 0x3e, 0x1c, 0x8f, 0x4d, 0x2b, 0x5e, 0x9a,
    0x8d, 0x4c, 0x1b, 0x6e, 0x42, 0x9a, 0x3c, 0x7f
};

static const ble_uuid128_t s_svc_uuid = BLE_UUID128_INIT(
    0x7a, 0x3e, 0x1c, 0x8f, 0x4d, 0x2b, 0x5e, 0x9a,
    0x8d, 0x4c, 0x1b, 0x6e, 0x42, 0x9a, 0x3c, 0x7f
);
static const ble_uuid128_t s_chr_uuid = BLE_UUID128_INIT(
    0x7a, 0x3e, 0x1c, 0x8f, 0x4d, 0x2b, 0x5e, 0x9a,
    0x8d, 0x4c, 0x1b, 0x6e, 0x43, 0x9a, 0x3c, 0x7f
);

typedef struct __attribute__((packed)) {
    uint8_t  magic[2];        /* 'B', 'P' */
    uint8_t  proto;           /* BOGPASS_PROTO_VER (1) */
    uint8_t  reserved;        /* 0 */
    uint8_t  bog_id[16];      /* random v4 UUID, tied to nothing */
    uint16_t meet_count;      /* LE total unique Bogs met */
    uint8_t  nick_len;        /* 0..16 */
    uint8_t  fav_len;         /* 0..15 */
    char     nickname[16];    /* printable ASCII 0x20..0x7E */
    char     fav_fidget[15];  /* printable ASCII 0x20..0x7E */
    uint8_t  pad;             /* 0 */
} bogpass_wire_t;

_Static_assert(sizeof(bogpass_wire_t) == 56, "bogpass_wire_t size must be 56 bytes");

typedef struct __attribute__((packed)) {
    uint8_t  magic[2];
    uint8_t  proto;
    uint8_t  reserved;
    uint8_t  bog_id[16];
    uint16_t meet_count;
    uint8_t  nick_len;
    uint8_t  fav_len;
    char     nickname[12];
    char     fav_fidget[15];
    uint8_t  pad;
} bogpass_wire_v1_legacy_t;

typedef struct __attribute__((packed)) {
    uint8_t  bog_id[16];
    char     nickname[13];
    char     fav_fidget[16];
    uint32_t first_met_ts;
    uint32_t last_met_ts;
    uint16_t meet_count;
    uint16_t peer_total_met;
    uint8_t  reserved[3];
} bogpass_entry_legacy_t;

typedef struct {
    bool      used;
    uint8_t   ephem_id[6];
    ble_addr_t addr;
    int8_t    best_rssi;
    uint32_t  last_seen_win;
    uint8_t   consec_wins;
    int64_t   defer_until_ms;
} bp_cand_t;

typedef struct {
    bool     used;
    uint8_t  ephem_id[6];
    int64_t  until_ms;
} bp_ephem_skip_t;

/* Passport & runtime state protected by s_mtx */
static SemaphoreHandle_t s_mtx = NULL;
static EXT_RAM_BSS_ATTR bogpass_entry_t s_entries[BOGPASS_MAX_ENTRIES];
static EXT_RAM_BSS_ATTR int64_t         s_entry_mono_s[BOGPASS_MAX_ENTRIES]; /* offline 24h cooldown fallback */
static int               s_entry_count = 0;

static bp_cand_t         s_cands[BP_MAX_CANDIDATES];
static bp_ephem_skip_t   s_skip[BP_MAX_EPHEM_SKIP];
static uint32_t          s_scan_win_seq = 0;

static volatile bool     s_ble_synced = false;
static volatile bool     s_config_dirty = false;
static volatile bool     s_force_rotate = false;

static volatile bool     s_adv_active = false;
static volatile bool     s_adv_asleep_mode = false;
static volatile bool     s_scan_active = false;
static volatile bool     s_conn_active = false;
static volatile bool     s_conn_is_central = false;
static volatile bool     s_svc_found = false;
static volatile uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t          s_peer_chr_val_handle = 0;
static int64_t           s_conn_start_ms = 0;
static uint8_t           s_conn_peer_ephem[6];
static bool              s_conn_has_peer_wire = false;
static bogpass_wire_t    s_conn_peer_wire;

static int64_t           s_ephem_epoch = -1;
static uint8_t           s_my_ephem[6];
static int64_t           s_last_scan_ms = 0;
static int64_t           s_last_handshake_s = -1000000LL; /* allow immediate first meeting */
static bool              s_first_scan_done = false;

/* Pending reveal state for nav_tick */
static bool              s_awake_reveal_pending = false;
static char              s_awake_reveal_nick[17];
static bool              s_sleep_reveal_pending = false;
static char              s_sleep_reveal_nick[17];

/* Forward declarations */
static int  bp_gap_event(struct ble_gap_event *ev, void *arg);
static int  bp_gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg);
static void bp_stop_all_radio(void);
static void bp_start_adv(bool asleep_mode);

/* ---------- Helpers ---------- */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static int64_t now_s(void)
{
    return esp_timer_get_time() / 1000000LL;
}

static uint32_t current_epoch_ts(void)
{
    time_t t = time(NULL);
    return (t >= 1700000000) ? (uint32_t)t : 0U;
}

void bogpass_id_to_hex(const uint8_t id[16], char out[33])
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        out[i * 2]     = hex[(id[i] >> 4) & 0x0F];
        out[i * 2 + 1] = hex[id[i] & 0x0F];
    }
    out[32] = '\0';
}

static bool hex_to_id(const char *hex, uint8_t out[16])
{
    if (!hex || strlen(hex) != 32) return false;
    for (int i = 0; i < 16; i++) {
        int hi = -1, lo = -1;
        char c0 = hex[i * 2], c1 = hex[i * 2 + 1];
        if (c0 >= '0' && c0 <= '9') hi = c0 - '0';
        else if (c0 >= 'a' && c0 <= 'f') hi = c0 - 'a' + 10;
        else if (c0 >= 'A' && c0 <= 'F') hi = c0 - 'A' + 10;
        if (c1 >= '0' && c1 <= '9') lo = c1 - '0';
        else if (c1 >= 'a' && c1 <= 'f') lo = c1 - 'a' + 10;
        else if (c1 >= 'A' && c1 <= 'F') lo = c1 - 'A' + 10;
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static bool is_printable_ascii_buf(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7E) return false;
    }
    return true;
}

static bool id_is_zero(const uint8_t id[16])
{
    for (int i = 0; i < 16; i++) {
        if (id[i] != 0) return false;
    }
    return true;
}

/* One-way SHA-256 derivation: ephem_id = SHA256("BOGPASS-EPH-V1" || bog_id[16] || epoch_le64)[0..5] */
static void compute_ephem_id(const uint8_t bog_id[16], int64_t epoch, uint8_t out[6])
{
    uint8_t msg[14 + 16 + 8];
    memcpy(msg, "BOGPASS-EPH-V1", 14);
    memcpy(msg + 14, bog_id, 16);
    uint64_t ue = (uint64_t)epoch;
    for (int i = 0; i < 8; i++) {
        msg[30 + i] = (uint8_t)((ue >> (i * 8)) & 0xFFU);
    }
    uint8_t digest[32] = {0};
    size_t dlen = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, msg, sizeof(msg), digest, sizeof(digest), &dlen) == PSA_SUCCESS && dlen >= 6) {
        memcpy(out, digest, 6);
    } else {
        esp_fill_random(out, 6);
    }
}

/* ---------- Passport NVS Persistence (2 blobs x <= 3000B) ---------- */

static void passport_save_nvs_locked(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_BP_NS, NVS_READWRITE, &h) != ESP_OK) return;

    int n0 = (s_entry_count > BP_CHUNK_SIZE) ? BP_CHUNK_SIZE : s_entry_count;
    int n1 = (s_entry_count > BP_CHUNK_SIZE) ? (s_entry_count - BP_CHUNK_SIZE) : 0;

    nvs_set_u16(h, "bp_cnt", (uint16_t)s_entry_count);
    if (n0 > 0) {
        nvs_set_blob(h, "bp_0", &s_entries[0], (size_t)n0 * sizeof(bogpass_entry_t));
    } else {
        nvs_erase_key(h, "bp_0");
    }
    if (n1 > 0) {
        nvs_set_blob(h, "bp_1", &s_entries[BP_CHUNK_SIZE], (size_t)n1 * sizeof(bogpass_entry_t));
    } else {
        nvs_erase_key(h, "bp_1");
    }
    nvs_commit(h);
    nvs_close(h);
}

static void passport_load_nvs_locked(void)
{
    s_entry_count = 0;
    memset(s_entries, 0, sizeof(s_entries));
    for (int i = 0; i < BOGPASS_MAX_ENTRIES; i++) s_entry_mono_s[i] = -1000000LL;

    nvs_handle_t h;
    if (nvs_open(NVS_BP_NS, NVS_READONLY, &h) != ESP_OK) return;

    uint16_t cnt = 0;
    if (nvs_get_u16(h, "bp_cnt", &cnt) == ESP_OK && cnt > 0) {
        if (cnt > BOGPASS_MAX_ENTRIES) cnt = BOGPASS_MAX_ENTRIES;
        int n0 = (cnt > BP_CHUNK_SIZE) ? BP_CHUNK_SIZE : (int)cnt;
        int n1 = (cnt > BP_CHUNK_SIZE) ? ((int)cnt - BP_CHUNK_SIZE) : 0;
        size_t len0 = 0;
        if (nvs_get_blob(h, "bp_0", NULL, &len0) == ESP_OK) {
            if (len0 == (size_t)n0 * sizeof(bogpass_entry_t)) {
                bool ok = (nvs_get_blob(h, "bp_0", &s_entries[0], &len0) == ESP_OK);
                if (ok && n1 > 0) {
                    size_t len1 = (size_t)n1 * sizeof(bogpass_entry_t);
                    ok = (nvs_get_blob(h, "bp_1", &s_entries[BP_CHUNK_SIZE], &len1) == ESP_OK &&
                          len1 == (size_t)n1 * sizeof(bogpass_entry_t));
                }
                if (ok) s_entry_count = (int)cnt;
            } else if (len0 == (size_t)n0 * sizeof(bogpass_entry_legacy_t)) {
                bogpass_entry_legacy_t *leg = malloc(len0);
                if (leg && nvs_get_blob(h, "bp_0", leg, &len0) == ESP_OK) {
                    for (int i = 0; i < n0; i++) {
                        memcpy(s_entries[i].bog_id, leg[i].bog_id, 16);
                        leg[i].nickname[12] = '\0';
                        leg[i].fav_fidget[15] = '\0';
                        strlcpy(s_entries[i].nickname, leg[i].nickname, sizeof(s_entries[i].nickname));
                        strlcpy(s_entries[i].fav_fidget, leg[i].fav_fidget, sizeof(s_entries[i].fav_fidget));
                        s_entries[i].first_met_ts   = leg[i].first_met_ts;
                        s_entries[i].last_met_ts    = leg[i].last_met_ts;
                        s_entries[i].meet_count     = leg[i].meet_count;
                        s_entries[i].peer_total_met = leg[i].peer_total_met;
                    }
                    s_entry_count = n0;
                }
                free(leg);
            }
            for (int i = 0; i < s_entry_count; i++) {
                s_entries[i].nickname[BOGPASS_NICK_MAX] = '\0';
                s_entries[i].fav_fidget[BOGPASS_FAV_MAX] = '\0';
            }
        }
    }
    nvs_close(h);
    ESP_LOGI(TAG, "Loaded BogPass passport: %d Bogs met", s_entry_count);
}

static int find_entry_locked(const uint8_t bog_id[16])
{
    for (int i = 0; i < s_entry_count; i++) {
        if (memcmp(s_entries[i].bog_id, bog_id, 16) == 0) return i;
    }
    return -1;
}

static bool peer_in_cooldown_locked(int idx)
{
    if (idx < 0 || idx >= s_entry_count) return false;
    uint32_t ts = current_epoch_ts();
    if (ts > 0 && s_entries[idx].last_met_ts > 0) {
        int64_t diff = (int64_t)ts - (int64_t)s_entries[idx].last_met_ts;
        if (diff >= 0 && diff < BP_PEER_COOLDOWN_S) return true;
    }
    if (s_entry_mono_s[idx] > 0) {
        int64_t mdiff = now_s() - s_entry_mono_s[idx];
        if (mdiff >= 0 && mdiff < BP_PEER_COOLDOWN_S) return true;
    }
    return false;
}

static void add_ephem_skip_locked(const uint8_t ephem[6], int64_t dur_ms)
{
    int64_t until = now_ms() + dur_ms;
    int free_idx = -1;
    int oldest_idx = 0;
    for (int i = 0; i < BP_MAX_EPHEM_SKIP; i++) {
        if (s_skip[i].used && memcmp(s_skip[i].ephem_id, ephem, 6) == 0) {
            s_skip[i].until_ms = until;
            return;
        }
        if (!s_skip[i].used && free_idx < 0) free_idx = i;
        if (s_skip[i].until_ms < s_skip[oldest_idx].until_ms) oldest_idx = i;
    }
    int slot = (free_idx >= 0) ? free_idx : oldest_idx;
    s_skip[slot].used = true;
    memcpy(s_skip[slot].ephem_id, ephem, 6);
    s_skip[slot].until_ms = until;
}

static bool is_ephem_skipped_locked(const uint8_t ephem[6], int64_t t_ms)
{
    for (int i = 0; i < BP_MAX_EPHEM_SKIP; i++) {
        if (!s_skip[i].used) continue;
        if (t_ms >= s_skip[i].until_ms) {
            s_skip[i].used = false;
            continue;
        }
        if (memcmp(s_skip[i].ephem_id, ephem, 6) == 0) return true;
    }
    return false;
}

static bool in_global_lockout_locked(void)
{
    return (now_s() - s_last_handshake_s) < BP_GLOBAL_LOCKOUT_S;
}

/* ---------- Wire Record Build & Strict Validation ---------- */

static void build_local_wire(bogpass_wire_t *w)
{
    memset(w, 0, sizeof(*w));
    const bog_config_t *cfg = storage_get();

    w->magic[0] = BP_WIRE_MAGIC_0;
    w->magic[1] = BP_WIRE_MAGIC_1;
    w->proto    = BOGPASS_PROTO_VER;
    w->reserved = 0;
    memcpy(w->bog_id, cfg->bog_id, 16);

    uint16_t cnt = 0;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        cnt = (uint16_t)s_entry_count;
        xSemaphoreGive(s_mtx);
    }
    w->meet_count = cnt;

    size_t nlen = strnlen(cfg->bogpass_nick, BOGPASS_NICK_MAX);
    if (nlen == 0 || !is_printable_ascii_buf(cfg->bogpass_nick, nlen)) {
        memcpy(w->nickname, "Bog", 3);
        w->nick_len = 3;
    } else {
        memcpy(w->nickname, cfg->bogpass_nick, nlen);
        w->nick_len = (uint8_t)nlen;
    }

    int top_id = storage_get_most_played_fidget_id();
    const char *fname = "";
    if (top_id >= 0) {
        const fidget_desc_t *fd = fidget_catalogue_get_by_id(top_id);
        if (fd && fd->name) fname = fd->name;
    }
    size_t flen = strnlen(fname, BOGPASS_FAV_MAX);
    if (flen > 0 && is_printable_ascii_buf(fname, flen)) {
        memcpy(w->fav_fidget, fname, flen);
        w->fav_len = (uint8_t)flen;
    }
}

static bool validate_peer_wire(const uint8_t *buf, size_t len, bogpass_wire_t *out)
{
    if (!buf || !out) return false;

    bogpass_wire_t w;
    memset(&w, 0, sizeof(w));
    if (len == sizeof(bogpass_wire_t)) {
        memcpy(&w, buf, sizeof(w));
    } else if (len == sizeof(bogpass_wire_v1_legacy_t)) {
        bogpass_wire_v1_legacy_t leg;
        memcpy(&leg, buf, sizeof(leg));
        w.magic[0]   = leg.magic[0];
        w.magic[1]   = leg.magic[1];
        w.proto      = leg.proto;
        w.reserved   = leg.reserved;
        memcpy(w.bog_id, leg.bog_id, 16);
        w.meet_count = leg.meet_count;
        w.nick_len   = (leg.nick_len <= 12) ? leg.nick_len : 12;
        w.fav_len    = leg.fav_len;
        memcpy(w.nickname, leg.nickname, 12);
        memcpy(w.fav_fidget, leg.fav_fidget, 15);
    } else {
        return false;
    }

    if (w.magic[0] != BP_WIRE_MAGIC_0 || w.magic[1] != BP_WIRE_MAGIC_1) return false;
    /* Protocol version 1; ignore peers on a newer major version beyond greeting-only */
    if (w.proto == 0 || w.proto > BOGPASS_PROTO_VER) return false;
    if (id_is_zero(w.bog_id)) return false;
    if (memcmp(w.bog_id, storage_get()->bog_id, 16) == 0) return false; /* never meet self */
    if (w.nick_len > BOGPASS_NICK_MAX || w.fav_len > BOGPASS_FAV_MAX) return false;
    if (!is_printable_ascii_buf(w.nickname, w.nick_len)) return false;
    if (!is_printable_ascii_buf(w.fav_fidget, w.fav_len)) return false;

    *out = w;
    return true;
}

/* Record a validated peer meeting; returns true if new/re-meeting accepted (not cooled down / locked out). */
static bool record_meeting(const bogpass_wire_t *peer, const uint8_t *peer_ephem)
{
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return false;

    if (in_global_lockout_locked()) {
        xSemaphoreGive(s_mtx);
        return false;
    }

    int idx = find_entry_locked(peer->bog_id);
    if (idx >= 0 && peer_in_cooldown_locked(idx)) {
        if (peer_ephem) add_ephem_skip_locked(peer_ephem, 15 * 60 * 1000LL);
        xSemaphoreGive(s_mtx);
        return false;
    }

    char nick[BOGPASS_NICK_MAX + 1];
    if (peer->nick_len > 0) {
        memcpy(nick, peer->nickname, peer->nick_len);
        nick[peer->nick_len] = '\0';
    } else {
        strlcpy(nick, "Bog", sizeof(nick));
    }
    char fav[16];
    memcpy(fav, peer->fav_fidget, peer->fav_len);
    fav[peer->fav_len] = '\0';

    uint32_t ts = current_epoch_ts();
    int64_t mono = now_s();

    if (idx >= 0) {
        /* Re-meeting after 24h cooldown */
        if (s_entries[idx].meet_count < 65535U) s_entries[idx].meet_count++;
        s_entries[idx].last_met_ts = ts;
        s_entries[idx].peer_total_met = peer->meet_count;
        strlcpy(s_entries[idx].nickname, nick, sizeof(s_entries[idx].nickname));
        strlcpy(s_entries[idx].fav_fidget, fav, sizeof(s_entries[idx].fav_fidget));
        s_entry_mono_s[idx] = mono;
    } else {
        /* New Bog: cap 100 entries, evict oldest single-meeting entry if full */
        int dst = s_entry_count;
        if (s_entry_count >= BOGPASS_MAX_ENTRIES) {
            int evict = -1;
            for (int i = 0; i < BOGPASS_MAX_ENTRIES; i++) {
                if (s_entries[i].meet_count <= 1) {
                    if (evict < 0 || s_entries[i].last_met_ts < s_entries[evict].last_met_ts) {
                        evict = i;
                    }
                }
            }
            if (evict < 0) {
                evict = 0;
                for (int i = 1; i < BOGPASS_MAX_ENTRIES; i++) {
                    if (s_entries[i].last_met_ts < s_entries[evict].last_met_ts) evict = i;
                }
            }
            dst = evict;
        } else {
            s_entry_count++;
        }

        memset(&s_entries[dst], 0, sizeof(s_entries[dst]));
        memcpy(s_entries[dst].bog_id, peer->bog_id, 16);
        strlcpy(s_entries[dst].nickname, nick, sizeof(s_entries[dst].nickname));
        strlcpy(s_entries[dst].fav_fidget, fav, sizeof(s_entries[dst].fav_fidget));
        s_entries[dst].first_met_ts = ts;
        s_entries[dst].last_met_ts  = ts;
        s_entries[dst].meet_count   = 1;
        s_entries[dst].peer_total_met = peer->meet_count;
        s_entry_mono_s[dst] = mono;
    }

    s_last_handshake_s = mono;
    if (peer_ephem) add_ephem_skip_locked(peer_ephem, 15 * 60 * 1000LL);
    passport_save_nvs_locked();

    const bog_power_status_t *pwr = power_get_status();
    if (pwr->sleep_state == PWR_DISPLAY_OFF) {
        s_sleep_reveal_pending = true;
        strlcpy(s_sleep_reveal_nick, nick, sizeof(s_sleep_reveal_nick));
    } else {
        s_awake_reveal_pending = true;
        strlcpy(s_awake_reveal_nick, nick, sizeof(s_awake_reveal_nick));
    }

    xSemaphoreGive(s_mtx);
    ESP_LOGI(TAG, "BogPass meeting recorded! peer='%s' fav='%s' peer_met=%u total=%d",
             nick, fav, (unsigned)peer->meet_count, s_entry_count);
    return true;
}

/* ---------- Suspend & Identity Rotation ---------- */

static bool should_suspend_radio(void)
{
    if (!storage_get()->bogpass_enabled) return true;
    if (ota_mgr_is_active()) return true;
    if (wifi_is_ap_mode()) return true;
    if (usb_cap_is_streaming()) return true;
    const bog_power_status_t *pwr = power_get_status();
    if (pwr->battery_present && !pwr->plugged_charging &&
        pwr->battery_pct >= 0 && pwr->battery_pct <= 5) {
        return true;
    }
    return false;
}

static int64_t current_rotation_epoch(void)
{
    uint32_t ts = current_epoch_ts();
    int64_t base = (ts > 0) ? (int64_t)ts : now_s();
    return base / BP_EPHEM_ROTATE_S;
}

static bool rotate_ephemeral_identity(bool force)
{
    int64_t ep = current_rotation_epoch();
    if (!force && ep == s_ephem_epoch) return false;

    const bog_config_t *cfg = storage_get();
    compute_ephem_id(cfg->bog_id, ep, s_my_ephem);
    s_ephem_epoch = ep;

    /* Rotate BLE static random address alongside ephemeral ID so sniffers cannot link across epochs */
    ble_addr_t rnd_addr;
    if (ble_hs_id_gen_rnd(0, &rnd_addr) == 0) {
        ble_hs_id_set_rnd(rnd_addr.val);
    }
    return true;
}

/* ---------- GATT Server (Peripheral Role) ---------- */

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &s_chr_uuid.u,
                .access_cb = bp_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE,
            },
            { 0 }
        },
    },
    { 0 }
};

static int bp_gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                             struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr_handle;
    (void)arg;

    if (should_suspend_radio()) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return BLE_ATT_ERR_UNLIKELY;
    }

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        bogpass_wire_t local;
        build_local_wire(&local);
        int rc = os_mbuf_append(ctxt->om, &local, sizeof(local));
        return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t om_len = OS_MBUF_PKTLEN(ctxt->om);
        if (om_len != sizeof(bogpass_wire_t)) {
            ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        uint8_t buf[sizeof(bogpass_wire_t)];
        uint16_t copied = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &copied) != 0 || copied != sizeof(buf)) {
            ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return BLE_ATT_ERR_UNLIKELY;
        }

        bogpass_wire_t peer;
        if (!validate_peer_wire(buf, sizeof(buf), &peer)) {
            ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return BLE_ATT_ERR_UNLIKELY;
        }

        record_meeting(&peer, NULL);
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* ---------- GATT Client Handshake (Central Role) ---------- */

static int bp_on_write_done(uint16_t conn_handle, const struct ble_gatt_error *error,
                            struct ble_gatt_attr *attr, void *arg)
{
    (void)attr;
    (void)arg;
    if (error && error->status == 0 && s_conn_has_peer_wire) {
        record_meeting(&s_conn_peer_wire, s_conn_peer_ephem);
    }
    ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    return 0;
}

static int bp_on_read_done(uint16_t conn_handle, const struct ble_gatt_error *error,
                           struct ble_gatt_attr *attr, void *arg)
{
    (void)arg;
    if (!error || error->status != 0 || !attr || !attr->om) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }

    uint16_t om_len = OS_MBUF_PKTLEN(attr->om);
    uint8_t buf[sizeof(bogpass_wire_t)];
    uint16_t copied = 0;
    if (om_len != sizeof(bogpass_wire_t) ||
        ble_hs_mbuf_to_flat(attr->om, buf, sizeof(buf), &copied) != 0 ||
        copied != sizeof(buf) ||
        !validate_peer_wire(buf, sizeof(buf), &s_conn_peer_wire)) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    s_conn_has_peer_wire = true;

    /* Check if this peer is already in 24h cooldown BEFORE sending our write (prevents one-sided re-meeting) */
    bool cooled = false;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        int idx = find_entry_locked(s_conn_peer_wire.bog_id);
        if (idx >= 0 && peer_in_cooldown_locked(idx)) {
            cooled = true;
            add_ephem_skip_locked(s_conn_peer_ephem, 15 * 60 * 1000LL);
        }
        xSemaphoreGive(s_mtx);
    }
    if (cooled) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }

    bogpass_wire_t local;
    build_local_wire(&local);
    int rc = ble_gattc_write_flat(conn_handle, s_peer_chr_val_handle,
                                  &local, sizeof(local), bp_on_write_done, NULL);
    if (rc != 0) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static int bp_on_chr_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                          const struct ble_gatt_chr *chr, void *arg)
{
    (void)arg;
    if (error && error->status == 0 && chr) {
        s_peer_chr_val_handle = chr->val_handle;
        return 0;
    }
    if (error && error->status == BLE_HS_EDONE && s_peer_chr_val_handle != 0) {
        int rc = ble_gattc_read(conn_handle, s_peer_chr_val_handle, bp_on_read_done, NULL);
        if (rc != 0) {
            ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;
    }
    ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    return 0;
}

static int bp_on_svc_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                          const struct ble_gatt_svc *service, void *arg)
{
    (void)arg;
    if (error && error->status == 0 && service) {
        s_svc_found = true;
        int rc = ble_gattc_disc_chrs_by_uuid(conn_handle, service->start_handle, service->end_handle,
                                             &s_chr_uuid.u, bp_on_chr_disc, NULL);
        if (rc != 0) {
            ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;
    }
    if (!error || error->status != BLE_HS_EDONE || !s_svc_found) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static int bp_on_mtu_done(uint16_t conn_handle, const struct ble_gatt_error *error,
                          uint16_t mtu, void *arg)
{
    (void)error;
    (void)mtu;
    (void)arg;
    int rc = ble_gattc_disc_svc_by_uuid(conn_handle, &s_svc_uuid.u, bp_on_svc_disc, NULL);
    if (rc != 0) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

/* ---------- Advertising, Scanning & Candidate Sustain Logic ---------- */

static void bp_stop_all_radio(void)
{
    if (s_scan_active) {
        ble_gap_disc_cancel();
        s_scan_active = false;
    }
    if (s_adv_active) {
        ble_gap_adv_stop();
        s_adv_active = false;
    }
    if (s_conn_active && s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static void bp_start_adv(bool asleep_mode)
{
    if (!s_ble_synced || should_suspend_radio() || s_conn_active) return;

    if (s_adv_active) {
        ble_gap_adv_stop();
        s_adv_active = false;
    }

    /* Strictly 31-byte legacy ADV payload:
     * Flags (3B) + Complete 128-bit BOGPASS_SERVICE_UUID (18B) + MfgData 0xFFFF + 6B ephem_id (10B).
     * Zero nickname, zero stable bog_id, zero owner/network/MAC data. */
    uint8_t adv[31];
    adv[0] = 2;  adv[1] = BLE_HS_ADV_TYPE_FLAGS; adv[2] = 0x06;
    adv[3] = 17; adv[4] = BLE_HS_ADV_TYPE_COMP_UUIDS128;
    memcpy(adv + 5, s_svc_uuid_bytes, 16);
    adv[21] = 9; adv[22] = BLE_HS_ADV_TYPE_MFG_DATA;
    adv[23] = 0xFF; adv[24] = 0xFF;
    memcpy(adv + 25, s_my_ephem, 6);

    if (ble_gap_adv_set_data(adv, sizeof(adv)) != 0) return;
    /* Clear scan response completely */
    ble_gap_adv_rsp_set_data(NULL, 0);

    struct ble_gap_adv_params ap;
    memset(&ap, 0, sizeof(ap));
    ap.conn_mode = BLE_GAP_CONN_MODE_UND;
    ap.disc_mode = BLE_GAP_DISC_MODE_GEN;
    ap.itvl_min  = asleep_mode ? BP_SLEEP_ADV_MIN : BP_AWAKE_ADV_MIN;
    ap.itvl_max  = asleep_mode ? BP_SLEEP_ADV_MAX : BP_AWAKE_ADV_MAX;

    if (ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, NULL, BLE_HS_FOREVER, &ap, bp_gap_event, NULL) == 0) {
        s_adv_active = true;
        s_adv_asleep_mode = asleep_mode;
    }
}

static bool parse_bogpass_adv(const uint8_t *data, uint8_t len, uint8_t out_ephem[6])
{
    bool has_uuid = false;
    bool has_ephem = false;
    size_t pos = 0;
    while (pos + 1 < len) {
        uint8_t flen = data[pos];
        if (flen == 0 || pos + 1 + flen > len) break;
        uint8_t ftype = data[pos + 1];
        const uint8_t *val = data + pos + 2;
        uint8_t vlen = (uint8_t)(flen - 1);

        if ((ftype == BLE_HS_ADV_TYPE_COMP_UUIDS128 || ftype == BLE_HS_ADV_TYPE_INCOMP_UUIDS128) && vlen >= 16) {
            for (uint8_t off = 0; off + 16 <= vlen; off += 16) {
                if (memcmp(val + off, s_svc_uuid_bytes, 16) == 0) {
                    has_uuid = true;
                    break;
                }
            }
        } else if (ftype == BLE_HS_ADV_TYPE_MFG_DATA && vlen == 8 && val[0] == 0xFF && val[1] == 0xFF) {
            memcpy(out_ephem, val + 2, 6);
            has_ephem = true;
        }
        pos += (size_t)flen + 1;
    }
    return has_uuid && has_ephem;
}

static void on_adv_seen(const struct ble_gap_disc_desc *disc)
{
    if (!disc || disc->rssi < BP_RSSI_THRESHOLD) return;

    uint8_t ephem[6];
    if (!parse_bogpass_adv(disc->data, disc->length_data, ephem)) return;
    if (memcmp(ephem, s_my_ephem, 6) == 0) return; /* ignore self */

    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(10)) != pdTRUE) return;
    int64_t t_ms = now_ms();
    if (is_ephem_skipped_locked(ephem, t_ms)) {
        xSemaphoreGive(s_mtx);
        return;
    }

    int slot = -1;
    int free_slot = -1;
    int oldest_slot = 0;
    for (int i = 0; i < BP_MAX_CANDIDATES; i++) {
        if (s_cands[i].used && memcmp(s_cands[i].ephem_id, ephem, 6) == 0) {
            slot = i;
            break;
        }
        if (!s_cands[i].used && free_slot < 0) free_slot = i;
        if (s_cands[i].last_seen_win < s_cands[oldest_slot].last_seen_win) oldest_slot = i;
    }

    if (slot < 0) {
        slot = (free_slot >= 0) ? free_slot : oldest_slot;
        memset(&s_cands[slot], 0, sizeof(s_cands[slot]));
        s_cands[slot].used = true;
        memcpy(s_cands[slot].ephem_id, ephem, 6);
        s_cands[slot].addr = disc->addr;
        s_cands[slot].best_rssi = disc->rssi;
        s_cands[slot].last_seen_win = s_scan_win_seq;
        s_cands[slot].consec_wins = 1;
    } else {
        s_cands[slot].addr = disc->addr;
        if (disc->rssi > s_cands[slot].best_rssi) s_cands[slot].best_rssi = disc->rssi;
        if (s_cands[slot].last_seen_win == s_scan_win_seq) {
            /* Already counted in this scan window */
        } else if (s_cands[slot].last_seen_win + 1 == s_scan_win_seq) {
            s_cands[slot].last_seen_win = s_scan_win_seq;
            if (s_cands[slot].consec_wins < 255) s_cands[slot].consec_wins++;
        } else {
            s_cands[slot].last_seen_win = s_scan_win_seq;
            s_cands[slot].consec_wins = 1;
        }
    }

    xSemaphoreGive(s_mtx);
}

static void maybe_initiate_handshake(void)
{
    if (!s_ble_synced || s_conn_active || s_scan_active || should_suspend_radio()) return;
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(20)) != pdTRUE) return;

    if (in_global_lockout_locked()) {
        xSemaphoreGive(s_mtx);
        return;
    }

    int64_t t_ms = now_ms();
    int best = -1;
    for (int i = 0; i < BP_MAX_CANDIDATES; i++) {
        if (!s_cands[i].used) continue;
        /* Prune stale candidates not seen in the latest window */
        if (s_cands[i].last_seen_win + 1 < s_scan_win_seq) {
            s_cands[i].used = false;
            continue;
        }
        if (s_cands[i].consec_wins < BP_SUSTAIN_WINDOWS) continue;
        if (is_ephem_skipped_locked(s_cands[i].ephem_id, t_ms)) continue;
        if (t_ms < s_cands[i].defer_until_ms) continue;

        /* Tie-break: lower ephem_id initiates immediately; higher defers 3 s to avoid collisions */
        if (memcmp(s_my_ephem, s_cands[i].ephem_id, 6) > 0 && s_cands[i].defer_until_ms == 0) {
            s_cands[i].defer_until_ms = t_ms + 3000LL;
            continue;
        }
        if (best < 0 || s_cands[i].best_rssi > s_cands[best].best_rssi) {
            best = i;
        }
    }

    if (best < 0) {
        xSemaphoreGive(s_mtx);
        return;
    }

    ble_addr_t target_addr = s_cands[best].addr;
    memcpy(s_conn_peer_ephem, s_cands[best].ephem_id, 6);
    /* Short retry backoff so a failing peer doesn't get hammered */
    s_cands[best].defer_until_ms = t_ms + 20000LL;
    xSemaphoreGive(s_mtx);

    /* Stop advertising briefly while connecting as central */
    if (s_adv_active) {
        ble_gap_adv_stop();
        s_adv_active = false;
    }

    struct ble_gap_conn_params cp;
    memset(&cp, 0, sizeof(cp));
    cp.scan_itvl = 0x0020;
    cp.scan_window = 0x0018;
    cp.itvl_min = 12;   /* 15 ms: fast < 1 s handshake */
    cp.itvl_max = 24;   /* 30 ms */
    cp.latency = 0;
    cp.supervision_timeout = 200; /* 2 s */

    s_conn_has_peer_wire = false;
    s_svc_found = false;
    s_peer_chr_val_handle = 0;
    int rc = ble_gap_connect(BLE_OWN_ADDR_RANDOM, &target_addr, 1500, &cp, bp_gap_event, NULL);
    if (rc == 0) {
        s_conn_active = true;
        s_conn_is_central = true;
        s_conn_start_ms = now_ms();
    } else {
        /* Resume advertising if connect failed to start */
        bool asleep = (power_get_status()->sleep_state == PWR_DISPLAY_OFF);
        bp_start_adv(asleep);
    }
}

static void bp_start_scan(bool asleep_mode)
{
    if (!s_ble_synced || s_scan_active || s_conn_active || should_suspend_radio()) return;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(10)) == pdTRUE) {
        bool locked = in_global_lockout_locked();
        xSemaphoreGive(s_mtx);
        if (locked) return;
    }

    s_scan_win_seq++;
    struct ble_gap_disc_params dp;
    memset(&dp, 0, sizeof(dp));
    dp.passive = 1;               /* passive scan: no SCAN_REQ traffic, lower power */
    dp.filter_duplicates = 0;     /* track best RSSI across window */
    dp.itvl = 160;                /* 100 ms */
    dp.window = asleep_mode ? 80 : 48; /* yields >= 50-70% airtime to Wi-Fi */

    int32_t dur_ms = asleep_mode ? BP_SLEEP_SCAN_DUR_MS : BP_AWAKE_SCAN_DUR_MS;
    if (ble_gap_disc(BLE_OWN_ADDR_RANDOM, dur_ms, &dp, bp_gap_event, NULL) == 0) {
        s_scan_active = true;
        s_last_scan_ms = now_ms();
        s_first_scan_done = true;
    }
}

/* ---------- NimBLE GAP Event Handler ---------- */

static int bp_gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        on_adv_seen(&ev->disc);
        break;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        s_scan_active = false;
        maybe_initiate_handshake();
        break;

    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn_active = true;
            s_conn_handle = ev->connect.conn_handle;
            s_conn_start_ms = now_ms();
            s_adv_active = false;
            if (should_suspend_radio()) {
                ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }
            if (s_conn_is_central) {
                if (ble_gattc_exchange_mtu(s_conn_handle, bp_on_mtu_done, NULL) != 0) {
                    ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                }
            }
        } else {
            s_conn_active = false;
            s_conn_is_central = false;
            s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            if (!should_suspend_radio()) {
                bp_start_adv(power_get_status()->sleep_state == PWR_DISPLAY_OFF);
            }
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        s_conn_active = false;
        s_conn_is_central = false;
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        s_peer_chr_val_handle = 0;
        s_conn_has_peer_wire = false;
        if (!should_suspend_radio()) {
            bp_start_adv(power_get_status()->sleep_state == PWR_DISPLAY_OFF);
        }
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        s_adv_active = false;
        if (!should_suspend_radio() && !s_conn_active) {
            bp_start_adv(power_get_status()->sleep_state == PWR_DISPLAY_OFF);
        }
        break;

    default:
        break;
    }
    return 0;
}

static void bp_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE reset (reason=%d)", reason);
    s_ble_synced = false;
    s_adv_active = false;
    s_scan_active = false;
    s_conn_active = false;
    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
}

static void bp_on_sync(void)
{
    rotate_ephemeral_identity(true);
    s_ble_synced = true;
    ESP_LOGI(TAG, "BogPass BLE synced (svc=%s)", BOGPASS_SERVICE_UUID_STR);
    if (!should_suspend_radio()) {
        bp_start_adv(power_get_status()->sleep_state == PWR_DISPLAY_OFF);
    }
}

static void bp_host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* Lightweight duty-cycle supervisor task (runs every 500 ms on Core 0) */
static void bp_sched_task(void *arg)
{
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!s_ble_synced) continue;

        /* Hard 2 s connection watchdog so a stalled peer never holds the radio */
        if (s_conn_active && (now_ms() - s_conn_start_ms) >= BP_CONN_TIMEOUT_MS) {
            if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
                ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            } else {
                ble_gap_conn_cancel();
                s_conn_active = false;
                s_conn_is_central = false;
            }
            continue;
        }

        if (should_suspend_radio()) {
            bp_stop_all_radio();
            s_config_dirty = false;
            continue;
        }

        bool asleep = (power_get_status()->sleep_state == PWR_DISPLAY_OFF);
        bool force_rot = s_force_rotate;
        s_force_rotate = false;
        bool rotated = rotate_ephemeral_identity(force_rot);

        if (!s_conn_active) {
            if (!s_adv_active || s_adv_asleep_mode != asleep || rotated || s_config_dirty) {
                s_config_dirty = false;
                bp_start_adv(asleep);
            }
            if (!s_scan_active) {
                int64_t period_ms = asleep ? BP_SLEEP_SCAN_PERIOD_MS : BP_AWAKE_SCAN_PERIOD_MS;
                int64_t elapsed = now_ms() - s_last_scan_ms;
                if ((!s_first_scan_done && elapsed >= 1000LL) || elapsed >= period_ms) {
                    bp_start_scan(asleep);
                } else {
                    /* Retry deferred tie-broken candidates if their 3 s wait elapsed */
                    maybe_initiate_handshake();
                }
            }
        }
    }
}

/* ---------- Public API ---------- */

void bogpass_init(void)
{
    psa_crypto_init();
    s_mtx = xSemaphoreCreateMutex();
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        passport_load_nvs_locked();
        xSemaphoreGive(s_mtx);
    }

    esp_err_t ret = nimble_port_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed (%s) — BogPass radio disabled", esp_err_to_name(ret));
        return;
    }

    ble_hs_cfg.reset_cb = bp_on_reset;
    ble_hs_cfg.sync_cb  = bp_on_sync;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("Bog");
    ble_att_set_preferred_mtu(128);

    int rc = ble_gatts_count_cfg(s_gatt_svcs);
    if (rc == 0) rc = ble_gatts_add_svcs(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT service registration failed (%d)", rc);
        return;
    }

    s_last_scan_ms = now_ms();
    nimble_port_freertos_init(bp_host_task);
    xTaskCreatePinnedToCore(bp_sched_task, "bog_bp", 3072, NULL, 3, NULL, 0);
}

void bogpass_notify_config_changed(void)
{
    s_config_dirty = true;
}

bool bogpass_consume_awake_reveal(char *peer_nick, size_t nick_sz)
{
    if (!s_awake_reveal_pending) return false;
    bool got = false;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(15)) == pdTRUE) {
        if (s_awake_reveal_pending) {
            s_awake_reveal_pending = false;
            if (peer_nick && nick_sz) strlcpy(peer_nick, s_awake_reveal_nick, nick_sz);
            got = true;
        }
        xSemaphoreGive(s_mtx);
    }
    return got;
}

bool bogpass_consume_sleep_reveal(char *peer_nick, size_t nick_sz)
{
    if (!s_sleep_reveal_pending) return false;
    bool got = false;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(15)) == pdTRUE) {
        if (s_sleep_reveal_pending) {
            s_sleep_reveal_pending = false;
            if (peer_nick && nick_sz) strlcpy(peer_nick, s_sleep_reveal_nick, nick_sz);
            got = true;
        }
        xSemaphoreGive(s_mtx);
    }
    return got;
}

int bogpass_get_passport_count(void)
{
    int cnt = 0;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        cnt = s_entry_count;
        xSemaphoreGive(s_mtx);
    }
    return cnt;
}

int bogpass_copy_entries(bogpass_entry_t *out, int max_entries)
{
    if (!out || max_entries <= 0) return 0;
    int n = 0;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        n = (s_entry_count < max_entries) ? s_entry_count : max_entries;
        if (n > 0) memcpy(out, s_entries, (size_t)n * sizeof(bogpass_entry_t));
        xSemaphoreGive(s_mtx);
    }
    return n;
}

bool bogpass_forget_entry_hex(const char *hex_id_32)
{
    uint8_t target[16];
    if (!hex_to_id(hex_id_32, target)) return false;

    bool found = false;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        int idx = find_entry_locked(target);
        if (idx >= 0) {
            for (int i = idx; i + 1 < s_entry_count; i++) {
                s_entries[i] = s_entries[i + 1];
                s_entry_mono_s[i] = s_entry_mono_s[i + 1];
            }
            s_entry_count--;
            memset(&s_entries[s_entry_count], 0, sizeof(s_entries[0]));
            s_entry_mono_s[s_entry_count] = -1000000LL;
            /* Clear ephemeral skip cache & global lockout so forgotten pair can meet fresh */
            memset(s_skip, 0, sizeof(s_skip));
            s_last_handshake_s = -1000000LL;
            passport_save_nvs_locked();
            found = true;
        }
        xSemaphoreGive(s_mtx);
    }
    return found;
}

void bogpass_reset_identity(void)
{
    storage_regen_bog_id();
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_entry_count = 0;
        memset(s_entries, 0, sizeof(s_entries));
        for (int i = 0; i < BOGPASS_MAX_ENTRIES; i++) s_entry_mono_s[i] = -1000000LL;
        memset(s_cands, 0, sizeof(s_cands));
        memset(s_skip, 0, sizeof(s_skip));
        s_last_handshake_s = -1000000LL;
        s_awake_reveal_pending = false;
        s_sleep_reveal_pending = false;
        passport_save_nvs_locked();
        xSemaphoreGive(s_mtx);
    }
    s_force_rotate = true;
    s_config_dirty = true;
    ESP_LOGI(TAG, "BogPass identity regenerated & passport cleared");
}

void bogpass_get_status(bogpass_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->enabled     = storage_get()->bogpass_enabled;
    out->suspended   = should_suspend_radio();
    out->advertising = s_adv_active;
    out->scanning    = s_scan_active;
    memcpy(out->ephem_id, s_my_ephem, 6);

    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        out->passport_count = s_entry_count;
        int64_t diff = now_s() - s_last_handshake_s;
        if (diff < BP_GLOBAL_LOCKOUT_S) {
            out->in_cooldown = true;
            out->cooldown_rem_s = (uint32_t)(BP_GLOBAL_LOCKOUT_S - diff);
        }
        for (int i = 0; i < s_entry_count; i++) {
            if (s_entries[i].peer_total_met > out->highest_peer_met) {
                out->highest_peer_met = s_entries[i].peer_total_met;
                strlcpy(out->highest_peer_nick, s_entries[i].nickname, sizeof(out->highest_peer_nick));
            }
        }
        xSemaphoreGive(s_mtx);
    }
}
