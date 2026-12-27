#include "fidgets/fidget_catalogue.h"
#include "fidgets/fidget_custom.h"
#include "core/storage.h"
#include <stddef.h>

/* Original 16 */
extern const fidget_desc_t g_fidget_ball;
extern const fidget_desc_t g_fidget_spinner;
extern const fidget_desc_t g_fidget_ratchet;
extern const fidget_desc_t g_fidget_spring;
extern const fidget_desc_t g_fidget_slider;
extern const fidget_desc_t g_fidget_cradle;
extern const fidget_desc_t g_fidget_spiral;
extern const fidget_desc_t g_fidget_zipper;
extern const fidget_desc_t g_fidget_glass;
extern const fidget_desc_t g_fidget_bendy;
extern const fidget_desc_t g_fidget_ripples;
extern const fidget_desc_t g_fidget_loader;
extern const fidget_desc_t g_fidget_lightning;
extern const fidget_desc_t g_fidget_sand;
extern const fidget_desc_t g_fidget_lighter;
extern const fidget_desc_t g_fidget_flappy;

/* 16 New: Utilities, Tactile, Tilt-Driven & Calm/ASMR */
extern const fidget_desc_t g_fidget_stopwatch;
extern const fidget_desc_t g_fidget_timer;
extern const fidget_desc_t g_fidget_dice;
extern const fidget_desc_t g_fidget_coin;
extern const fidget_desc_t g_fidget_clicker;
extern const fidget_desc_t g_fidget_breathe;
extern const fidget_desc_t g_fidget_bubbles;
extern const fidget_desc_t g_fidget_jelly;
extern const fidget_desc_t g_fidget_dominoes;
extern const fidget_desc_t g_fidget_snowglobe;
extern const fidget_desc_t g_fidget_labyrinth;
extern const fidget_desc_t g_fidget_hourglass;
extern const fidget_desc_t g_fidget_rain;
extern const fidget_desc_t g_fidget_kaleidoscope;
extern const fidget_desc_t g_fidget_fireflies;
extern const fidget_desc_t g_fidget_zen_rake;
extern const fidget_desc_t g_fidget_gold_bubbles;
extern const fidget_desc_t g_fidget_pool;

typedef struct {
    uint8_t              id;
    const fidget_desc_t *desc;
    const char          *category;
    bool                 default_enabled;
    uint32_t             unlock_flag;
    uint32_t             unlock_taps;
} cat_entry_t;

/* Single source of truth for all built-in & unlockable fidgets.
 * Every count, mask, layout, and lookup is derived from sizeof(s_catalogue).
 * Adding a new built-in fidget only requires appending one row here (choosing any
 * unused canonical ID 0..63 outside the reserved custom slots 32..39). */
static const cat_entry_t s_catalogue[] = {
    {  0, &g_fidget_ball,         "Classic", true,  0,                       0 },
    {  1, &g_fidget_spinner,      "Classic", true,  0,                       0 },
    {  2, &g_fidget_ratchet,      "Classic", true,  0,                       0 },
    {  3, &g_fidget_spring,       "Classic", true,  0,                       0 },
    {  4, &g_fidget_slider,       "Classic", true,  0,                       0 },
    {  5, &g_fidget_cradle,       "Classic", true,  0,                       0 },
    {  6, &g_fidget_spiral,       "IMU",     true,  0,                       0 },
    {  7, &g_fidget_zipper,       "Tactile", true,  0,                       0 },
    {  8, &g_fidget_glass,        "Tactile", true,  0,                       0 },
    {  9, &g_fidget_bendy,        "Tactile", true,  0,                       0 },
    { 10, &g_fidget_ripples,      "Calm",    true,  0,                       0 },
    { 11, &g_fidget_loader,       "Classic", true,  0,                       0 },
    { 12, &g_fidget_lightning,    "Tactile", true,  0,                       0 },
    { 13, &g_fidget_sand,         "IMU",     true,  0,                       0 },
    { 14, &g_fidget_lighter,      "IMU",     true,  0,                       0 },
    { 15, &g_fidget_flappy,       "Games",   true,  0,                       0 },
    { 16, &g_fidget_stopwatch,    "Utility", true,  0,                       0 },
    { 17, &g_fidget_timer,        "Utility", true,  0,                       0 },
    { 18, &g_fidget_dice,         "Utility", true,  0,                       0 },
    { 19, &g_fidget_coin,         "Utility", true,  0,                       0 },
    { 20, &g_fidget_clicker,      "Utility", true,  0,                       0 },
    { 21, &g_fidget_breathe,      "Calm",    true,  0,                       0 },
    { 22, &g_fidget_bubbles,      "Tactile", true,  0,                       0 },
    { 23, &g_fidget_jelly,        "Tactile", true,  0,                       0 },
    { 24, &g_fidget_dominoes,     "Tactile", true,  0,                       0 },
    { 25, &g_fidget_snowglobe,    "IMU",     true,  0,                       0 },
    { 26, &g_fidget_labyrinth,    "IMU",     true,  0,                       0 },
    { 27, &g_fidget_hourglass,    "IMU",     true,  0,                       0 },
    { 28, &g_fidget_rain,         "Calm",    true,  0,                       0 },
    { 29, &g_fidget_kaleidoscope, "Calm",    true,  0,                       0 },
    { 30, &g_fidget_fireflies,    "Calm",    true,  0,                       0 },
    { 31, &g_fidget_zen_rake,     "Calm",    true,  0,                       0 },
    { BOG_POOL_ID,         &g_fidget_pool,         "Games",   true,  0,                       0 },
    { BOG_GOLD_BUBBLES_ID, &g_fidget_gold_bubbles, "Tactile", false, BOG_UNLOCK_GOLD_BUBBLES, BOG_TAPS_GOLD_BUBBLES },
};

#define CATALOGUE_REG_COUNT ((int)(sizeof(s_catalogue) / sizeof(s_catalogue[0])))

_Static_assert(CATALOGUE_REG_COUNT + BOG_MAX_CUSTOM <= BOG_MAX_FIDGETS,
               "Registered + custom fidget count exceeds BOG_MAX_FIDGETS bitmask capacity");

static uint8_t s_active_ids[BOG_MAX_FIDGETS];
static int s_active_count = 0;
static uint8_t s_cycle_ids[BOG_MAX_FIDGETS];
static int s_cycle_count = 0;

static const cat_entry_t *find_registered(int id)
{
    if (id < 0 || id >= BOG_MAX_FIDGETS) return NULL;
    for (int i = 0; i < CATALOGUE_REG_COUNT; i++) {
        if ((int)s_catalogue[i].id == id) {
            return &s_catalogue[i];
        }
    }
    return NULL;
}

int fidget_catalogue_registered_count(void)
{
    return CATALOGUE_REG_COUNT;
}

int fidget_catalogue_registered_id(int reg_idx)
{
    if (reg_idx < 0 || reg_idx >= CATALOGUE_REG_COUNT) return -1;
    return (int)s_catalogue[reg_idx].id;
}

int fidget_catalogue_total_count(void)
{
    return CATALOGUE_REG_COUNT + BOG_MAX_CUSTOM;
}

bool fidget_catalogue_is_builtin(int id)
{
    return find_registered(id) != NULL;
}

bool fidget_catalogue_is_valid_id(int id)
{
    return BOG_IS_CUSTOM_ID(id) || (find_registered(id) != NULL);
}

bool fidget_catalogue_is_unlockable(int id, uint32_t *out_flag, uint32_t *out_taps)
{
    const cat_entry_t *e = find_registered(id);
    if (!e || e->unlock_flag == 0) return false;
    if (out_flag) *out_flag = e->unlock_flag;
    if (out_taps) *out_taps = e->unlock_taps;
    return true;
}

bool fidget_catalogue_is_unlocked(int id)
{
    const cat_entry_t *e = find_registered(id);
    if (!e) return BOG_IS_CUSTOM_ID(id);
    if (e->unlock_flag == 0) return true;
    return storage_has_unlock(e->unlock_flag);
}

uint64_t fidget_catalogue_default_enabled_mask(void)
{
    uint64_t mask = 0ULL;
    for (int i = 0; i < CATALOGUE_REG_COUNT; i++) {
        if (s_catalogue[i].default_enabled && s_catalogue[i].id < BOG_MAX_FIDGETS) {
            mask |= (1ULL << s_catalogue[i].id);
        }
    }
    return mask;
}

uint64_t fidget_catalogue_all_builtin_mask(void)
{
    uint64_t mask = 0ULL;
    for (int i = 0; i < CATALOGUE_REG_COUNT; i++) {
        if (s_catalogue[i].id < BOG_MAX_FIDGETS) {
            mask |= (1ULL << s_catalogue[i].id);
        }
    }
    return mask;
}

const fidget_desc_t *fidget_catalogue_get_by_id(int id)
{
    if (BOG_IS_CUSTOM_ID(id)) {
        return fidget_custom_get_desc(BOG_CUSTOM_SLOT(id));
    }
    const cat_entry_t *e = find_registered(id);
    return e ? e->desc : NULL;
}

const char *fidget_catalogue_category_by_id(int id)
{
    if (BOG_IS_CUSTOM_ID(id)) {
        return "Custom";
    }
    const cat_entry_t *e = find_registered(id);
    return e ? e->category : "";
}

void fidget_catalogue_rebuild_active(void)
{
    fidget_custom_sync_descs();
    const bog_config_t *cfg = storage_get();
    int cnt = 0;
    for (int i = 0; i < cfg->fidget_order_count && i < BOG_MAX_FIDGETS; i++) {
        uint8_t id = cfg->fidget_order[i];
        if (id >= BOG_MAX_FIDGETS) continue;
        if (!fidget_catalogue_is_unlocked(id)) continue;
        if ((cfg->fidget_enabled_mask & (1ULL << id)) != 0 &&
            fidget_catalogue_get_by_id(id) != NULL) {
            s_active_ids[cnt++] = id;
        }
    }
    s_active_count = cnt;

    /* Build button-control favourites cycle: starred enabled fidgets in Studio order (capped at 12),
     * falling back to ALL enabled fidgets when no enabled favourites are starred. */
    int fav_cnt = 0;
    for (int i = 0; i < s_active_count && fav_cnt < BOG_MAX_FAVOURITES; i++) {
        uint8_t id = s_active_ids[i];
        if ((cfg->fidget_fav_mask & (1ULL << id)) != 0) {
            s_cycle_ids[fav_cnt++] = id;
        }
    }
    if (fav_cnt > 0) {
        s_cycle_count = fav_cnt;
    } else {
        for (int i = 0; i < s_active_count; i++) {
            s_cycle_ids[i] = s_active_ids[i];
        }
        s_cycle_count = s_active_count;
    }
}

int fidget_catalogue_active_count(void)
{
    return s_active_count;
}

const fidget_desc_t *fidget_catalogue_get_active(int active_idx)
{
    if (active_idx < 0 || active_idx >= s_active_count) return NULL;
    return fidget_catalogue_get_by_id(s_active_ids[active_idx]);
}

int fidget_catalogue_active_id(int active_idx)
{
    if (active_idx < 0 || active_idx >= s_active_count) return -1;
    return (int)s_active_ids[active_idx];
}

int fidget_catalogue_find_active_slot(int canonical_id)
{
    for (int i = 0; i < s_active_count; i++) {
        if ((int)s_active_ids[i] == canonical_id) return i;
    }
    return -1;
}

int fidget_catalogue_cycle_count(void)
{
    return s_cycle_count;
}

int fidget_catalogue_cycle_id(int cycle_idx)
{
    if (cycle_idx < 0 || cycle_idx >= s_cycle_count) return -1;
    return (int)s_cycle_ids[cycle_idx];
}

int fidget_catalogue_find_cycle_slot(int canonical_id)
{
    for (int i = 0; i < s_cycle_count; i++) {
        if ((int)s_cycle_ids[i] == canonical_id) return i;
    }
    return -1;
}
