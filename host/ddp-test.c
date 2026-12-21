#include "ddp_model.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void packets(void)
{
    uint8_t staged[6] = {0}, frame[6] = {0};
    uint8_t a[] = {0x40, 1, 0x0b, 1, 0, 0, 0, 3, 0, 3, 9, 8, 7};
    uint8_t b[] = {0x41, 2, 0x0b, 1, 0, 0, 0, 0, 0, 3, 1, 2, 3};
    struct ddp_packet p;
    assert(ddp_parse(a, sizeof(a), sizeof(frame), 1, &p));
    assert(!ddp_assemble(staged, frame, sizeof(frame), &p));
    assert(!memcmp(frame, (uint8_t[6]){0}, sizeof(frame)));
    assert(ddp_parse(b, sizeof(b), sizeof(frame), 1, &p));
    assert(ddp_assemble(staged, frame, sizeof(frame), &p));
    assert(!memcmp(frame, (uint8_t[]){1, 2, 3, 9, 8, 7}, sizeof(frame)));
    b[10] = 4;
    assert(ddp_parse(b, sizeof(b), sizeof(frame), 1, &p));
    assert(ddp_assemble(staged, frame, sizeof(frame), &p));
    assert(!memcmp(frame, (uint8_t[]){4, 2, 3, 9, 8, 7}, sizeof(frame)));
    assert(!ddp_parse(a, 9, sizeof(frame), 1, &p));
    assert(!ddp_parse(a, sizeof(a) - 1, sizeof(frame), 1, &p));
    assert(!ddp_parse(a, sizeof(a), sizeof(frame), 2, &p));
    a[3] = 255;
    assert(ddp_parse(a, sizeof(a), sizeof(frame), 1, &p));
    a[7] = 4;
    assert(!ddp_parse(a, sizeof(a), sizeof(frame), 1, &p));
    a[4] = 255;
    assert(!ddp_parse(a, sizeof(a), sizeof(frame), 1, &p));
    a[0] = 0x50;
    assert(!ddp_parse(a, sizeof(a), sizeof(frame), 1, &p));
    uint8_t push[] = {0x41, 0, 0, 255, 0, 0, 0, 0, 0, 0};
    assert(ddp_parse(push, sizeof(push), sizeof(frame), 1, &p) && p.push);
    push[0] = 0x40;
    assert(!ddp_parse(push, sizeof(push), sizeof(frame), 1, &p));
}

static void mappings(void)
{
    struct ddp_config c;
    ddp_defaults(&c);
    assert(ddp_config_valid(&c));
    assert(!(DDP_RENDER_MASK & (DDP_MOTOR_MASK | (1u << DDP_FAN_ID))));
    struct ddp_mapping *m = &c.maps[0];
    uint16_t duty[PROTOCOL_CHANNEL_COUNT] = {0};
    uint8_t frame[12] = {255, 128, 64};
    m->enabled = 1;
    m->kind = DDP_RGB;
    m->output[0] = 4; m->output[1] = 21; m->output[2] = 20;
    assert(ddp_config_valid(&c));
    uint32_t mask = ddp_map_frame(&c, frame, duty);
    assert(mask == ((1u << 4) | (1u << 20) | (1u << 21)));
    assert(duty[4] == 1000 && duty[21] == 502 && duty[20] == 251);
    m->kind = DDP_RGBW;
    m->output[3] = 9;
    m->limit[0] = 300;
    assert(ddp_map_frame(&c, frame, duty) & (1u << 9));
    assert(duty[4] == 300 && duty[9] == 251 && duty[20] == 0);
    m->kind = DDP_RGBA;
    m->output[4] = 19;
    assert(ddp_config_valid(&c));
    ddp_map_frame(&c, frame, duty);
    assert(duty[19] == 1000 && duty[4] == 0);
    m->kind = DDP_RGBWA;
    ddp_map_frame(&c, frame, duty);
    assert(duty[9] == 251 && duty[19] == 502 && duty[4] == 247);
    m->kind = DDP_MONO;
    m->source = 3;
    m->limit[0] = 1000;
    m->gamma = 200;
    ddp_map_frame(&c, frame, duty);
    assert(duty[4] > 200 && duty[4] < 400);
    m->kind = DDP_COMPONENT;
    m->source = 2;
    m->gamma = 100;
    m->invert = 1;
    ddp_map_frame(&c, frame, duty);
    assert(duty[4] == 749);
    m->output[0] = DDP_FAN_ID;
    assert(!ddp_config_valid(&c));
    m->output[0] = 16;
    assert(ddp_config_valid(&c));
    m->output[0] = 2;
    assert(!ddp_config_valid(&c));
    m->output[0] = 4;
    c.maps[1] = *m;
    assert(!ddp_config_valid(&c));
    c.maps[1].output[0] = 7;
    assert(ddp_config_valid(&c));
    assert(ddp_map_frame(&c, frame, duty) == ((1u << 4) | (1u << 7)));
    c.version++;
    assert(!ddp_config_valid(&c));
}

static void independent_color_pixels(void)
{
    struct ddp_config config;
    ddp_defaults(&config);
    assert(config.pixels == 11);

    struct ddp_mapping *red = &config.maps[0];
    struct ddp_mapping *green = &config.maps[1];
    red->enabled = green->enabled = 1;
    red->kind = green->kind = DDP_COMPONENT;
    red->pixel = 4;
    green->pixel = 5;
    red->source = 0;
    green->source = 1;
    red->output[0] = 4;
    green->output[0] = 7;
    red->brightness = 600;
    green->limit[0] = 250;
    assert(ddp_config_valid(&config));

    uint8_t frame[30] = {[12] = 255, [13] = 255, [15] = 255, [16] = 128};
    uint16_t duty[PROTOCOL_CHANNEL_COUNT] = {0};
    assert(ddp_map_frame(&config, frame, duty) == ((1u << 4) | (1u << 7)));
    assert(duty[4] == 600 && duty[7] == 250);

    frame[12] = 0;
    ddp_map_frame(&config, frame, duty);
    assert(duty[4] == 0 && duty[7] == 250);

    frame[12] = 128;
    frame[16] = 0;
    ddp_map_frame(&config, frame, duty);
    assert(duty[4] == 301 && duty[7] == 0);
}

static void emitter_components(void)
{
    struct ddp_config config;
    ddp_defaults(&config);
    const unsigned pixels[] = {4, 5, 10};
    const unsigned channels[] = {16, 18, 17};
    const unsigned components[] = {0, 1, 1};
    for (unsigned i = 0; i < 3; i++) {
        struct ddp_mapping *map = &config.maps[i];
        map->enabled = 1;
        map->kind = DDP_COMPONENT;
        map->pixel = pixels[i];
        map->source = components[i];
        map->output[0] = channels[i];
    }

    assert(ddp_config_valid(&config));
    uint8_t frame[33] = {0};
    uint16_t duty[PROTOCOL_CHANNEL_COUNT] = {0};
    for (unsigned i = 0; i < 3; i++) {
        frame[3 * pixels[i] + (components[i] + 1) % 3] = 255;
        frame[3 * pixels[i] + components[i]] = 128;
        assert(ddp_map_frame(&config, frame, duty) == DDP_LASER_MASK);
        for (unsigned j = 0; j < 3; j++)
            assert(duty[channels[j]] == (i == j ? 502 : 0));
        frame[3 * pixels[i] + components[i]] = 0;
        ddp_map_frame(&config, frame, duty);
        assert(duty[channels[i]] == 0);
    }
}

static void motors(void)
{
    struct ddp_config c;
    ddp_defaults(&c);
    struct ddp_motor *m = &c.motors[0];
    struct ddp_motor_state s = {0};
    m->boost_ms = 100;
    for (unsigned i = 0; i < 5; i++)
        assert(ddp_motor_step(m, &s, 100, 20) == 0);
    assert(ddp_motor_step(m, &s, 100, 20) == m->boost);
    for (unsigned i = 0; i < 30; i++)
        ddp_motor_step(m, &s, 100, 20);
    assert(s.speed >= m->minimum);
    for (unsigned i = 0; i < 10; i++)
        assert(ddp_motor_step(m, &s, 0, 20) >= m->minimum);
    for (unsigned i = 0; i < 100; i++)
        ddp_motor_step(m, &s, 0, 20);
    assert(s.speed == 0);
    m->output = DDP_FAN_ID;
    assert(!ddp_config_valid(&c));
}

int main(void)
{
    packets();
    mappings();
    independent_color_pixels();
    emitter_components();
    motors();
    puts("DDP parsing, segmented PUSH, RGB/RGBW/RGBA/RGBWA/mono, independent color pixels, roles, version and motor tests passed");
}
