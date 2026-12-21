#ifndef CONTROLLER_H
#define CONTROLLER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "protocol.h"

enum light_effect_type {
    LIGHT_EFFECT_OFF = 0,
    LIGHT_EFFECT_SOLID = 1,
    LIGHT_EFFECT_BREATHE = 2,
    LIGHT_EFFECT_STROBE = 3,
    LIGHT_EFFECT_CHASE = 4,
    LIGHT_EFFECT_ALTERNATE = 5,
};

struct controller_status {
    bool online;
    uint32_t heartbeat_ms;
    uint32_t available_mask;
    uint16_t duty[PROTOCOL_CHANNEL_COUNT];
    uint32_t active_mask;
    uint8_t firmware_major;
    uint8_t firmware_minor;
    uint8_t channel_count;
    uint32_t frames;
    uint32_t failures;
    bool effect_active;
    uint8_t effect_type;
    uint32_t effect_mask;
    uint16_t effect_level;
    uint16_t effect_period_ms;
};

void controller_init(void);
esp_err_t controller_start(void);
void controller_stop(void);
void controller_get_status(struct controller_status *out);
esp_err_t controller_all_off(void);
esp_err_t controller_set_channel(uint8_t channel, uint16_t duty);
esp_err_t controller_apply_duties(const uint16_t *duty);
esp_err_t controller_set_group(uint8_t group_index, uint16_t duty);
esp_err_t controller_set_effect(uint8_t type, uint32_t mask,
        uint16_t level, uint16_t period_ms);
bool controller_return_swd(void);
struct ddp_config;
void controller_motor_config(const struct ddp_config *config);
esp_err_t controller_ddp_apply(uint32_t mask, const uint16_t *duties,
        bool manual_override, uint8_t fallback, bool *sent);
/* Shared procedural renderer path.  It owns only its selected fixture mask and
 * uses the same batched UART command and output limits as all other renderers. */
esp_err_t controller_procedural_apply(uint32_t mask, const uint16_t *duties);
void controller_procedural_release(bool turn_off);
esp_err_t controller_emergency(bool latched);
void controller_ownership(uint32_t *mask, uint32_t *override, bool *emergency);
esp_err_t controller_laser_arm(void);
esp_err_t controller_laser_pulse(uint8_t channel, uint16_t duty, uint16_t ms);

#endif
