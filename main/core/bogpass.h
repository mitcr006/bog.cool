#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Unique v4 UUIDs dedicated strictly to BogPass */
#define BOGPASS_SERVICE_UUID_STR "7f3c9a42-6e1b-4c8d-9a5e-2b4d8f1c3e7a"
#define BOGPASS_CHAR_UUID_STR    "7f3c9a43-6e1b-4c8d-9a5e-2b4d8f1c3e7a"

#define BOGPASS_PROTO_VER        1
#define BOGPASS_MAX_ENTRIES      100
#define BOGPASS_FAV_MAX          15

typedef struct __attribute__((packed)) {
    uint8_t  bog_id[16];
    char     nickname[13];      /* max 12 printable ASCII chars + NUL */
    char     fav_fidget[16];    /* max 15 printable ASCII chars + NUL */
    uint32_t first_met_ts;      /* unix epoch seconds (0 if met while offline) */
    uint32_t last_met_ts;       /* unix epoch seconds (0 if met while offline) */
    uint16_t meet_count;        /* times this specific Bog was met */
    uint16_t peer_total_met;    /* peer's reported total Bogs met */
    uint8_t  reserved[3];       /* pad to 60 bytes */
} bogpass_entry_t;

_Static_assert(sizeof(bogpass_entry_t) == 60, "bogpass_entry_t NVS layout changed");

typedef struct {
    bool     enabled;
    bool     suspended;
    bool     advertising;
    bool     scanning;
    bool     in_cooldown;
    uint32_t cooldown_rem_s;
    int      passport_count;
    uint16_t highest_peer_met;
    char     highest_peer_nick[13];
    uint8_t  ephem_id[6];
} bogpass_status_t;

void bogpass_init(void);
void bogpass_notify_config_changed(void);

/* Reveal notifications polled by nav_tick on Core 1 */
bool bogpass_consume_awake_reveal(char *peer_nick, size_t nick_sz);
bool bogpass_consume_sleep_reveal(char *peer_nick, size_t nick_sz);

/* Thread-safe Passport queries & mutations for Bog Studio */
int  bogpass_get_passport_count(void);
int  bogpass_copy_entries(bogpass_entry_t *out, int max_entries);
bool bogpass_forget_entry_hex(const char *hex_id_32);
void bogpass_reset_identity(void);
void bogpass_get_status(bogpass_status_t *out);

/* Utility: format 16-byte UUID as 32 lowercase hex chars */
void bogpass_id_to_hex(const uint8_t id[16], char out[33]);

#ifdef __cplusplus
}
#endif
