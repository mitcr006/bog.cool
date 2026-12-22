#pragma once

#include "fidgets/fidget.h"
#include "core/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns the fidget_desc_t for custom slot 0..BOG_MAX_CUSTOM-1 (or NULL if out of range / unused). */
const fidget_desc_t *fidget_custom_get_desc(int slot);

/* Refresh cached names & accent colours from storage_get()->custom[]. */
void fidget_custom_sync_descs(void);

#ifdef __cplusplus
}
#endif
