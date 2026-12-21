#ifndef PERIPHERAL_CHANNELS_H
#define PERIPHERAL_CHANNELS_H

#include <stdint.h>
#include "protocol.h"

enum {
    CHANNEL_COUNT = PROTOCOL_CHANNEL_COUNT,
    CHANNEL_DUTY_MAX = 1000,
    CHANNEL_NONE = 0xffffffffu
};

void channels_init(void);
void channels_all_off(void);
uint8_t channels_set(uint32_t channel, uint16_t duty);
uint8_t channels_set_many(const uint8_t *payload, uint16_t length);
void channels_tick(void);
uint32_t channels_available_mask(void);
uint32_t channels_active_mask(void);
void channels_state(uint8_t *output);
void channels_caps(uint8_t *output);
/* current level, reserved, samples/high-samples/rising-edges as LE16 */
void channels_audio_state(uint8_t *output);

#endif
