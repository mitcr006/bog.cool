#include "voice/voice_commands.h"
#include "audio/audio_engine.h"
#include "core/display_hw.h"
#include "core/power.h"
#include "core/haptics.h"
#include "core/nav.h"
#include "core/storage.h"
#include "face/face_engine.h"
#include "fidgets/fidget_catalogue.h"
#include "fidgets/fidget_custom.h"
#include "flite_g2p.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "bog_voice_cmd";

/* Command IDs (must be >= 1 for esp-sr MultiNet) */
enum {
    /* --- Category A: Voice Fidget Creation (1..39) --- */
    VCMD_MAKE_LAVA_LAMP = 1,
    VCMD_MAKE_CAMPFIRE,
    VCMD_MAKE_NEON_RAIN,
    VCMD_MAKE_MARBLES,
    VCMD_MAKE_GALAXY,
    VCMD_MAKE_FIREFLIES,
    VCMD_MAKE_BUBBLES,
    VCMD_MAKE_TRAMPOLINE,
    VCMD_MAKE_LIGHTNING,
    VCMD_MAKE_GUITAR,
    VCMD_MAKE_SAFE_DIAL,
    VCMD_MAKE_CONFETTI,
    VCMD_MAKE_OCEAN_WAVES,
    VCMD_MAKE_SNOWFLAKES,
    VCMD_MAKE_HEARTS,
    VCMD_MAKE_SLIME,
    VCMD_MAKE_FIREWORKS,
    VCMD_MAKE_MANDALA,
    VCMD_MAKE_MATRIX_RAIN,
    VCMD_MAKE_NEON_WHEEL,
    VCMD_MAKE_DINOSAUR,
    VCMD_MAKE_SURPRISE,

    /* --- Category B: Live Remix / Modifiers (40..59) --- */
    VCMD_COLOR_GREEN = 40,
    VCMD_COLOR_PINK,
    VCMD_COLOR_BLUE,
    VCMD_COLOR_PURPLE,
    VCMD_COLOR_GOLD,
    VCMD_COLOR_ORANGE,
    VCMD_COLOR_RED,
    VCMD_COLOR_CYAN,
    VCMD_MOD_FASTER,
    VCMD_MOD_SLOWER,
    VCMD_MOD_BIGGER,
    VCMD_MOD_SMALLER,
    VCMD_MOD_MORE_GLOW,

    /* --- Category C: Launch Built-in Fidgets (100..149) --- */
    VCMD_OPEN_BALL = 100,
    VCMD_OPEN_SPINNER,
    VCMD_OPEN_RATCHET,
    VCMD_OPEN_SPRING,
    VCMD_OPEN_SLIDER,
    VCMD_OPEN_CRADLE,
    VCMD_OPEN_SPIRAL,
    VCMD_OPEN_ZIPPER,
    VCMD_OPEN_GLASS,
    VCMD_OPEN_BENDY,
    VCMD_OPEN_RIPPLES,
    VCMD_OPEN_LOADER,
    VCMD_OPEN_LIGHTNING,
    VCMD_OPEN_SAND,
    VCMD_OPEN_LIGHTER,
    VCMD_OPEN_FLAPPY,
    VCMD_OPEN_STOPWATCH,
    VCMD_OPEN_TIMER,
    VCMD_OPEN_DICE,
    VCMD_OPEN_COIN,
    VCMD_OPEN_CLICKER,
    VCMD_OPEN_BREATHE,
    VCMD_OPEN_BUBBLES,
    VCMD_OPEN_JELLY,
    VCMD_OPEN_DOMINOES,
    VCMD_OPEN_SNOWGLOBE,
    VCMD_OPEN_LABYRINTH,
    VCMD_OPEN_HOURGLASS,
    VCMD_OPEN_RAIN,
    VCMD_OPEN_KALEIDOSCOPE,
    VCMD_OPEN_FIREFLIES,
    VCMD_OPEN_ZEN_RAKE,
    VCMD_OPEN_POOL,

    /* --- Category D: Bog Navigation, Settings & Face (200..220) --- */
    VCMD_GO_HOME = 200,
    VCMD_OPEN_GRID,
    VCMD_MUTE,
    VCMD_UNMUTE,
    VCMD_VOL_UP,
    VCMD_VOL_DOWN,
    VCMD_BRIGHT_UP,
    VCMD_BRIGHT_DOWN,
    VCMD_HAPTICS_ON,
    VCMD_HAPTICS_OFF,
    VCMD_SAY_HELLO,
    VCMD_LAUGH,
};

/* Clean lowercase ASCII English phrases for MultiNet 7 (flite_g2p). */
static const voice_phrase_entry_t s_phrases[] = {
    /* Make custom fidgets */
    { VCMD_MAKE_LAVA_LAMP,   "make a lava lamp" },
    { VCMD_MAKE_LAVA_LAMP,   "lava lamp" },
    { VCMD_MAKE_CAMPFIRE,    "make a campfire" },
    { VCMD_MAKE_CAMPFIRE,    "campfire" },
    { VCMD_MAKE_NEON_RAIN,   "make neon rain" },
    { VCMD_MAKE_NEON_RAIN,   "make raindrops" },
    { VCMD_MAKE_MARBLES,     "make marbles" },
    { VCMD_MAKE_MARBLES,     "make bouncing marbles" },
    { VCMD_MAKE_GALAXY,      "make a galaxy" },
    { VCMD_MAKE_GALAXY,      "make starry orbits" },
    { VCMD_MAKE_GALAXY,      "make planets" },
    { VCMD_MAKE_FIREFLIES,   "make a firefly jar" },
    { VCMD_MAKE_FIREFLIES,   "make fireflies" },
    { VCMD_MAKE_BUBBLES,     "make neon bubbles" },
    { VCMD_MAKE_BUBBLES,     "make bubbles" },
    { VCMD_MAKE_TRAMPOLINE,  "make a trampoline" },
    { VCMD_MAKE_TRAMPOLINE,  "make a bouncy spring" },
    { VCMD_MAKE_LIGHTNING,   "make laser sparks" },
    { VCMD_MAKE_LIGHTNING,   "make lightning" },
    { VCMD_MAKE_GUITAR,      "make a guitar" },
    { VCMD_MAKE_GUITAR,      "make rainbow strings" },
    { VCMD_MAKE_GUITAR,      "make a harp" },
    { VCMD_MAKE_SAFE_DIAL,   "make a safe dial" },
    { VCMD_MAKE_SAFE_DIAL,   "make a clicky wheel" },
    { VCMD_MAKE_CONFETTI,    "make confetti" },
    { VCMD_MAKE_CONFETTI,    "make party sparks" },
    { VCMD_MAKE_OCEAN_WAVES, "make ocean waves" },
    { VCMD_MAKE_OCEAN_WAVES, "make a zen pond" },
    { VCMD_MAKE_SNOWFLAKES,  "make snowflakes" },
    { VCMD_MAKE_SNOWFLAKES,  "make a snow storm" },
    { VCMD_MAKE_HEARTS,      "make hearts" },
    { VCMD_MAKE_HEARTS,      "make love bubbles" },
    { VCMD_MAKE_SLIME,       "make slime" },
    { VCMD_MAKE_SLIME,       "make green jelly" },
    { VCMD_MAKE_FIREWORKS,   "make fireworks" },
    { VCMD_MAKE_MANDALA,     "make a mandala" },
    { VCMD_MAKE_MATRIX_RAIN, "make matrix rain" },
    { VCMD_MAKE_NEON_WHEEL,  "make a neon spinner" },
    { VCMD_MAKE_DINOSAUR,    "make a dinosaur" },
    { VCMD_MAKE_DINOSAUR,    "make a green dinosaur" },
    { VCMD_MAKE_SURPRISE,    "surprise me" },
    { VCMD_MAKE_SURPRISE,    "make a surprise" },
    { VCMD_MAKE_SURPRISE,    "make something random" },

    /* Live remix modifiers */
    { VCMD_COLOR_GREEN,      "make it green" },
    { VCMD_COLOR_PINK,       "make it pink" },
    { VCMD_COLOR_BLUE,       "make it blue" },
    { VCMD_COLOR_PURPLE,     "make it purple" },
    { VCMD_COLOR_GOLD,       "make it gold" },
    { VCMD_COLOR_ORANGE,     "make it orange" },
    { VCMD_COLOR_RED,        "make it red" },
    { VCMD_COLOR_CYAN,       "make it cyan" },
    { VCMD_MOD_FASTER,       "make it faster" },
    { VCMD_MOD_SLOWER,       "make it slower" },
    { VCMD_MOD_BIGGER,       "make it bigger" },
    { VCMD_MOD_SMALLER,      "make it smaller" },
    { VCMD_MOD_MORE_GLOW,    "more glow" },

    /* Open built-in fidgets */
    { VCMD_OPEN_BALL,        "open ball" },
    { VCMD_OPEN_SPINNER,     "open spinner" },
    { VCMD_OPEN_SPINNER,     "fidget spinner" },
    { VCMD_OPEN_RATCHET,     "open ratchet" },
    { VCMD_OPEN_SPRING,      "open spring" },
    { VCMD_OPEN_SLIDER,      "open slider" },
    { VCMD_OPEN_CRADLE,      "open cradle" },
    { VCMD_OPEN_SPIRAL,      "open spiral maze" },
    { VCMD_OPEN_ZIPPER,      "open zipper" },
    { VCMD_OPEN_GLASS,       "open cracked glass" },
    { VCMD_OPEN_BENDY,       "open bendy strings" },
    { VCMD_OPEN_RIPPLES,     "open ripples" },
    { VCMD_OPEN_LOADER,      "open loading bar" },
    { VCMD_OPEN_LIGHTNING,   "open lightning" },
    { VCMD_OPEN_SAND,        "open kinetic sand" },
    { VCMD_OPEN_LIGHTER,     "open lighter" },
    { VCMD_OPEN_FLAPPY,      "play flappy" },
    { VCMD_OPEN_FLAPPY,      "open flappy" },
    { VCMD_OPEN_STOPWATCH,   "open stopwatch" },
    { VCMD_OPEN_TIMER,       "open timer" },
    { VCMD_OPEN_DICE,        "roll dice" },
    { VCMD_OPEN_DICE,        "open dice" },
    { VCMD_OPEN_COIN,        "flip a coin" },
    { VCMD_OPEN_CLICKER,     "open clicker" },
    { VCMD_OPEN_BREATHE,     "open breathing" },
    { VCMD_OPEN_BREATHE,     "breathe with me" },
    { VCMD_OPEN_BUBBLES,     "open bubble wrap" },
    { VCMD_OPEN_BUBBLES,     "bubble wrap" },
    { VCMD_OPEN_JELLY,       "open jelly" },
    { VCMD_OPEN_DOMINOES,    "open dominoes" },
    { VCMD_OPEN_SNOWGLOBE,   "open snow globe" },
    { VCMD_OPEN_LABYRINTH,   "open labyrinth" },
    { VCMD_OPEN_HOURGLASS,   "open hourglass" },
    { VCMD_OPEN_RAIN,        "open rain" },
    { VCMD_OPEN_KALEIDOSCOPE,"open kaleidoscope" },
    { VCMD_OPEN_FIREFLIES,   "open fireflies" },
    { VCMD_OPEN_ZEN_RAKE,    "open zen rake" },
    { VCMD_OPEN_ZEN_RAKE,    "zen rake" },
    { VCMD_OPEN_POOL,        "play pool" },

    /* Bog controls & reactions */
    { VCMD_GO_HOME,          "go home" },
    { VCMD_GO_HOME,          "show face" },
    { VCMD_OPEN_GRID,        "open menu" },
    { VCMD_OPEN_GRID,        "open grid" },
    { VCMD_MUTE,             "mute" },
    { VCMD_MUTE,             "be quiet" },
    { VCMD_UNMUTE,           "unmute" },
    { VCMD_UNMUTE,           "sound on" },
    { VCMD_VOL_UP,           "louder" },
    { VCMD_VOL_UP,           "volume up" },
    { VCMD_VOL_DOWN,         "quieter" },
    { VCMD_VOL_DOWN,         "volume down" },
    { VCMD_BRIGHT_UP,        "brighter" },
    { VCMD_BRIGHT_DOWN,      "dimmer" },
    { VCMD_HAPTICS_ON,       "haptics on" },
    { VCMD_HAPTICS_OFF,      "haptics off" },
    { VCMD_SAY_HELLO,        "say hello" },
    { VCMD_SAY_HELLO,        "smile" },
    { VCMD_LAUGH,            "make me laugh" },
};

static int s_last_voice_slot = -1;

const voice_phrase_entry_t *voice_commands_table(int *out_count)
{
    if (out_count) {
        *out_count = (int)(sizeof(s_phrases) / sizeof(s_phrases[0]));
    }
    return s_phrases;
}

static bool save_and_launch_custom(const bog_custom_fidget_t *spec, char *toast_out, size_t toast_sz)
{
    int slot = storage_save_custom_fidget(-1, spec);
    if (slot < 0) {
        int target = (s_last_voice_slot >= 0 && s_last_voice_slot < BOG_MAX_CUSTOM)
                         ? s_last_voice_slot
                         : (BOG_MAX_CUSTOM - 1);
        slot = storage_save_custom_fidget(target, spec);
    }
    if (slot < 0) {
        snprintf(toast_out, toast_sz, "COULD NOT SAVE");
        return false;
    }

    s_last_voice_slot = slot;
    fidget_custom_sync_descs();
    fidget_catalogue_rebuild_active();
    nav_request_launch(BOG_CUSTOM_ID_BASE + slot);

    snprintf(toast_out, toast_sz, "MADE: %s", spec->name);
    ESP_LOGI(TAG, "Voice created custom fidget '%s' in slot %d", spec->name, slot);
    return true;
}

static bog_custom_fidget_t make_spec(const char *name, const char *prompt,
                                     custom_engine_t eng, custom_shape_t shape,
                                     custom_sound_t snd, custom_touch_t touch,
                                     uint32_t c1, uint32_t c2, uint32_t bg,
                                     uint8_t count, uint8_t speed, uint8_t size,
                                     uint8_t sym, uint8_t tilt, uint8_t glow)
{
    bog_custom_fidget_t s;
    memset(&s, 0, sizeof(s));
    s.used = 1;
    strlcpy(s.name, name, sizeof(s.name));
    strlcpy(s.prompt, prompt, sizeof(s.prompt));
    s.engine = (uint8_t)eng;
    s.shape = (uint8_t)shape;
    s.sound = (uint8_t)snd;
    s.touch_mode = (uint8_t)touch;
    s.color1 = c1;
    s.color2 = c2;
    s.bg_hex = bg;
    s.count = count;
    s.speed = speed;
    s.size = size;
    s.symmetry = sym;
    s.tilt_react = tilt;
    s.glow = glow;
    s.haptic = 1;
    return s;
}

static bool get_recipe_spec(int cmd_id, bog_custom_fidget_t *out)
{
    if (!out) return false;
    switch (cmd_id) {
        case VCMD_MAKE_LAVA_LAMP:
            *out = make_spec("Lava Lamp", "voice: lava lamp",
                             CUSTOM_ENGINE_SWARM, CUSTOM_SHAPE_CIRCLE, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_ATTRACT,
                             0xFF5A1F, 0xFF2E88, 0x12050A, 14, 28, 78, 1, 1, 1);
            return true;
        case VCMD_MAKE_CAMPFIRE:
            *out = make_spec("Campfire", "voice: campfire",
                             CUSTOM_ENGINE_TRAIL, CUSTOM_SHAPE_DIAMOND, CUSTOM_SOUND_POP, CUSTOM_TOUCH_SPAWN,
                             0xFF7B00, 0xFFD166, 0x100702, 22, 62, 46, 1, 1, 1);
            return true;
        case VCMD_MAKE_NEON_RAIN:
            *out = make_spec("Neon Rain", "voice: neon rain",
                             CUSTOM_ENGINE_RIPPLE, CUSTOM_SHAPE_RING, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_SPAWN,
                             0x00F5D4, 0x38BDF8, 0x040B14, 16, 52, 54, 1, 1, 1);
            return true;
        case VCMD_MAKE_MARBLES:
            *out = make_spec("Marbles", "voice: bouncing marbles",
                             CUSTOM_ENGINE_SWARM, CUSTOM_SHAPE_CIRCLE, CUSTOM_SOUND_CLICK, CUSTOM_TOUCH_REPEL,
                             0x38BDF8, 0xF472B6, 0x080A12, 18, 66, 58, 1, 1, 1);
            return true;
        case VCMD_MAKE_GALAXY:
            *out = make_spec("Galaxy", "voice: starry orbits",
                             CUSTOM_ENGINE_ORBIT, CUSTOM_SHAPE_STAR, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_SWIRL,
                             0xA78BFA, 0x00F5D4, 0x05030E, 18, 48, 48, 4, 1, 1);
            return true;
        case VCMD_MAKE_FIREFLIES:
            *out = make_spec("Firefly Jar", "voice: firefly jar",
                             CUSTOM_ENGINE_SWARM, CUSTOM_SHAPE_STAR, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_SWIRL,
                             0xFFE066, 0x35C74A, 0x040B06, 20, 40, 42, 1, 1, 1);
            return true;
        case VCMD_MAKE_BUBBLES:
            *out = make_spec("Neon Bubbles", "voice: neon bubbles",
                             CUSTOM_ENGINE_POP, CUSTOM_SHAPE_CIRCLE, CUSTOM_SOUND_POP, CUSTOM_TOUCH_SPAWN,
                             0xFF5C8A, 0x38BDF8, 0x090512, 18, 44, 62, 1, 1, 1);
            return true;
        case VCMD_MAKE_TRAMPOLINE:
            *out = make_spec("Trampoline", "voice: bouncy spring",
                             CUSTOM_ENGINE_SPRING, CUSTOM_SHAPE_RING, CUSTOM_SOUND_BOING, CUSTOM_TOUCH_REPEL,
                             0x35C74A, 0x00F5D4, 0x040D08, 10, 72, 68, 2, 1, 1);
            return true;
        case VCMD_MAKE_LIGHTNING:
            *out = make_spec("Laser Sparks", "voice: laser sparks",
                             CUSTOM_ENGINE_TRAIL, CUSTOM_SHAPE_DIAMOND, CUSTOM_SOUND_ZAP, CUSTOM_TOUCH_ATTRACT,
                             0x38BDF8, 0xE0F2FE, 0x030612, 24, 86, 40, 2, 0, 1);
            return true;
        case VCMD_MAKE_GUITAR:
            *out = make_spec("Neon Strings", "voice: rainbow strings",
                             CUSTOM_ENGINE_STRUM, CUSTOM_SHAPE_CIRCLE, CUSTOM_SOUND_PLUCK, CUSTOM_TOUCH_SWIRL,
                             0xFF5C8A, 0xFFD166, 0x0D050D, 8, 55, 52, 1, 0, 1);
            return true;
        case VCMD_MAKE_SAFE_DIAL:
            *out = make_spec("Clicky Dial", "voice: safe dial",
                             CUSTOM_ENGINE_DIAL, CUSTOM_SHAPE_RING, CUSTOM_SOUND_CLICK, CUSTOM_TOUCH_SWIRL,
                             0xFFD166, 0x35C74A, 0x0B0905, 16, 50, 58, 1, 0, 1);
            return true;
        case VCMD_MAKE_CONFETTI:
            *out = make_spec("Confetti", "voice: party sparks",
                             CUSTOM_ENGINE_POP, CUSTOM_SHAPE_DIAMOND, CUSTOM_SOUND_POP, CUSTOM_TOUCH_SPAWN,
                             0xFF5C8A, 0xFFD166, 0x0C0610, 26, 70, 44, 1, 1, 1);
            return true;
        case VCMD_MAKE_OCEAN_WAVES:
            *out = make_spec("Zen Pond", "voice: ocean waves",
                             CUSTOM_ENGINE_RIPPLE, CUSTOM_SHAPE_CIRCLE, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_ATTRACT,
                             0x00F5D4, 0x0EA5E9, 0x020C10, 14, 34, 60, 1, 1, 1);
            return true;
        case VCMD_MAKE_SNOWFLAKES:
            *out = make_spec("Snowflakes", "voice: snowflakes",
                             CUSTOM_ENGINE_SWARM, CUSTOM_SHAPE_STAR, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_SWIRL,
                             0xE0F2FE, 0x7DD3FC, 0x040914, 24, 32, 46, 2, 1, 1);
            return true;
        case VCMD_MAKE_HEARTS:
            *out = make_spec("Love Bubbles", "voice: love bubbles",
                             CUSTOM_ENGINE_ORBIT, CUSTOM_SHAPE_CIRCLE, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_ATTRACT,
                             0xFF5C8A, 0xFDA4AF, 0x12040A, 14, 42, 60, 2, 1, 1);
            return true;
        case VCMD_MAKE_SLIME:
            *out = make_spec("Neon Slime", "voice: green slime",
                             CUSTOM_ENGINE_SPRING, CUSTOM_SHAPE_CIRCLE, CUSTOM_SOUND_BOING, CUSTOM_TOUCH_ATTRACT,
                             0x35C74A, 0xA3E635, 0x031005, 12, 48, 76, 1, 1, 1);
            return true;
        case VCMD_MAKE_FIREWORKS:
            *out = make_spec("Fireworks", "voice: fireworks",
                             CUSTOM_ENGINE_TRAIL, CUSTOM_SHAPE_STAR, CUSTOM_SOUND_POP, CUSTOM_TOUCH_SPAWN,
                             0xFFD166, 0xFF5C8A, 0x05050F, 26, 80, 48, 4, 0, 1);
            return true;
        case VCMD_MAKE_MANDALA:
            *out = make_spec("Mandala", "voice: mandala",
                             CUSTOM_ENGINE_ORBIT, CUSTOM_SHAPE_DIAMOND, CUSTOM_SOUND_CHIME, CUSTOM_TOUCH_SWIRL,
                             0x00F5D4, 0xFF5C8A, 0x07040F, 20, 44, 46, 6, 0, 1);
            return true;
        case VCMD_MAKE_MATRIX_RAIN:
            *out = make_spec("Matrix Rain", "voice: matrix rain",
                             CUSTOM_ENGINE_TRAIL, CUSTOM_SHAPE_SQUARE, CUSTOM_SOUND_CLICK, CUSTOM_TOUCH_REPEL,
                             0x35C74A, 0x86EFAC, 0x020A04, 24, 72, 38, 1, 1, 1);
            return true;
        case VCMD_MAKE_NEON_WHEEL:
            *out = make_spec("Neon Wheel", "voice: neon spinner",
                             CUSTOM_ENGINE_DIAL, CUSTOM_SHAPE_STAR, CUSTOM_SOUND_CLICK, CUSTOM_TOUCH_SWIRL,
                             0x35C74A, 0x00F5D4, 0x030B08, 14, 74, 58, 3, 0, 1);
            return true;
        case VCMD_MAKE_DINOSAUR:
            *out = make_spec("Dino Hop", "voice: green dinosaur",
                             CUSTOM_ENGINE_SPRING, CUSTOM_SHAPE_SQUARE, CUSTOM_SOUND_BOING, CUSTOM_TOUCH_SPAWN,
                             0x35C74A, 0xFFD166, 0x061005, 12, 68, 62, 1, 1, 1);
            return true;
        case VCMD_MAKE_SURPRISE: {
            static const uint32_t pal[][2] = {
                { 0x35C74A, 0x00F5D4 },
                { 0xFF5C8A, 0xFFD166 },
                { 0x38BDF8, 0xA78BFA },
                { 0xFF7B00, 0xFF2E88 },
                { 0xA3E635, 0x38BDF8 },
                { 0xF472B6, 0x00F5D4 },
            };
            uint32_t r = esp_random();
            int p = (int)(r % 6U);
            custom_engine_t eng = (custom_engine_t)((r >> 4) % CUSTOM_ENGINE_COUNT);
            custom_shape_t shp  = (custom_shape_t)((r >> 8) % CUSTOM_SHAPE_COUNT);
            custom_sound_t snd  = (custom_sound_t)((r >> 12) % (CUSTOM_SOUND_COUNT - 1));
            custom_touch_t tch  = (custom_touch_t)((r >> 16) % CUSTOM_TOUCH_COUNT);
            uint8_t sym = (eng == CUSTOM_ENGINE_ORBIT || eng == CUSTOM_ENGINE_TRAIL)
                              ? (uint8_t)(1 + ((r >> 20) % 4))
                              : 1;
            *out = make_spec("Surprise", "voice: surprise me",
                             eng, shp, snd, tch,
                             pal[p][0], pal[p][1], 0x06060D,
                             (uint8_t)(10 + ((r >> 22) % 14)),
                             (uint8_t)(38 + ((r >> 25) % 42)),
                             (uint8_t)(42 + ((r >> 28) % 28)),
                             sym, 1, 1);
            return true;
        }
        default:
            return false;
    }
}

static bool build_voice_fidget(int cmd_id, char *toast_out, size_t toast_sz)
{
    bog_custom_fidget_t s;
    if (!get_recipe_spec(cmd_id, &s)) return false;
    return save_and_launch_custom(&s, toast_out, toast_sz);
}

static bool apply_live_modifier(int cmd_id, char *toast_out, size_t toast_sz)
{
    int cur_id = nav_get_current_id();
    int slot = -1;
    if (BOG_IS_CUSTOM_ID(cur_id)) {
        slot = BOG_CUSTOM_SLOT(cur_id);
    } else if (s_last_voice_slot >= 0 && s_last_voice_slot < BOG_MAX_CUSTOM &&
               storage_get()->custom[s_last_voice_slot].used) {
        slot = s_last_voice_slot;
    }

    if (slot < 0 && cmd_id >= VCMD_COLOR_GREEN && cmd_id <= VCMD_COLOR_CYAN) {
        const bog_config_t *cfg = storage_get();
        uint8_t acc = cfg->accent_idx;
        const char *cname = "ACCENT";
        switch (cmd_id) {
            case VCMD_COLOR_CYAN:   acc = 0; cname = "CYAN"; break;
            case VCMD_COLOR_PINK:   acc = 1; cname = "PINK"; break;
            case VCMD_COLOR_GOLD:   acc = 2; cname = "GOLD"; break;
            case VCMD_COLOR_PURPLE: acc = 3; cname = "PURPLE"; break;
            case VCMD_COLOR_GREEN:  acc = 4; cname = "GREEN"; break;
            case VCMD_COLOR_ORANGE: acc = 5; cname = "ORANGE"; break;
            case VCMD_COLOR_RED:    acc = 1; cname = "RED"; break;
            case VCMD_COLOR_BLUE:   acc = 0; cname = "BLUE"; break;
            default: break;
        }
        storage_set_prefs(cfg->volume, cfg->brightness, acc, cfg->muted, cfg->sleep_mode);
        snprintf(toast_out, toast_sz, "ACCENT: %s", cname);
        return true;
    }

    if (slot < 0 || !storage_get()->custom[slot].used) {
        snprintf(toast_out, toast_sz, "MAKE A FIDGET FIRST");
        return false;
    }

    bog_custom_fidget_t spec = storage_get()->custom[slot];
    switch (cmd_id) {
        case VCMD_COLOR_GREEN:  spec.color1 = 0x35C74A; spec.color2 = 0x86EFAC; snprintf(toast_out, toast_sz, "COLOR: GREEN"); break;
        case VCMD_COLOR_PINK:   spec.color1 = 0xFF5C8A; spec.color2 = 0xFDA4AF; snprintf(toast_out, toast_sz, "COLOR: PINK"); break;
        case VCMD_COLOR_BLUE:   spec.color1 = 0x38BDF8; spec.color2 = 0x60A5FA; snprintf(toast_out, toast_sz, "COLOR: BLUE"); break;
        case VCMD_COLOR_PURPLE: spec.color1 = 0xA78BFA; spec.color2 = 0xE879F9; snprintf(toast_out, toast_sz, "COLOR: PURPLE"); break;
        case VCMD_COLOR_GOLD:   spec.color1 = 0xFFD166; spec.color2 = 0xF59E0B; snprintf(toast_out, toast_sz, "COLOR: GOLD"); break;
        case VCMD_COLOR_ORANGE: spec.color1 = 0xFF7B00; spec.color2 = 0xFDBA74; snprintf(toast_out, toast_sz, "COLOR: ORANGE"); break;
        case VCMD_COLOR_RED:    spec.color1 = 0xFF4D6D; spec.color2 = 0xFB7185; snprintf(toast_out, toast_sz, "COLOR: RED"); break;
        case VCMD_COLOR_CYAN:   spec.color1 = 0x00F5D4; spec.color2 = 0x38BDF8; snprintf(toast_out, toast_sz, "COLOR: CYAN"); break;
        case VCMD_MOD_FASTER:
            spec.speed = (uint8_t)(spec.speed + 22 > 100 ? 100 : spec.speed + 22);
            snprintf(toast_out, toast_sz, "FASTER!");
            break;
        case VCMD_MOD_SLOWER:
            spec.speed = (uint8_t)(spec.speed < 28 ? 10 : spec.speed - 22);
            snprintf(toast_out, toast_sz, "SLOWER");
            break;
        case VCMD_MOD_BIGGER:
            spec.size = (uint8_t)(spec.size + 18 > 100 ? 100 : spec.size + 18);
            snprintf(toast_out, toast_sz, "BIGGER!");
            break;
        case VCMD_MOD_SMALLER:
            spec.size = (uint8_t)(spec.size < 28 ? 15 : spec.size - 18);
            snprintf(toast_out, toast_sz, "SMALLER");
            break;
        case VCMD_MOD_MORE_GLOW:
            spec.glow = 1;
            spec.count = (uint8_t)(spec.count + 6 > 30 ? 30 : spec.count + 6);
            snprintf(toast_out, toast_sz, "MORE GLOW!");
            break;
        default:
            return false;
    }

    storage_save_custom_fidget(slot, &spec);
    fidget_custom_sync_descs();
    fidget_catalogue_rebuild_active();
    nav_request_launch(BOG_CUSTOM_ID_BASE + slot);
    return true;
}

bool voice_commands_execute(int cmd_id, char *toast_out, size_t toast_sz)
{
    if (toast_out && toast_sz > 0) toast_out[0] = '\0';

    if (cmd_id >= VCMD_MAKE_LAVA_LAMP && cmd_id <= VCMD_MAKE_SURPRISE) {
        return build_voice_fidget(cmd_id, toast_out, toast_sz);
    }

    if (cmd_id >= VCMD_COLOR_GREEN && cmd_id <= VCMD_MOD_MORE_GLOW) {
        return apply_live_modifier(cmd_id, toast_out, toast_sz);
    }

    if (cmd_id >= VCMD_OPEN_BALL && cmd_id <= VCMD_OPEN_POOL) {
        int fid = (cmd_id == VCMD_OPEN_POOL) ? BOG_POOL_ID : (cmd_id - VCMD_OPEN_BALL);
        const fidget_desc_t *desc = fidget_catalogue_get_by_id(fid);
        if (!desc) return false;
        nav_request_launch(fid);
        snprintf(toast_out, toast_sz, "%s", desc->name);
        return true;
    }

    const bog_config_t *cfg = storage_get();
    switch (cmd_id) {
        case VCMD_GO_HOME:
            nav_request_home();
            face_set_expr(FACE_HAPPY, 2.0f);
            snprintf(toast_out, toast_sz, "HOME");
            return true;
        case VCMD_OPEN_GRID:
            nav_request_grid_open();
            snprintf(toast_out, toast_sz, "MENU");
            return true;
        case VCMD_MUTE:
            audio_set_muted(true);
            storage_set_prefs(cfg->volume, cfg->brightness, cfg->accent_idx, true, cfg->sleep_mode);
            snprintf(toast_out, toast_sz, "MUTED");
            return true;
        case VCMD_UNMUTE:
            audio_set_muted(false);
            storage_set_prefs(cfg->volume, cfg->brightness, cfg->accent_idx, false, cfg->sleep_mode);
            snprintf(toast_out, toast_sz, "SOUND ON");
            return true;
        case VCMD_VOL_UP: {
            uint8_t v = (uint8_t)(cfg->volume + 20 > 100 ? 100 : cfg->volume + 20);
            audio_set_muted(false);
            audio_set_volume(v);
            storage_set_prefs(v, cfg->brightness, cfg->accent_idx, false, cfg->sleep_mode);
            snprintf(toast_out, toast_sz, "VOLUME %u%%", (unsigned)v);
            return true;
        }
        case VCMD_VOL_DOWN: {
            uint8_t v = (uint8_t)(cfg->volume < 20 ? 0 : cfg->volume - 20);
            audio_set_volume(v);
            storage_set_prefs(v, cfg->brightness, cfg->accent_idx, cfg->muted, cfg->sleep_mode);
            snprintf(toast_out, toast_sz, "VOLUME %u%%", (unsigned)v);
            return true;
        }
        case VCMD_BRIGHT_UP: {
            uint8_t b = (uint8_t)(cfg->brightness + 20 > 100 ? 100 : cfg->brightness + 20);
            display_request_brightness(b);
            storage_set_prefs(cfg->volume, b, cfg->accent_idx, cfg->muted, cfg->sleep_mode);
            snprintf(toast_out, toast_sz, "BRIGHTNESS %u%%", (unsigned)b);
            return true;
        }
        case VCMD_BRIGHT_DOWN: {
            uint8_t b = (uint8_t)(cfg->brightness < 30 ? 15 : cfg->brightness - 20);
            display_request_brightness(b);
            storage_set_prefs(cfg->volume, b, cfg->accent_idx, cfg->muted, cfg->sleep_mode);
            snprintf(toast_out, toast_sz, "BRIGHTNESS %u%%", (unsigned)b);
            return true;
        }
        case VCMD_HAPTICS_ON:
            haptics_set_enabled(true, true);
            storage_set_haptics(true, cfg->haptics_intensity);
            snprintf(toast_out, toast_sz, "HAPTICS ON");
            return true;
        case VCMD_HAPTICS_OFF:
            haptics_set_enabled(false, false);
            storage_set_haptics(false, cfg->haptics_intensity);
            snprintf(toast_out, toast_sz, "HAPTICS OFF");
            return true;
        case VCMD_SAY_HELLO:
            face_set_expr(FACE_VERY_HAPPY, 3.0f);
            audio_play_sfx(SFX_GIGGLE, 1.0f, 0.9f);
            snprintf(toast_out, toast_sz, "HI THERE!");
            return true;
        case VCMD_LAUGH:
            face_set_expr(FACE_STAR_EYES, 3.0f);
            audio_play_sfx(SFX_GIGGLE, 1.15f, 1.0f);
            snprintf(toast_out, toast_sz, "HEHE!");
            return true;
        default:
            return false;
    }
}

/* ============================================================================
 * Compositional On-Device Phoneme Parser (Layer 2 fallback on MultiNet 7 raw_string)
 *
 * Allows natural combined spoken prompts like:
 *   "a blue pink lava lamp"
 *   "a blue and green lava lamp"
 *   "fast purple glowing bubbles"
 *   "open spinner" (tolerant to UK/non-US accent variations)
 * ============================================================================ */

typedef struct {
    const char *word;
    const char *label;
    uint32_t    primary;
    uint32_t    secondary;
    char        ph[16];
} ph_color_t;

typedef struct {
    const char *word;
    int         cmd_id;
    const char *short_name;
    char        ph[24];
} ph_concept_t;

typedef struct {
    const char *word;
    int         flag;
    char        ph[16];
} ph_mod_t;

enum {
    MOD_FAST   = (1 << 0),
    MOD_SLOW   = (1 << 1),
    MOD_BIG    = (1 << 2),
    MOD_SMALL  = (1 << 3),
    MOD_GLOW   = (1 << 4),
    MOD_BOUNCY = (1 << 5),
    MOD_OPEN   = (1 << 6),
    MOD_MAKE   = (1 << 7),
};

static ph_color_t s_ph_colors[] = {
    { "blue",    "Blue",    0x38BDF8, 0x2563EB, "" },
    { "green",   "Green",   0x35C74A, 0x86EFAC, "" },
    { "pink",    "Pink",    0xFF5C8A, 0xF472B6, "" },
    { "purple",  "Purple",  0xA78BFA, 0xC084FC, "" },
    { "red",     "Red",     0xFF4D6D, 0xEF4444, "" },
    { "orange",  "Orange",  0xFF7B00, 0xFB923C, "" },
    { "gold",    "Gold",    0xFFD166, 0xF59E0B, "" },
    { "yellow",  "Yellow",  0xFDE047, 0xF59E0B, "" },
    { "cyan",    "Cyan",    0x00F5D4, 0x22D3EE, "" },
    { "white",   "Ice",     0xF8FAFC, 0xBAE6FD, "" },
    { "rainbow", "Rainbow", 0xFF5C8A, 0x00F5D4, "" },
};

static ph_concept_t s_ph_concepts[] = {
    { "lava lamp",    VCMD_MAKE_LAVA_LAMP,   "Lava",       "" },
    { "lava",         VCMD_MAKE_LAVA_LAMP,   "Lava",       "" },
    { "campfire",     VCMD_MAKE_CAMPFIRE,    "Campfire",   "" },
    { "fire",         VCMD_MAKE_CAMPFIRE,    "Fire",       "" },
    { "raindrops",    VCMD_MAKE_NEON_RAIN,   "Rain",       "" },
    { "rain",         VCMD_MAKE_NEON_RAIN,   "Rain",       "" },
    { "marbles",      VCMD_MAKE_MARBLES,     "Marbles",    "" },
    { "galaxy",       VCMD_MAKE_GALAXY,      "Galaxy",     "" },
    { "planets",      VCMD_MAKE_GALAXY,      "Planets",    "" },
    { "orbits",       VCMD_MAKE_GALAXY,      "Orbits",     "" },
    { "fireflies",    VCMD_MAKE_FIREFLIES,   "Fireflies",  "" },
    { "firefly",      VCMD_MAKE_FIREFLIES,   "Fireflies",  "" },
    { "bubbles",      VCMD_MAKE_BUBBLES,     "Bubbles",    "" },
    { "bubble",       VCMD_MAKE_BUBBLES,     "Bubbles",    "" },
    { "trampoline",   VCMD_MAKE_TRAMPOLINE,  "Bounce",     "" },
    { "spring",       VCMD_MAKE_TRAMPOLINE,  "Spring",     "" },
    { "lightning",    VCMD_MAKE_LIGHTNING,   "Lightning",  "" },
    { "laser",        VCMD_MAKE_LIGHTNING,   "Lasers",     "" },
    { "guitar",       VCMD_MAKE_GUITAR,      "Strings",    "" },
    { "strings",      VCMD_MAKE_GUITAR,      "Strings",    "" },
    { "harp",         VCMD_MAKE_GUITAR,      "Harp",       "" },
    { "wheel",        VCMD_MAKE_SAFE_DIAL,   "Wheel",      "" },
    { "dial",         VCMD_MAKE_SAFE_DIAL,   "Dial",       "" },
    { "confetti",     VCMD_MAKE_CONFETTI,    "Confetti",   "" },
    { "ocean",        VCMD_MAKE_OCEAN_WAVES, "Ocean",      "" },
    { "waves",        VCMD_MAKE_OCEAN_WAVES, "Waves",      "" },
    { "pond",         VCMD_MAKE_OCEAN_WAVES, "Pond",       "" },
    { "snowflakes",   VCMD_MAKE_SNOWFLAKES,  "Snow",       "" },
    { "snow",         VCMD_MAKE_SNOWFLAKES,  "Snow",       "" },
    { "hearts",       VCMD_MAKE_HEARTS,      "Hearts",     "" },
    { "slime",        VCMD_MAKE_SLIME,       "Slime",      "" },
    { "jelly",        VCMD_MAKE_SLIME,       "Jelly",      "" },
    { "fireworks",    VCMD_MAKE_FIREWORKS,   "Fireworks",  "" },
    { "mandala",      VCMD_MAKE_MANDALA,     "Mandala",    "" },
    { "matrix",       VCMD_MAKE_MATRIX_RAIN, "Matrix",     "" },
    { "dinosaur",     VCMD_MAKE_DINOSAUR,    "Dino",       "" },
    { "surprise",     VCMD_MAKE_SURPRISE,    "Surprise",   "" },
    { "random",       VCMD_MAKE_SURPRISE,    "Surprise",   "" },
};

static ph_concept_t s_ph_builtins[] = {
    { "spinner",      VCMD_OPEN_SPINNER,      "Spinner",      "" },
    { "bubble wrap",  VCMD_OPEN_BUBBLES,      "Bubble Wrap",  "" },
    { "flappy",       VCMD_OPEN_FLAPPY,       "Flappy",       "" },
    { "dice",         VCMD_OPEN_DICE,         "Dice",         "" },
    { "coin",         VCMD_OPEN_COIN,         "Coin",         "" },
    { "clicker",      VCMD_OPEN_CLICKER,      "Clicker",      "" },
    { "breathing",    VCMD_OPEN_BREATHE,      "Breathe",      "" },
    { "breathe",      VCMD_OPEN_BREATHE,      "Breathe",      "" },
    { "dominoes",     VCMD_OPEN_DOMINOES,     "Dominoes",     "" },
    { "snow globe",   VCMD_OPEN_SNOWGLOBE,    "Snow Globe",   "" },
    { "labyrinth",    VCMD_OPEN_LABYRINTH,    "Labyrinth",    "" },
    { "hourglass",    VCMD_OPEN_HOURGLASS,    "Hourglass",    "" },
    { "kaleidoscope", VCMD_OPEN_KALEIDOSCOPE, "Kaleidoscope", "" },
    { "zen rake",     VCMD_OPEN_ZEN_RAKE,     "Zen Rake",     "" },
    { "pool",         VCMD_OPEN_POOL,         "Pool",         "" },
    { "zipper",       VCMD_OPEN_ZIPPER,       "Zipper",       "" },
    { "ratchet",      VCMD_OPEN_RATCHET,      "Ratchet",      "" },
    { "slider",       VCMD_OPEN_SLIDER,       "Slider",       "" },
    { "cradle",       VCMD_OPEN_CRADLE,       "Cradle",       "" },
    { "kinetic sand", VCMD_OPEN_SAND,         "Sand",         "" },
    { "lighter",      VCMD_OPEN_LIGHTER,      "Lighter",      "" },
    { "stopwatch",    VCMD_OPEN_STOPWATCH,    "Stopwatch",    "" },
    { "timer",        VCMD_OPEN_TIMER,        "Timer",        "" },
    { "ripples",      VCMD_OPEN_RIPPLES,      "Ripples",      "" },
    { "cracked glass",VCMD_OPEN_GLASS,        "Glass",        "" },
    { "go home",      VCMD_GO_HOME,           "Home",         "" },
    { "show face",    VCMD_GO_HOME,           "Home",         "" },
    { "open menu",    VCMD_OPEN_GRID,         "Menu",         "" },
    { "mute",         VCMD_MUTE,              "Mute",         "" },
    { "unmute",       VCMD_UNMUTE,            "Unmute",       "" },
    { "louder",       VCMD_VOL_UP,            "Louder",       "" },
    { "quieter",      VCMD_VOL_DOWN,          "Quieter",      "" },
    { "brighter",     VCMD_BRIGHT_UP,         "Brighter",     "" },
    { "dimmer",       VCMD_BRIGHT_DOWN,       "Dimmer",       "" },
    { "hello",        VCMD_SAY_HELLO,         "Hello",        "" },
    { "laugh",        VCMD_LAUGH,             "Laugh",        "" },
};

static ph_mod_t s_ph_mods[] = {
    { "fast",    MOD_FAST,   "" },
    { "faster",  MOD_FAST,   "" },
    { "slow",    MOD_SLOW,   "" },
    { "slower",  MOD_SLOW,   "" },
    { "calm",    MOD_SLOW,   "" },
    { "big",     MOD_BIG,    "" },
    { "bigger",  MOD_BIG,    "" },
    { "giant",   MOD_BIG,    "" },
    { "small",   MOD_SMALL,  "" },
    { "tiny",    MOD_SMALL,  "" },
    { "glowing", MOD_GLOW,   "" },
    { "glow",    MOD_GLOW,   "" },
    { "neon",    MOD_GLOW,   "" },
    { "bouncy",  MOD_BOUNCY, "" },
    { "open",    MOD_OPEN,   "" },
    { "play",    MOD_OPEN,   "" },
    { "make",    MOD_MAKE,   "" },
};

static bool s_phonemes_ready = false;

/* Strip spaces and collapse consecutive duplicate CTC-stutter phonemes (e.g. "GRRm" -> "GRm"). */
static int compact_phonemes(const char *src, char *dst, size_t dst_sz)
{
    if (!src || !dst || dst_sz == 0) return 0;
    size_t pos = 0;
    char prev = '\0';
    for (const char *p = src; *p && pos + 1 < dst_sz; p++) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') continue;
        if (*p == prev) continue;
        dst[pos++] = *p;
        prev = *p;
    }
    dst[pos] = '\0';
    return (int)pos;
}

static void fill_g2p(const char *word, char *out, size_t out_sz)
{
    out[0] = '\0';
    char *g = flite_g2p(word, 1);
    if (g) {
        compact_phonemes(g, out, out_sz);
        free(g);
    }
}

void voice_commands_init_phonemes(void)
{
    if (s_phonemes_ready) return;
    int done = 0;
    for (size_t i = 0; i < sizeof(s_ph_colors) / sizeof(s_ph_colors[0]); i++) {
        fill_g2p(s_ph_colors[i].word, s_ph_colors[i].ph, sizeof(s_ph_colors[i].ph));
        if ((++done % 8) == 0) vTaskDelay(1);
    }
    for (size_t i = 0; i < sizeof(s_ph_concepts) / sizeof(s_ph_concepts[0]); i++) {
        fill_g2p(s_ph_concepts[i].word, s_ph_concepts[i].ph, sizeof(s_ph_concepts[i].ph));
        if ((++done % 8) == 0) vTaskDelay(1);
    }
    for (size_t i = 0; i < sizeof(s_ph_builtins) / sizeof(s_ph_builtins[0]); i++) {
        fill_g2p(s_ph_builtins[i].word, s_ph_builtins[i].ph, sizeof(s_ph_builtins[i].ph));
        if ((++done % 8) == 0) vTaskDelay(1);
    }
    for (size_t i = 0; i < sizeof(s_ph_mods) / sizeof(s_ph_mods[0]); i++) {
        fill_g2p(s_ph_mods[i].word, s_ph_mods[i].ph, sizeof(s_ph_mods[i].ph));
        if ((++done % 8) == 0) vTaskDelay(1);
    }
    s_phonemes_ready = true;
    ESP_LOGI(TAG, "Compositional phoneme lexicon ready");
}

static bool is_vowel_ph(char c)
{
    /* MultiNet 7 vowel codes: a b c d e f g i k m n o t u w */
    return (c == 'a' || c == 'b' || c == 'c' || c == 'd' || c == 'e' ||
            c == 'f' || c == 'g' || c == 'i' || c == 'k' || c == 'm' ||
            c == 'n' || c == 'o' || c == 't' || c == 'u' || c == 'w');
}

static float phoneme_sub_cost(char a, char b)
{
    if (a == b) return 0.0f;
    if (is_vowel_ph(a) && is_vowel_ph(b)) return 0.40f;

    /* Common cross-accent / acoustic consonant confusions */
    if ((a == 'L' && (b == 'R' || b == 'N')) || (b == 'L' && (a == 'R' || a == 'N'))) return 0.45f;
    if ((a == 'M' && b == 'N') || (a == 'N' && b == 'M')) return 0.45f;
    if ((a == 'N' && b == 'l') || (a == 'l' && b == 'N')) return 0.40f; /* N <-> NG */
    if ((a == 'P' && b == 'B') || (a == 'B' && b == 'P')) return 0.45f;
    if ((a == 'T' && b == 'D') || (a == 'D' && b == 'T')) return 0.45f;
    if ((a == 'K' && b == 'G') || (a == 'G' && b == 'K')) return 0.45f;
    if ((a == 'S' && b == 'Z') || (a == 'Z' && b == 'S')) return 0.45f;
    if ((a == 'F' && b == 'V') || (a == 'V' && b == 'F')) return 0.45f;
    if ((a == 'S' && b == 's') || (a == 's' && b == 'S')) return 0.45f; /* S <-> SH */
    return 1.0f;
}

/* Semi-global Levenshtein substring alignment: finds best match of [needle] anywhere in [hay].
 * Returns normalized similarity 0.0 .. 1.0, and optionally outputs end position in [hay]. */
static float phoneme_match_score(const char *hay, int hay_len, const char *needle, int *out_pos)
{
    int nlen = (int)strlen(needle);
    if (nlen < 2 || hay_len < 2 || nlen > 28 || hay_len > 95) return 0.0f;

    float prev[96];
    float curr[96];
    for (int j = 0; j <= hay_len; j++) prev[j] = 0.0f; /* free start position in haystack */

    for (int i = 1; i <= nlen; i++) {
        curr[0] = (float)i;
        for (int j = 1; j <= hay_len; j++) {
            float sub = prev[j - 1] + phoneme_sub_cost(needle[i - 1], hay[j - 1]);
            float del = prev[j] + 1.0f;
            float ins = curr[j - 1] + 1.0f;
            float best = sub;
            if (del < best) best = del;
            if (ins < best) best = ins;
            curr[j] = best;
        }
        memcpy(prev, curr, (size_t)(hay_len + 1) * sizeof(float));
    }

    float best_cost = 999.0f;
    int best_j = 0;
    for (int j = 1; j <= hay_len; j++) {
        if (prev[j] < best_cost) {
            best_cost = prev[j];
            best_j = j;
        }
    }
    if (out_pos) *out_pos = best_j;

    float score = 1.0f - (best_cost / (float)nlen);
    return (score < 0.0f) ? 0.0f : score;
}

bool voice_commands_execute_phonemes(const char *raw_phonemes, char *toast_out, size_t toast_sz)
{
    if (!s_phonemes_ready || !raw_phonemes || raw_phonemes[0] == '\0') return false;
    if (toast_out && toast_sz > 0) toast_out[0] = '\0';

    char hay[96];
    int hay_len = compact_phonemes(raw_phonemes, hay, sizeof(hay));
    if (hay_len < 3) return false;

    /* 1. Detect modifiers */
    int mods = 0;
    for (size_t i = 0; i < sizeof(s_ph_mods) / sizeof(s_ph_mods[0]); i++) {
        int nlen = (int)strlen(s_ph_mods[i].ph);
        float thresh = (nlen <= 3) ? 0.85f : 0.76f;
        if (phoneme_match_score(hay, hay_len, s_ph_mods[i].ph, NULL) >= thresh) {
            mods |= s_ph_mods[i].flag;
        }
    }

    /* 2. Detect up to 2 spoken colors (ordered by where they appeared in speech!) */
    int color_idx[2] = { -1, -1 };
    float color_score[2] = { 0.0f, 0.0f };
    int color_pos[2] = { 999, 999 };
    for (size_t i = 0; i < sizeof(s_ph_colors) / sizeof(s_ph_colors[0]); i++) {
        int pos = 0;
        int nlen = (int)strlen(s_ph_colors[i].ph);
        float thresh = (nlen <= 3) ? 0.82f : 0.72f;
        float sc = phoneme_match_score(hay, hay_len, s_ph_colors[i].ph, &pos);
        if (sc >= thresh) {
            if (color_idx[0] < 0 || sc > color_score[0]) {
                /* Shift previous best down if distinct position */
                if (color_idx[0] >= 0 && abs(pos - color_pos[0]) >= 2) {
                    color_idx[1] = color_idx[0];
                    color_score[1] = color_score[0];
                    color_pos[1] = color_pos[0];
                }
                color_idx[0] = (int)i;
                color_score[0] = sc;
                color_pos[0] = pos;
            } else if (abs(pos - color_pos[0]) >= 2 && (color_idx[1] < 0 || sc > color_score[1])) {
                color_idx[1] = (int)i;
                color_score[1] = sc;
                color_pos[1] = pos;
            }
        }
    }
    /* Keep colors in spoken order (e.g. "blue pink" -> c1=blue, c2=pink) */
    if (color_idx[0] >= 0 && color_idx[1] >= 0 && color_pos[1] < color_pos[0]) {
        int ti = color_idx[0]; color_idx[0] = color_idx[1]; color_idx[1] = ti;
        float ts = color_score[0]; color_score[0] = color_score[1]; color_score[1] = ts;
        int tp = color_pos[0]; color_pos[0] = color_pos[1]; color_pos[1] = tp;
    }

    /* 3. Find best custom fidget concept match */
    int best_concept = -1;
    float best_concept_sc = 0.0f;
    for (size_t i = 0; i < sizeof(s_ph_concepts) / sizeof(s_ph_concepts[0]); i++) {
        int nlen = (int)strlen(s_ph_concepts[i].ph);
        float thresh = (nlen <= 4) ? 0.76f : 0.68f;
        float sc = phoneme_match_score(hay, hay_len, s_ph_concepts[i].ph, NULL);
        /* Slight bonus for longer multi-syllable matches (e.g. "lava lamp" over "lava") */
        float weighted = sc + (nlen >= 6 ? 0.04f : 0.0f);
        if (sc >= thresh && weighted > best_concept_sc) {
            best_concept = (int)i;
            best_concept_sc = weighted;
        }
    }

    /* 4. Find best built-in fidget / control match */
    int best_builtin = -1;
    float best_builtin_sc = 0.0f;
    for (size_t i = 0; i < sizeof(s_ph_builtins) / sizeof(s_ph_builtins[0]); i++) {
        int nlen = (int)strlen(s_ph_builtins[i].ph);
        float thresh = (nlen <= 4) ? 0.78f : 0.72f;
        float sc = phoneme_match_score(hay, hay_len, s_ph_builtins[i].ph, NULL);
        if (sc >= thresh && sc > best_builtin_sc) {
            best_builtin = (int)i;
            best_builtin_sc = sc;
        }
    }

    ESP_LOGI(TAG, "Phoneme parse '%s' -> colors=(%s,%s) concept=%s(%.2f) builtin=%s(%.2f) mods=0x%x",
             hay,
             color_idx[0] >= 0 ? s_ph_colors[color_idx[0]].word : "-",
             color_idx[1] >= 0 ? s_ph_colors[color_idx[1]].word : "-",
             best_concept >= 0 ? s_ph_concepts[best_concept].word : "-", best_concept_sc,
             best_builtin >= 0 ? s_ph_builtins[best_builtin].word : "-", best_builtin_sc,
             mods);

    /* Prefer built-in launcher/control when user said "open"/"play" or matched a built-in without colors/make */
    bool prefer_builtin = (best_builtin >= 0) &&
                          (((mods & MOD_OPEN) && !(mods & MOD_MAKE) && color_idx[0] < 0) ||
                           (best_concept < 0 && color_idx[0] < 0) ||
                           (best_builtin_sc > best_concept_sc + 0.08f && color_idx[0] < 0 && !(mods & MOD_MAKE)));
    if (prefer_builtin) {
        return voice_commands_execute(s_ph_builtins[best_builtin].cmd_id, toast_out, toast_sz);
    }

    /* Compose a custom fidget from concept + spoken colors + modifiers! */
    if (best_concept >= 0 || color_idx[0] >= 0) {
        bog_custom_fidget_t spec;
        int recipe_id = (best_concept >= 0) ? s_ph_concepts[best_concept].cmd_id : VCMD_MAKE_SURPRISE;
        if (!get_recipe_spec(recipe_id, &spec)) {
            get_recipe_spec(VCMD_MAKE_SURPRISE, &spec);
        }

        if (color_idx[0] >= 0 && color_idx[1] >= 0) {
            spec.color1 = s_ph_colors[color_idx[0]].primary;
            spec.color2 = s_ph_colors[color_idx[1]].primary;
        } else if (color_idx[0] >= 0) {
            spec.color1 = s_ph_colors[color_idx[0]].primary;
            spec.color2 = s_ph_colors[color_idx[0]].secondary;
        }

        if (mods & MOD_FAST)   spec.speed = (uint8_t)(spec.speed + 25 > 95 ? 95 : spec.speed + 25);
        if (mods & MOD_SLOW)   spec.speed = (uint8_t)(spec.speed < 30 ? 15 : spec.speed - 22);
        if (mods & MOD_BIG)    spec.size  = (uint8_t)(spec.size + 20 > 95 ? 95 : spec.size + 20);
        if (mods & MOD_SMALL)  spec.size  = (uint8_t)(spec.size < 32 ? 20 : spec.size - 18);
        if (mods & MOD_GLOW)   spec.glow  = 1;
        if (mods & MOD_BOUNCY) spec.sound = CUSTOM_SOUND_BOING;

        /* Friendly dynamic name (max 15 chars for bog_custom_fidget_t.name[16]) */
        const char *base_name = (best_concept >= 0) ? s_ph_concepts[best_concept].short_name : "Glow";
        if (color_idx[0] >= 0 && color_idx[1] >= 0) {
            snprintf(spec.name, sizeof(spec.name), "%s %s",
                     s_ph_colors[color_idx[0]].label, base_name);
            snprintf(spec.prompt, sizeof(spec.prompt), "voice: %s %s %s",
                     s_ph_colors[color_idx[0]].word, s_ph_colors[color_idx[1]].word,
                     best_concept >= 0 ? s_ph_concepts[best_concept].word : "fidget");
        } else if (color_idx[0] >= 0) {
            snprintf(spec.name, sizeof(spec.name), "%s %s",
                     s_ph_colors[color_idx[0]].label, base_name);
            snprintf(spec.prompt, sizeof(spec.prompt), "voice: %s %s",
                     s_ph_colors[color_idx[0]].word,
                     best_concept >= 0 ? s_ph_concepts[best_concept].word : "fidget");
        }

        bool ok = save_and_launch_custom(&spec, toast_out, toast_sz);
        if (ok && color_idx[0] >= 0 && color_idx[1] >= 0) {
            snprintf(toast_out, toast_sz, "%s+%s %s",
                     s_ph_colors[color_idx[0]].label,
                     s_ph_colors[color_idx[1]].label,
                     base_name);
        }
        return ok;
    }

    return false;
}
