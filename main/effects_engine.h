#ifndef SPOO_EFFECTS_ENGINE_H
#define SPOO_EFFECTS_ENGINE_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Renderer ownership is deliberately separate from DDP ownership. */
enum effects_mode {
    EFFECTS_MODE_MANUAL = 0, EFFECTS_MODE_AUTONOMOUS, EFFECTS_MODE_AUDIO,
    EFFECTS_MODE_EXTERNAL, EFFECTS_MODE_OFF,
};

enum effects_id {
    EFFECT_OFF = 0,
    EFFECT_ABYSS, EFFECT_REACTOR, EFFECT_CYBERPUNK, EFFECT_INFERNO,
    EFFECT_GLACIER, EFFECT_BLACK_MASS, EFFECT_HYPERSPACE, EFFECT_ACID_TRIP,
    EFFECT_CHRISTMAS, EFFECT_NEBULA, EFFECT_THUNDERSTORM, EFFECT_MIAMI_VICE,
    EFFECT_AURORA, EFFECT_OCEAN, EFFECT_LAVA, EFFECT_POLYRHYTHM,
    EFFECT_ORBITAL, EFFECT_PENDULUM, EFFECT_LIVING_MACHINE,
    EFFECT_CALL_AND_RESPONSE, EFFECT_ENTROPY, EFFECT_HEARTBEAT,
    EFFECT_ECLIPSE, EFFECT_DISCO_CLASSIC, EFFECT_FIRE,
    EFFECT_BASSQUAKE, EFFECT_DEATHPACT, EFFECT_FREQUENCY_SPLIT,
    EFFECT_DROP_DETECTOR, EFFECT_INDUSTRIAL, EFFECT_SYNTHWAVE,
    EFFECT_AMBIENT_REACTIVE, EFFECT_AUDIO_DISCO, EFFECT_AUDIO_FIRE,
    EFFECT_COUNT
};

enum fire_preset {
    FIRE_CANDLE = 0, FIRE_FIREPLACE, FIRE_CAMPFIRE, FIRE_BONFIRE,
    FIRE_WILDFIRE, FIRE_HELLFIRE,
};

struct effects_settings {
    uint32_t version;
    uint8_t mode, effect, fire_preset, enabled;
    uint16_t brightness, speed, fixture_mask;
    uint16_t fuel, cooling, turbulence, wind, spark, flame, movement, temperature;
    uint16_t sensitivity, attack, decay, frequency_response, silence_fallback;
    uint16_t cycle_seconds;
    uint32_t seed;
    uint32_t palette[5]; /* 0xRRGGBB, interpolation anchors */
};

struct effects_status {
    struct effects_settings settings;
    uint32_t frames, transitions, next_cycle_ms;
    bool running;
};

const char *effects_name(uint8_t effect);
const char *effects_mode_name(uint8_t mode);
void effects_engine_init(void);
esp_err_t effects_engine_start(void);
void effects_settings_get(struct effects_settings *out);
void effects_status_get(struct effects_status *out);
esp_err_t effects_settings_save(const struct effects_settings *settings);
esp_err_t effects_activate(uint8_t effect, uint8_t mode);
esp_err_t effects_random(void);
void effects_manual_takeover(void);
void effects_external_takeover(bool active);

#endif
