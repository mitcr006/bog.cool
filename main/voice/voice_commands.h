#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int         cmd_id;
    const char *phrase;
} voice_phrase_entry_t;

/* Returns the static phrase table for esp-sr MultiNet 7 English registration. */
const voice_phrase_entry_t *voice_commands_table(int *out_count);

/* Pre-compute flite_g2p phoneme signatures for the compositional voice parser.
 * Call once after MultiNet 7 is initialized (on voice_task). */
void voice_commands_init_phonemes(void);

/* Execute a recognized exact MultiNet command_id on the main UI thread.
 * Writes a short uppercase status string to toast_out. Returns true on success. */
bool voice_commands_execute(int cmd_id, char *toast_out, size_t toast_sz);

/* Compositional fallback: parse MultiNet 7's continuous English phoneme stream
 * (raw_string) for colors + modifiers + fidget concepts (e.g. "a blue pink lava lamp")
 * or fuzzy built-in fidget/control matches (e.g. "open spinner").
 * Must be called on the main UI thread. Returns true if a command was understood. */
bool voice_commands_execute_phonemes(const char *raw_phonemes, char *toast_out, size_t toast_sz);

#ifdef __cplusplus
}
#endif
