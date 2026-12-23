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
extern const fidget_desc_t g_fidget_simon;
extern const fidget_desc_t g_fidget_gold_bubbles;

typedef struct {
    const fidget_desc_t *desc;
    const char *category;
} cat_entry_t;

static const cat_entry_t s_catalogue[] = {
    { &g_fidget_ball,         "Classic" },
    { &g_fidget_spinner,      "Classic" },
    { &g_fidget_ratchet,      "Classic" },
    { &g_fidget_spring,       "Classic" },
    { &g_fidget_slider,       "Classic" },
    { &g_fidget_cradle,       "Classic" },
    { &g_fidget_spiral,       "IMU"     },
    { &g_fidget_zipper,       "Tactile" },
    { &g_fidget_glass,        "Tactile" },
    { &g_fidget_bendy,        "Tactile" },
    { &g_fidget_ripples,      "Calm"    },
    { &g_fidget_loader,       "Classic" },
    { &g_fidget_lightning,    "Tactile" },
    { &g_fidget_sand,         "IMU"     },
    { &g_fidget_lighter,      "IMU"     },
    { &g_fidget_flappy,       "Games"   },
    { &g_fidget_stopwatch,    "Utility" },
    { &g_fidget_timer,        "Utility" },
    { &g_fidget_dice,         "Utility" },
    { &g_fidget_coin,         "Utility" },
    { &g_fidget_clicker,      "Utility" },
    { &g_fidget_breathe,      "Calm"    },
    { &g_fidget_bubbles,      "Tactile" },
    { &g_fidget_jelly,        "Tactile" },
    { &g_fidget_dominoes,     "Tactile" },
    { &g_fidget_snowglobe,    "IMU"     },
    { &g_fidget_labyrinth,    "IMU"     },
    { &g_fidget_hourglass,    "IMU"     },
    { &g_fidget_rain,         "Calm"    },
    { &g_fidget_kaleidoscope, "Calm"    },
    { &g_fidget_fireflies,    "Calm"    },
    { &g_fidget_simon,        "Games"   },
};

static uint8_t s_active_ids[BOG_MAX_FIDGETS];
static int s_active_count = 0;
static uint8_t s_cycle_ids[BOG_MAX_FIDGETS];
static int s_cycle_count = 0;

int fidget_catalogue_total_count(void)
{
    return BOG_MAX_FIDGETS;
}

const fidget_desc_t *fidget_catalogue_get_by_id(int id)
{
    if (id >= 0 && id < BOG_BUILTIN_FIDGETS) {
        return s_catalogue[id].desc;
    }
    if (id >= BOG_BUILTIN_FIDGETS && id < BOG_BUILTIN_FIDGETS + BOG_MAX_CUSTOM) {
        return fidget_custom_get_desc(id - BOG_BUILTIN_FIDGETS);
    }
    if (id == BOG_GOLD_BUBBLES_ID) {
        return &g_fidget_gold_bubbles;
    }
    return NULL;
}

const char *fidget_catalogue_category_by_id(int id)
{
    if (id >= 0 && id < BOG_BUILTIN_FIDGETS) {
        return s_catalogue[id].category;
    }
    if (id >= BOG_BUILTIN_FIDGETS && id < BOG_BUILTIN_FIDGETS + BOG_MAX_CUSTOM) {
        return "Custom";
    }
    if (id == BOG_GOLD_BUBBLES_ID) {
        return "Tactile";
    }
    return "";
}

void fidget_catalogue_rebuild_active(void)
{
    fidget_custom_sync_descs();
    const bog_config_t *cfg = storage_get();
    bool gold_ok = storage_has_unlock(BOG_UNLOCK_GOLD_BUBBLES);
    int cnt = 0;
    for (int i = 0; i < BOG_MAX_FIDGETS; i++) {
        uint8_t id = cfg->fidget_order[i];
        if (id == BOG_GOLD_BUBBLES_ID && !gold_ok) continue;
        if (id < BOG_MAX_FIDGETS &&
            (cfg->fidget_enabled_mask & (1ULL << id)) != 0 &&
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
