#ifndef SPOO_AUDIO_ENGINE_H
#define SPOO_AUDIO_ENGINE_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define AUDIO_INPUT_FACTORY_GATE (-2)

/* The discovered board has no verified ADC microphone route.  The capture
 * backend stays explicitly unavailable until a safe, wired ADC1 GPIO is set. */
struct audio_status {
    bool enabled, available, calibrated, silence, beat;
    int8_t input_gpio;
    uint16_t level, bass, mid, treble, noise_floor, transient;
    uint32_t samples;
};

void audio_engine_init(void);
void audio_status_get(struct audio_status *out);
esp_err_t audio_engine_configure(bool enabled, int8_t input_gpio,
                                 uint16_t sensitivity, uint16_t attack,
                                 uint16_t decay);
bool audio_engine_factory_gate_enabled(void);
void audio_engine_digital_submit(uint16_t samples, uint16_t high_samples,
                                 uint16_t rising_edges, bool level);
void audio_engine_digital_unavailable(void);

#endif
