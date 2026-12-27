#pragma once

#include "fidgets/fidget.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Dynamic registry of all built-in + unlockable fidgets (derived from s_registered[]) */
int fidget_catalogue_registered_count(void);
int fidget_catalogue_registered_id(int reg_idx);
int fidget_catalogue_total_count(void);
bool fidget_catalogue_is_builtin(int id);
bool fidget_catalogue_is_valid_id(int id);
bool fidget_catalogue_is_unlockable(int id, uint32_t *out_flag, uint32_t *out_taps);
bool fidget_catalogue_is_unlocked(int id);
uint64_t fidget_catalogue_default_enabled_mask(void);
uint64_t fidget_catalogue_all_builtin_mask(void);

const fidget_desc_t *fidget_catalogue_get_by_id(int id);
const char *fidget_catalogue_category_by_id(int id);

/* Active (user-ordered & enabled-filtered) catalogue used by swipe navigation */
void fidget_catalogue_rebuild_active(void);
int fidget_catalogue_active_count(void);
const fidget_desc_t *fidget_catalogue_get_active(int active_idx);
int fidget_catalogue_active_id(int active_idx);
int fidget_catalogue_find_active_slot(int canonical_id);

/* Favourites cycle (Studio order, enabled starred fidgets capped at 12; falls back to all enabled) */
int fidget_catalogue_cycle_count(void);
int fidget_catalogue_cycle_id(int cycle_idx);
int fidget_catalogue_find_cycle_slot(int canonical_id);

#ifdef __cplusplus
}
#endif
