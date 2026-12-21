#include "ddp_model.h"
#include <math.h>
#include <string.h>

bool ddp_parse(const uint8_t *data, size_t size, size_t capacity,
               uint8_t destination, struct ddp_packet *packet)
{
    if (size < 10 || (data[0] & 0xfe) != 0x40 || (data[1] & 0xf0) ||
        (data[2] != 0x0b && data[2] != 0) ||
        (data[3] != destination && data[3] != 255))
        return false;
    uint32_t offset = ((uint32_t)data[4] << 24) | ((uint32_t)data[5] << 16) |
                      ((uint32_t)data[6] << 8) | data[7];
    uint16_t length = ((uint16_t)data[8] << 8) | data[9];
    if (size != 10u + length || offset > capacity || length > capacity - offset ||
        (length == 0 && !(data[0] & 1)))
        return false;
    *packet = (struct ddp_packet){data + 10, offset, length, data[1], (data[0] & 1) != 0};
    return true;
}

bool ddp_assemble(uint8_t *staged, uint8_t *committed, size_t capacity,
                  const struct ddp_packet *packet)
{
    memcpy(staged + packet->offset, packet->data, packet->length);
    if (packet->push)
        memcpy(committed, staged, capacity);
    return packet->push;
}

void ddp_defaults(struct ddp_config *config)
{
    memset(config, 0, sizeof(*config));
    config->version = DDP_CONFIG_VERSION;
    config->port = 4048;
    config->destination = 1;
    config->pixels = 11;
    config->fps = 30;
    config->timeout = 1200;
    for (unsigned i = 0; i < DDP_MAX_MAPS; i++) {
        struct ddp_mapping *m = &config->maps[i];
        m->brightness = m->white = m->amber = 1000;
        m->gamma = 100;
        for (unsigned j = 0; j < DDP_COMPONENTS; j++) {
            m->output[j] = DDP_NO_OUTPUT;
            m->limit[j] = m->gain[j] = 1000;
        }
    }
    for (unsigned i = 0; i < DDP_MOTORS; i++) {
        config->motors[i] = (struct ddp_motor){
            .output = DDP_NO_OUTPUT, .mode = MOTOR_MANUAL, .fixed = 500,
            .minimum = 400, .maximum = 1000, .smoothing = 350,
            .accel = 600, .decel = 800, .boost = 750, .stop_ms = 500,
        };
    }
}

static unsigned components(unsigned kind)
{
    static const uint8_t masks[] = {0, 7, 15, 23, 31, 1, 1};
    return masks[kind];
}

bool ddp_config_valid(const struct ddp_config *c)
{
    if (c->version != DDP_CONFIG_VERSION || c->enabled > 1 || c->port == 0 ||
        c->pixels == 0 || c->pixels > DDP_MAX_PIXELS || c->fps == 0 || c->fps > 60 ||
        c->timeout < 200 || c->timeout > 10000 || c->fallback > DDP_RESTORE ||
        c->manual_override > 1 || c->destination == 0 || c->destination > 245)
        return false;

    uint32_t assigned = 0;
    for (unsigned i = 0; i < DDP_MAX_MAPS; i++) {
        const struct ddp_mapping *m = &c->maps[i];
        if (memchr(m->name, 0, sizeof(m->name)) == NULL || m->enabled > 1 ||
            m->kind > DDP_COMPONENT || m->source > 3 || m->invert > 31 ||
            m->pixel >= c->pixels || m->brightness > 1000 || m->white > 1000 ||
            m->amber > 1000 || m->gamma < 50 || m->gamma > 400)
            return false;
        unsigned used = components(m->kind);
        for (unsigned j = 0; j < DDP_COMPONENTS; j++) {
            unsigned output = m->output[j];
            if (m->limit[j] > 1000 || m->gain[j] > 2000 ||
                (output != DDP_NO_OUTPUT &&
                 (output >= PROTOCOL_CHANNEL_COUNT || !(DDP_RENDER_MASK & (1u << output)))))
                return false;
            if (!m->enabled || !(used & (1u << j)) || output == DDP_NO_OUTPUT)
                continue;
            if (assigned & (1u << output))
                return false;
            assigned |= 1u << output;
        }
    }

    assigned = 0;
    for (unsigned i = 0; i < DDP_MOTORS; i++) {
        const struct ddp_motor *m = &c->motors[i];
        if (m->mode > MOTOR_MANUAL || m->pixel >= c->pixels ||
            m->minimum > m->maximum || m->maximum > 1000 || m->fixed > 1000 ||
            m->boost > 1000 || m->boost_ms > 5000 || m->stop_ms > 10000 ||
            m->smoothing > 5000 || m->accel > 10000 || m->decel > 10000)
            return false;
        if (m->output == DDP_NO_OUTPUT)
            continue;
        if (m->output >= PROTOCOL_CHANNEL_COUNT ||
            !(DDP_MOTOR_MASK & (1u << m->output)) || (assigned & (1u << m->output)))
            return false;
        assigned |= 1u << m->output;
    }
    return true;
}

uint16_t ddp_luminance(const uint8_t *rgb)
{
    return (uint16_t)((54u * rgb[0] + 183u * rgb[1] + 19u * rgb[2]) * 1000u / 65280u);
}

static unsigned min(unsigned a, unsigned b)
{
    return a < b ? a : b;
}

uint32_t ddp_map_frame(const struct ddp_config *config, const uint8_t *pixels, uint16_t *duty)
{
    uint32_t mask = 0;
    for (unsigned i = 0; i < DDP_MAX_MAPS; i++) {
        const struct ddp_mapping *m = &config->maps[i];
        if (!m->enabled || m->kind == DDP_UNUSED)
            continue;
        const uint8_t *rgb = pixels + 3u * m->pixel;
        unsigned values[] = {rgb[0], rgb[1], rgb[2], 0, 0};
        unsigned used = components(m->kind);
        if (used & 8) {
            values[3] = min(min(values[0], values[1]), values[2]) * m->white / 1000;
            for (unsigned j = 0; j < 3; j++)
                values[j] -= values[3];
        }
        if (used & 16) {
            /* Amber approximates RGB(255, 128, 0). */
            values[4] = min(values[0], 2 * values[1]) * m->amber / 1000;
            values[0] -= values[4];
            values[1] -= values[4] / 2;
        }
        if (m->kind == DDP_MONO || m->kind == DDP_COMPONENT)
            values[0] = m->source < 3 ? rgb[m->source] : ddp_luminance(rgb) * 255u / 1000u;
        for (unsigned j = 0; j < DDP_COMPONENTS; j++) {
            if (!(used & (1u << j)) || m->output[j] == DDP_NO_OUTPUT)
                continue;
            unsigned corrected = min(values[j] * m->gain[j] / 1000, 255);
            float linear = corrected / 255.0f;
            if (m->gamma != 100)
                linear = powf(linear, m->gamma / 100.0f);
            if (m->invert & (1u << j))
                linear = 1.0f - linear;
            unsigned level = (unsigned)(linear * m->brightness + 0.5f);
            duty[m->output[j]] = min(level, m->limit[j]);
            mask |= 1u << m->output[j];
        }
    }
    return mask;
}

uint16_t ddp_motor_step(const struct ddp_motor *m, struct ddp_motor_state *s,
                       uint16_t demand, uint32_t dt)
{
    float smoothing = (float)dt / (m->smoothing + (float)dt);
    s->filtered += (demand - s->filtered) * smoothing;
    if (demand >= 20) {
        s->demand_ms = min(s->demand_ms + dt, 200);
        s->idle_ms = 0;
    } else {
        s->demand_ms = 0;
        s->idle_ms = min(s->idle_ms + dt, 10001);
    }
    float target = 0;
    if (s->speed > 0 ? demand >= 20 || s->idle_ms < m->stop_ms : s->demand_ms >= 120) {
        target = fminf(m->maximum, fmaxf(m->minimum, s->filtered));
        if (s->speed == 0 && m->boost_ms != 0 && target > 0)
            s->boost_ms = m->boost_ms;
    }
    if (target > 0 && s->boost_ms != 0) {
        s->boost_ms -= min(s->boost_ms, dt);
        s->speed = fminf(m->maximum, fmaxf(target, m->boost));
        return (uint16_t)(s->speed + 0.5f);
    }
    s->boost_ms = 0;
    unsigned ramp = target > s->speed ? m->accel : m->decel;
    float change = ramp == 0 ? 1000.0f : 1000.0f * dt / ramp;
    s->speed += fminf(change, fmaxf(-change, target - s->speed));
    return (uint16_t)(s->speed + 0.5f);
}
