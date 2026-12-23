#pragma once

#include "fidgets/fidget.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Canonical (full 32-item) table */
int fidget_catalogue_total_count(void);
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
