#include "ddp_service.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "controller.h"
#include "effects_engine.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "light_config.h"
#include "lwip/sockets.h"
#include "nvs.h"

#define DDP_NAMESPACE "light_ddp"
#define DDP_CONFIG_KEY "config_v1"
#define DDP_TICK_MS 10
#define TEST_DURATION_MS 700

static SemaphoreHandle_t lock;
static struct ddp_config config;
static struct ddp_status stats;
static uint32_t revision;
static uint32_t last_packet_ms;
static bool got_packet;
static bool released;
static bool safety_stop;
static uint32_t test_revision;
static uint16_t test_pixel;
static uint8_t test_color[3];
static uint8_t staging[DDP_MAX_PIXELS * 3];
static uint8_t complete[DDP_MAX_PIXELS * 3];
static uint8_t test_frame[DDP_MAX_PIXELS * 3];
static struct ddp_config stored_config;

static uint32_t millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void defaults_from_names(void)
{
    static const char *const labels[] = {"BeeEye", "Derby", "Wash", "RGBW"};
    static const char *const names[][5] = {
        {NULL, "Green BeeEye", "Blue BeeEye", NULL, "Amber BeeEye"},
        {"Derby Red", "Derby Green", "Derby Blue"},
        {"Red Wash", "Green Wash", "Blue Wash"},
        {"Red Water", "Green Water", "Blue Water", "White Water"},
    };
    static const char *const motor_names[] = {"Water Motor", "BeeEye Motor", "Laser Motors", "Derby Motor"};
    struct light_config current;
    light_config_snapshot(&current);
    for (unsigned i = 0; i < 4; i++) {
        struct ddp_mapping *m = &config.maps[i];
        snprintf(m->name, sizeof(m->name), "%s", labels[i]);
        m->pixel = i;
        m->kind = i == 3 ? DDP_RGBW : i == 0 ? DDP_RGBA : DDP_RGB;
        for (unsigned c = 0; c < 5; c++) {
            for (unsigned ch = 0; ch < LIGHT_CHANNEL_COUNT; ch++) {
                if ((DDP_LIGHT_MASK & (1u << ch)) && names[i][c] &&
                    !strcasecmp(current.names[ch], names[i][c])) {
                    m->output[c] = ch;
                    m->enabled = 1;
                    break;
                }
            }
        }
        for (unsigned ch = 0; ch < LIGHT_CHANNEL_COUNT; ch++) {
            if ((DDP_MOTOR_MASK & (1u << ch)) && !strcasecmp(current.names[ch], motor_names[i])) {
                config.motors[i].output = ch;
                break;
            }
        }
        config.motors[i].pixel = 6 + i;
        config.motors[i].mode = MOTOR_PIXEL;
        config.motors[i].boost_ms = 300;
    }

    static const struct {
        const char *name;
        uint16_t pixel;
        uint16_t source;
        uint16_t output;
    } emitters[] = {
        {"Red Laser", 4, 0, 16},
        {"Green Laser", 5, 1, 18},
        {"Green Star Laser", 10, 1, 17},
    };
    for (unsigned i = 0; i < sizeof(emitters) / sizeof(emitters[0]); i++) {
        struct ddp_mapping *m = &config.maps[4 + i];
        snprintf(m->name, sizeof(m->name), "%s", emitters[i].name);
        m->pixel = emitters[i].pixel;
        m->kind = DDP_COMPONENT;
        m->source = emitters[i].source;
        m->output[0] = emitters[i].output;
        m->enabled = 1;
    }
}

/* v1 reserved these exact virtuals but deliberately left them unassigned.
 * Preserve every other saved mapping and setting while completing that
 * reservation on upgrade. */
static bool upgrade_v1_emitters(struct ddp_config *next)
{
    static const struct {
        const char *name;
        uint16_t pixel, source, output;
    } emitters[] = {
        {"Red Laser", 4, 0, 16},
        {"Green Laser", 5, 1, 18},
        {"Green Star Laser", 10, 1, 17},
    };

    if (next->version != 1)
        return false;
    next->version = DDP_CONFIG_VERSION;
    for (unsigned i = 0; i < sizeof(emitters) / sizeof(emitters[0]); i++) {
        struct ddp_mapping *m = &next->maps[4 + i];
        if (strcmp(m->name, emitters[i].name) != 0)
            continue;
        m->pixel = emitters[i].pixel;
        m->kind = DDP_COMPONENT;
        m->source = emitters[i].source;
        m->output[0] = emitters[i].output;
        m->limit[0] = 1000;
        m->enabled = 1;
    }
    return ddp_config_valid(next);
}

void ddp_config_get(struct ddp_config *out)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = config;
    xSemaphoreGive(lock);
}

esp_err_t ddp_config_save(const struct ddp_config *next)
{
    struct ddp_config updated = *next;
    if (updated.version == 1) {
        if (!upgrade_v1_emitters(&updated))
            return ESP_ERR_INVALID_ARG;
    } else if (!ddp_config_valid(&updated)) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(DDP_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK)
        return err;
    err = nvs_set_blob(nvs, DDP_CONFIG_KEY, &updated, sizeof(updated));
    if (err == ESP_OK)
        err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err == ESP_OK) {
        xSemaphoreTake(lock, portMAX_DELAY);
        config = updated;
        revision++;
        xSemaphoreGive(lock);
        controller_motor_config(&updated);
    }
    return err;
}

void ddp_status_get(struct ddp_status *out)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = stats;
    out->age_ms = got_packet ? (int32_t)(millis() - last_packet_ms) : -1;
    out->released = released;
    out->active &= !released && !safety_stop;
    xSemaphoreGive(lock);
}

void ddp_release(bool release)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    released = release;
    revision++;
    xSemaphoreGive(lock);
    if (!release)
        effects_external_takeover(true);
}

esp_err_t ddp_all_off(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    released = true;
    revision++;
    esp_err_t err = controller_all_off();
    xSemaphoreGive(lock);
    return err;
}

esp_err_t ddp_emergency(bool stop)
{
    esp_err_t shutdown = stop ? controller_emergency(true) : ESP_OK;
    xSemaphoreTake(lock, portMAX_DELAY);
    safety_stop = true;
    revision++;
    xSemaphoreGive(lock);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(DDP_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, "stopped", stop);
        if (err == ESP_OK)
            err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (!stop && err == ESP_OK) {
        controller_emergency(false);
        xSemaphoreTake(lock, portMAX_DELAY);
        safety_stop = false;
        revision++;
        xSemaphoreGive(lock);
    }
    return err == ESP_OK ? shutdown : err;
}

esp_err_t ddp_test_pixel(uint16_t pixel, const uint8_t color[3])
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool allowed = pixel < config.pixels && !safety_stop && !released && !stats.active;
    if (allowed) {
        test_pixel = pixel;
        memcpy(test_color, color, sizeof(test_color));
        test_revision++;
    }
    xSemaphoreGive(lock);
    return allowed ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static int open_listener(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd >= 0) {
        struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(port)};
        if (bind(fd, (struct sockaddr *)&local, sizeof(local)) != 0) {
            close(fd);
            fd = -1;
        }
    }
    return fd;
}

static void status_reply(int fd, const uint8_t *data, size_t size, struct sockaddr_in *src)
{
    static const char json[] = "{\"status\":{\"man\":\"SPOOBOOLA\",\"mod\":\"SPOOBOOLA\",\"ver\":\"1\",\"push\":true,\"ntp\":false}}";
    if (size != 10 || data[0] != 0x42 || data[3] != 251)
        return;
    uint8_t reply[10 + sizeof(json) - 1] = {0x45, 0, 0, 251, 0, 0, 0, 0, 0, sizeof(json) - 1};
    memcpy(reply + 10, json, sizeof(json) - 1);
    sendto(fd, reply, sizeof(reply), MSG_DONTWAIT, (struct sockaddr *)src, sizeof(*src));
}

static void ddp_task(void *unused)
{
    (void)unused;
    static struct ddp_config active_config;
    static uint8_t packet[DDP_MAX_PIXELS * 3 + 11];
    static struct ddp_motor_state motors[DDP_MOTORS];
    uint32_t current_revision = UINT32_MAX, current_test = 0;
    uint32_t last_push = 0, last_data = 0, last_apply = millis(), next_apply = millis(), next_bind = 0;
    uint32_t window = millis(), rx_window = 0, tx_window = 0;
    uint32_t packet_count = 0, errors = 0, pushes = 0, applied = 0, coalesced = 0;
    uint32_t source = 0, test_started = 0;
    uint16_t source_port = 0, listening_port = 0, tested_pixel = 0;
    uint8_t last_sequence = 0;
    uint32_t last_offset = 0;
    uint16_t last_length = 0;
    bool last_was_push = false;
    bool have_push = false, source_valid = false, pending = false, testing = false;
    bool base_owned = false, owned_test = false;
    uint32_t motor_owned = 0;
    int fd = -1;
    for (;;) {
        uint32_t now = millis();
        xSemaphoreTake(lock, portMAX_DELAY);
        bool blocked = released || safety_stop;
        if (current_revision != revision) {
            active_config = config;
            current_revision = revision;
            have_push = source_valid = testing = pending = false;
            memset(staging, 0, sizeof(staging));
            memset(complete, 0, sizeof(complete));
            if (fd >= 0 && (!active_config.enabled || listening_port != active_config.port)) {
                close(fd);
                fd = -1;
            }
            next_bind = next_apply = now;
        }
        if (test_revision != current_test) {
            current_test = test_revision;
            memset(test_frame, 0, sizeof(test_frame));
            if (test_pixel < active_config.pixels) {
                memcpy(test_frame + test_pixel * 3u, test_color, sizeof(test_color));
                tested_pixel = test_pixel;
                test_started = now;
                testing = true;
            }
        }
        xSemaphoreGive(lock);
        if (fd < 0 && active_config.enabled && (int32_t)(now - next_bind) >= 0) {
            fd = open_listener(active_config.port);
            listening_port = active_config.port;
            next_bind = now + 1000;
            if (fd < 0)
                errors++;
        }
        if (have_push && now - last_push >= active_config.timeout) {
            have_push = source_valid = pending = false;
            memset(complete, 0, sizeof(complete));
            memset(staging, 0, sizeof(staging));
        }
        if (source_valid && now - last_data >= active_config.timeout) {
            source_valid = false;
            memcpy(staging, complete, sizeof(staging));
        }

        for (unsigned i = 0; fd >= 0 && i < 48; i++) {
            struct sockaddr_in src;
            socklen_t slen = sizeof(src);
            int size = recvfrom(fd, packet, sizeof(packet), MSG_DONTWAIT,
                                (struct sockaddr *)&src, &slen);
            if (size < 0) {
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    close(fd);
                    fd = -1;
                    errors++;
                }
                break;
            }
            if (size == 10 && packet[0] == 0x42 && packet[3] == 251) {
                status_reply(fd, packet, size, &src);
                continue;
            }
            packet_count++;
            struct ddp_packet p;
            size_t frame_size = 3u * active_config.pixels;
            if (!ddp_parse(packet, size, frame_size, active_config.destination, &p)) {
                errors++;
                continue;
            }
            if (blocked || (source_valid && (source != src.sin_addr.s_addr ||
                   source_port != src.sin_port)))
                continue;
            if (!source_valid) {
                if (p.length == 0)
                    continue;
                source = src.sin_addr.s_addr;
                source_port = src.sin_port;
                source_valid = true;
                last_sequence = 0;
            }
            if (p.sequence && p.sequence == last_sequence && p.offset == last_offset &&
                p.length == last_length && p.push == last_was_push &&
                !memcmp(staging + p.offset, p.data, p.length))
                continue;
            last_sequence = p.sequence;
            last_offset = p.offset;
            last_length = p.length;
            last_was_push = p.push;
            last_data = now;
            if (ddp_assemble(staging, complete, frame_size, &p)) {
                last_push = now;
                have_push = true;
                testing = false;
                if (pending)
                    coalesced++;
                pending = true;
                pushes++;
                rx_window++;
            }
        }

        if (testing && now - test_started >= TEST_DURATION_MS)
            testing = false;
        uint32_t elapsed = now - last_apply;
        uint32_t period = (1000u + active_config.fps / 2u) / active_config.fps;
        if ((int32_t)(now - next_apply) >= 0) {
            next_apply += period;
            if ((int32_t)(now - next_apply) >= 0)
                next_apply = now + period;
            last_apply = now;
            bool active = have_push && !blocked;
            uint16_t duty[LIGHT_CHANNEL_COUNT] = {0};
            uint32_t mask = (active || (testing && !blocked))
                ? ddp_map_frame(&active_config, active ? complete : test_frame, duty) : 0;
            if (testing && !active) {
                uint32_t test_mask = 0;
                for (unsigned i = 0; i < DDP_MAX_MAPS; i++) {
                    const struct ddp_mapping *m = &active_config.maps[i];
                    if (!m->enabled || m->kind == DDP_UNUSED || m->pixel != tested_pixel)
                        continue;
                    for (unsigned j = 0; j < DDP_COMPONENTS; j++)
                        if (m->output[j] < LIGHT_CHANNEL_COUNT)
                            test_mask |= 1u << m->output[j];
                }
                mask &= test_mask;
            }
            unsigned average = 0;
            if (active) {
                for (unsigned i = 0; i < active_config.pixels; i++)
                    average += ddp_luminance(complete + 3u * i);
                average /= active_config.pixels;
            }
            struct controller_status outputs = {0};
            if (!active && !testing && !blocked) {
                for (unsigned i = 0; i < DDP_MOTORS; i++)
                    if (active_config.motors[i].mode == MOTOR_LIGHT) {
                        controller_get_status(&outputs);
                        break;
                    }
            }
            uint32_t requested_motors = 0;
            for (unsigned i = 0; i < DDP_MOTORS; i++) {
                const struct ddp_motor *m = &active_config.motors[i];
                if (m->mode == MOTOR_MANUAL || m->output == DDP_NO_OUTPUT) {
                    motors[i] = (struct ddp_motor_state){0};
                    continue;
                }
                unsigned light = active ? ddp_luminance(complete + 3u * m->pixel) : 0;
                if (m->mode == MOTOR_LIGHT) {
                    light = 0;
                    for (unsigned j = 0; j < DDP_MAX_MAPS; j++) {
                        const struct ddp_mapping *map = &active_config.maps[j];
                        if (!map->enabled || map->kind == DDP_UNUSED || map->pixel != m->pixel)
                            continue;
                        for (unsigned k = 0; k < DDP_COMPONENTS; k++) {
                            uint16_t output = map->output[k];
                            if (output >= LIGHT_CHANNEL_COUNT)
                                continue;
                            uint16_t level = active ? duty[output] : outputs.duty[output];
                            if (level > light)
                                light = level;
                        }
                    }
                }
                unsigned demand = 0;
                if (!blocked && !testing && (active_config.enabled || m->mode == MOTOR_LIGHT)) {
                    switch (m->mode) {
                    case MOTOR_STREAM: demand = active ? m->fixed : 0; break;
                    case MOTOR_LIGHT: demand = light >= 20 ? m->fixed : 0; break;
                    case MOTOR_PIXEL: demand = light; break;
                    case MOTOR_INTENSITY: demand = average; break;
                    default: break;
                    }
                }
                uint32_t bit = 1u << m->output;
                if (m->mode == MOTOR_OFF || blocked || (!active_config.enabled && m->mode != MOTOR_LIGHT)) {
                    motors[i] = (struct ddp_motor_state){0};
                } else {
                    duty[m->output] = ddp_motor_step(m, &motors[i], demand, elapsed);
                }
                if (demand || duty[m->output] ||
                    (active && m->mode != MOTOR_OFF) ||
                    (motor_owned & bit && motors[i].speed > 0))
                    requested_motors |= bit;
            }
            uint32_t ownership = mask | requested_motors;
            if (ownership || base_owned) {
                bool sent = false;
                xSemaphoreTake(lock, portMAX_DELAY);
                esp_err_t err = ESP_ERR_TIMEOUT;
                if (current_revision == revision)
                    err = controller_ddp_apply(ownership, duty,
                        active_config.manual_override,
                        blocked || testing || owned_test ? DDP_OFF : active_config.fallback,
                        &sent);
                xSemaphoreGive(lock);
                if (err == ESP_OK) {
                    base_owned = ownership != 0;
                    owned_test = testing && ownership != 0;
                    motor_owned = requested_motors;
                    pending = false;
                } else if (err == ESP_ERR_INVALID_STATE) {
                    base_owned = false;
                    motor_owned = 0;
                }
                if (sent) {
                    applied++;
                    tx_window++;
                }
            } else {
                pending = false;
            }
        }

        xSemaphoreTake(lock, portMAX_DELAY);
        stats.packets = packet_count;
        stats.errors = errors;
        stats.pushes = pushes;
        stats.applied = applied;
        stats.coalesced = coalesced;
        stats.active = have_push && !blocked;
        stats.listening = fd >= 0;
        got_packet = source_valid || pushes != 0;
        last_packet_ms = last_data;
        if (now - window >= 1000) {
            stats.incoming_fps = (rx_window * 1000 + (now - window) / 2) / (now - window);
            stats.applied_fps = (tx_window * 1000 + (now - window) / 2) / (now - window);
            window = now;
            rx_window = tx_window = 0;
        }
        if (testing || have_push)
            memcpy(stats.preview, testing ? test_frame : complete, sizeof(stats.preview));
        else
            memset(stats.preview, 0, sizeof(stats.preview));
        xSemaphoreGive(lock);
        vTaskDelay(pdMS_TO_TICKS(DDP_TICK_MS));
    }
}

void ddp_service_start(void)
{
    lock = xSemaphoreCreateMutex();
    ddp_defaults(&config);
    defaults_from_names();
    nvs_handle_t nvs;
    bool upgraded = false;
    if (nvs_open(DDP_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        size_t len = sizeof(stored_config);
        if (nvs_get_blob(nvs, DDP_CONFIG_KEY, &stored_config, &len) == ESP_OK &&
            len == sizeof(stored_config) && ddp_config_valid(&stored_config))
            config = stored_config;
        else if (len == sizeof(stored_config) && upgrade_v1_emitters(&stored_config)) {
            config = stored_config;
            upgraded = true;
        }
        uint8_t saved = 0;
        if (nvs_get_u8(nvs, "stopped", &saved) == ESP_OK && saved) {
            safety_stop = true;
            controller_emergency(true);
        }
        nvs_close(nvs);
    }
    if (upgraded && nvs_open(DDP_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        if (nvs_set_blob(nvs, DDP_CONFIG_KEY, &config, sizeof(config)) == ESP_OK)
            nvs_commit(nvs);
        nvs_close(nvs);
    }
    controller_motor_config(&config);
    if (xTaskCreate(ddp_task, "light_ddp", 5632, NULL, 3, NULL) != pdPASS)
        ESP_LOGE("ddp", "Could not start UDP receiver");
}
