#ifndef SPOO_DDP_MODEL_H
#define SPOO_DDP_MODEL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

enum {
    /* Version 2 enables the three established laser-emitter DDP mappings. */
    DDP_CONFIG_VERSION = 2, DDP_MAX_PIXELS = 512, DDP_MAX_MAPS = 16,
    DDP_MOTORS = 4, DDP_COMPONENTS = 5, DDP_NO_OUTPUT = 255,
    DDP_FAN_ID = 6,
    /* Verified v0.4 board roles, never inferred from mutable labels. */
    DDP_MOTOR_MASK = 0x00000f, DDP_LASER_MASK = 0x070000,
    DDP_LIGHT_MASK = 0x38ff90,
    DDP_RENDER_MASK = DDP_LIGHT_MASK | DDP_LASER_MASK,
};

enum ddp_kind { DDP_UNUSED, DDP_RGB, DDP_RGBW, DDP_RGBA, DDP_RGBWA, DDP_MONO, DDP_COMPONENT };
enum ddp_fallback { DDP_OFF, DDP_HOLD, DDP_RESTORE };
enum ddp_motor_mode { MOTOR_OFF, MOTOR_STREAM, MOTOR_LIGHT, MOTOR_PIXEL, MOTOR_INTENSITY, MOTOR_MANUAL };

struct ddp_mapping {
    char name[32];
    uint16_t pixel, brightness, gamma, white, amber;
    uint16_t output[DDP_COMPONENTS], limit[DDP_COMPONENTS], gain[DDP_COMPONENTS];
    uint16_t enabled, kind, source, invert;
};

struct ddp_motor {
    uint16_t output, mode, pixel, fixed, minimum, maximum, smoothing;
    uint16_t accel, decel, boost, boost_ms, stop_ms;
};

struct ddp_config {
    uint32_t version;
    uint16_t enabled, port, pixels, fps, timeout, fallback, manual_override, destination;
    struct ddp_mapping maps[DDP_MAX_MAPS];
    struct ddp_motor motors[DDP_MOTORS];
};

struct ddp_packet {
    const uint8_t *data;
    uint32_t offset;
    uint16_t length;
    uint8_t sequence;
    bool push;
};

struct ddp_motor_state {
    float filtered, speed;
    uint32_t demand_ms, boost_ms, idle_ms;
};

bool ddp_parse(const uint8_t *data, size_t size, size_t capacity,
               uint8_t destination, struct ddp_packet *packet);
bool ddp_assemble(uint8_t *staged, uint8_t *committed, size_t capacity,
                  const struct ddp_packet *packet);
void ddp_defaults(struct ddp_config *config);
bool ddp_config_valid(const struct ddp_config *config);
uint32_t ddp_map_frame(const struct ddp_config *config, const uint8_t *pixels,
                       uint16_t *duty);
uint16_t ddp_luminance(const uint8_t *rgb);
uint16_t ddp_motor_step(const struct ddp_motor *config, struct ddp_motor_state *state,
                       uint16_t demand, uint32_t elapsed_ms);
#endif
