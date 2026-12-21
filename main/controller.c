#include "controller.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "light_config.h"
#include "audio_engine.h"
#include "ddp_model.h"
#include "effects_engine.h"
#include "peripheral_link.h"
#include "protocol.h"

#define CONTROLLER_STACK_SIZE 4096
#define CONTROLLER_PRIORITY 5
#define CONTROLLER_LOOP_MS 50
#define CONTROLLER_CMD_TIMEOUT_MS 250
#define HEARTBEAT_INTERVAL_US 500000
#define STATE_POLL_INTERVAL_US 2000000
#define RECONNECT_INTERVAL_US 500000
#define AUDIO_POLL_INTERVAL_US 50000

static const char *TAG = "controller";
static SemaphoreHandle_t controller_lock;
static SemaphoreHandle_t task_done;
static TaskHandle_t controller_task_handle;
static volatile bool stop_requested;
static bool task_running;

static struct controller_status status;
static bool effect_active;
static uint8_t effect_type;
static uint32_t effect_mask;
static uint16_t effect_level;
static uint16_t effect_period_ms;
static uint32_t effect_start_ms;
static uint32_t ddp_owned;
static uint32_t ddp_overridden;
static uint16_t ddp_previous[LIGHT_CHANNEL_COUNT];
static uint32_t procedural_owned;
static bool ddp_allow_manual;
static bool emergency;
static bool suspended;
static int64_t laser_armed_until;
static int64_t laser_off_at;
static uint32_t laser_active;
static struct ddp_motor manual_motor[DDP_MOTORS];
static uint16_t motor_settle[DDP_MOTORS];
static int64_t motor_settle_at[DDP_MOTORS];

static esp_err_t apply_duties_locked(uint32_t mask, const uint16_t *duties);

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static esp_err_t send_command_locked(uint8_t command, const uint8_t *payload,
        uint16_t payload_length, uint8_t *response, size_t capacity,
        uint16_t *response_length, uint32_t timeout_ms)
{
    uint8_t command_status = 0;
    uint16_t length = 0;
    esp_err_t err = peripheral_link_command(command, payload, payload_length,
            &command_status, response, capacity, &length, timeout_ms);
    if (err != ESP_OK) {
        status.failures++;
        return err;
    }
    status.frames++;
    if (response_length != NULL)
        *response_length = length;
    if (command_status == PROTOCOL_STATUS_OK)
        return ESP_OK;
    if (command_status == PROTOCOL_STATUS_LOCKED ||
        command_status == PROTOCOL_STATUS_UNAVAILABLE)
        return ESP_ERR_NOT_SUPPORTED;
    return ESP_ERR_INVALID_ARG;
}

static void clear_outputs_locked(void)
{
    memset(status.duty, 0, sizeof(status.duty));
    status.active_mask = 0;
}

static void procedural_release_locked(bool turn_off)
{
    if (!procedural_owned || !turn_off || !status.online)
        return;
    uint16_t zero[LIGHT_CHANNEL_COUNT] = {0};
    (void)apply_duties_locked(procedural_owned, zero);
    procedural_owned = 0;
}

static void clear_effect_locked(void)
{
    effect_active = false;
    effect_type = LIGHT_EFFECT_OFF;
    effect_mask = 0;
    effect_level = 0;
    effect_period_ms = 0;
}

static void mark_offline_locked(void)
{
    status.online = false;
    laser_active = 0;
    laser_armed_until = 0;
    memset(motor_settle_at, 0, sizeof(motor_settle_at));
    status.channel_count = 0;
    status.available_mask = 0;
    status.active_mask = 0;
    memset(status.duty, 0, sizeof(status.duty));
    clear_effect_locked();
}

static esp_err_t state_poll_locked(uint8_t channel_count)
{
    uint8_t response[PROTOCOL_STATE_MAX_SIZE];
    uint16_t length = 0;
    esp_err_t err = send_command_locked(PROTOCOL_COMMAND_GET_STATE, NULL, 0,
            response, sizeof(response), &length, CONTROLLER_CMD_TIMEOUT_MS);
    const size_t mask_offset = 2u * channel_count;
    if (err != ESP_OK || length != mask_offset + 4)
        return ESP_FAIL;
    uint32_t available = (uint32_t)protocol_read_u16(response + mask_offset) |
                         ((uint32_t)protocol_read_u16(response + mask_offset + 2) << 16);
    if ((available & ~((1u << channel_count) - 1u)) != 0)
        return ESP_FAIL;
    clear_outputs_locked();
    for (uint8_t i = 0; i < channel_count; ++i)
        status.duty[i] = protocol_read_u16(response + i * 2);
    status.available_mask = available;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        if (status.duty[i] != 0)
            status.active_mask |= 1u << i;
    return ESP_OK;
}

static esp_err_t heartbeat_locked(void)
{
    uint8_t response[4];
    uint16_t length = 0;
    esp_err_t err = send_command_locked(PROTOCOL_COMMAND_PING, NULL, 0,
            response, sizeof(response), &length, CONTROLLER_CMD_TIMEOUT_MS);
    if (err != ESP_OK || length != 4)
        return ESP_FAIL;
    status.heartbeat_ms = (uint32_t)response[0] |
                          ((uint32_t)response[1] << 8) |
                          ((uint32_t)response[2] << 16) |
                          ((uint32_t)response[3] << 24);
    return ESP_OK;
}

static void audio_poll_locked(void)
{
    if (!audio_engine_factory_gate_enabled())
        return;
    /* v0.5 introduced factory PA11 telemetry.  Older installed target
     * firmware remains fully usable; it simply cannot provide microphone
     * diagnostics until it is updated. */
    if (status.firmware_major != 0 || status.firmware_minor < 5) {
        audio_engine_digital_unavailable();
        return;
    }
    uint8_t response[8];
    uint16_t length = 0;
    if (send_command_locked(PROTOCOL_COMMAND_GET_AUDIO, NULL, 0, response,
                            sizeof(response), &length,
                            CONTROLLER_CMD_TIMEOUT_MS) != ESP_OK || length != sizeof(response)) {
        audio_engine_digital_unavailable();
        return;
    }
    audio_engine_digital_submit(protocol_read_u16(response + 2),
                                protocol_read_u16(response + 4),
                                protocol_read_u16(response + 6),
                                response[0] != 0);
}

static esp_err_t enumerate_locked(void)
{
    uint8_t response[PROTOCOL_STATE_MAX_SIZE];
    uint16_t length = 0;
    esp_err_t err = send_command_locked(PROTOCOL_COMMAND_GET_INFO, NULL, 0,
            response, sizeof(response), &length, CONTROLLER_CMD_TIMEOUT_MS);
    if (err != ESP_OK || length != 12)
        return ESP_FAIL;
    uint8_t channel_count = response[3];
    if (response[0] != PROTOCOL_VERSION ||
        (channel_count != PROTOCOL_LEGACY_CHANNEL_COUNT &&
         channel_count != LIGHT_CHANNEL_COUNT))
        return ESP_FAIL;
    uint8_t firmware_major = response[1];
    uint8_t firmware_minor = response[2];
    uint32_t available = (uint32_t)protocol_read_u16(response + 4) |
                         ((uint32_t)protocol_read_u16(response + 6) << 16);
    if ((available & ~((1u << channel_count) - 1u)) != 0)
        return ESP_FAIL;
    uint32_t info_uptime = (uint32_t)protocol_read_u16(response + 8) |
                           ((uint32_t)protocol_read_u16(response + 10) << 16);

    err = send_command_locked(PROTOCOL_COMMAND_GET_CAPS, NULL, 0,
            response, sizeof(response), &length, CONTROLLER_CMD_TIMEOUT_MS);
    if (err != ESP_OK || length != 4u + channel_count)
        return ESP_FAIL;
    uint32_t cap_mask = (uint32_t)protocol_read_u16(response) |
                        ((uint32_t)protocol_read_u16(response + 2) << 16);
    if (cap_mask != available)
        return ESP_FAIL;

    err = send_command_locked(PROTOCOL_COMMAND_ALL_OFF, NULL, 0,
            NULL, 0, &length, CONTROLLER_CMD_TIMEOUT_MS);
    if (err != ESP_OK || length != 0)
        return ESP_FAIL;
    if (state_poll_locked(channel_count) != ESP_OK || status.available_mask != available)
        return ESP_FAIL;
    if ((status.active_mask & status.available_mask) != 0)
        return ESP_FAIL;

    status.online = true;
    status.firmware_major = firmware_major;
    status.firmware_minor = firmware_minor;
    status.channel_count = channel_count;
    status.available_mask = available;
    status.heartbeat_ms = info_uptime;
    return ESP_OK;
}

static int popcount32(uint32_t value)
{
    int count = 0;
    while (value != 0) {
        value &= value - 1;
        ++count;
    }
    return count;
}

static esp_err_t apply_duties_locked(uint32_t mask, const uint16_t *duties)
{
    uint8_t payload[4 + LIGHT_CHANNEL_COUNT * 2];
    protocol_write_u16(payload, (uint16_t)mask);
    protocol_write_u16(payload + 2, (uint16_t)(mask >> 16));
    size_t position = 4;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i) {
        if (!(mask & (1u << i)))
            continue;
        protocol_write_u16(payload + position, duties[i]);
        position += 2;
    }
    esp_err_t err = send_command_locked(PROTOCOL_COMMAND_SET_CHANNELS,
            payload, (uint16_t)position, NULL, 0, NULL,
            CONTROLLER_CMD_TIMEOUT_MS);
    if (err != ESP_OK)
        return err;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i) {
        if (!(mask & (1u << i)))
            continue;
        status.duty[i] = duties[i];
    }
    status.active_mask = 0;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        if (status.duty[i] != 0)
            status.active_mask |= 1u << i;
    return ESP_OK;
}

static uint32_t triangle(uint32_t elapsed, uint32_t period)
{
    if (period == 0)
        return 0;
    uint32_t phase = elapsed % period;
    uint32_t half = period / 2;
    if (half == 0)
        return 1000;
    if (phase < half)
        return (phase * 1000u) / half;
    return ((period - phase) * 1000u) / half;
}

static esp_err_t apply_effect_frame_locked(uint32_t current_ms, bool force)
{
    if (!effect_active)
        return ESP_OK;
    uint32_t selected = effect_mask & status.available_mask & ~ddp_owned;
    if (selected == 0)
        return ESP_OK;
    uint16_t desired[LIGHT_CHANNEL_COUNT];
    memcpy(desired, status.duty, sizeof(desired));
    uint32_t elapsed = current_ms - effect_start_ms;
    uint32_t changed = 0;

    if (effect_type == LIGHT_EFFECT_SOLID) {
        for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
            if (selected & (1u << i))
                desired[i] = effect_level;
    } else if (effect_type == LIGHT_EFFECT_BREATHE) {
        uint32_t level = triangle(elapsed, effect_period_ms);
        uint16_t value = (uint16_t)(((uint32_t)effect_level * level) / 1000u);
        for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
            if (selected & (1u << i))
                desired[i] = value;
    } else if (effect_type == LIGHT_EFFECT_STROBE) {
        uint32_t phase = elapsed % effect_period_ms;
        uint16_t value = phase < effect_period_ms / 2 ? effect_level : 0;
        for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
            if (selected & (1u << i))
                desired[i] = value;
    } else if (effect_type == LIGHT_EFFECT_CHASE) {
        uint8_t count = (uint8_t)popcount32(selected);
        uint8_t position = 0;
        for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i) {
            if (!(selected & (1u << i)))
                continue;
            uint32_t offset = effect_period_ms * position / count;
            uint32_t level = triangle((elapsed + offset) % effect_period_ms,
                                      effect_period_ms);
            desired[i] = (uint16_t)(((uint32_t)effect_level * level) / 1000u);
            ++position;
        }
    } else if (effect_type == LIGHT_EFFECT_ALTERNATE) {
        bool even_on = ((elapsed / (effect_period_ms / 2)) & 1u) == 0;
        for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i) {
            if (!(selected & (1u << i)))
                continue;
            bool even = (popcount32(selected & ((1u << i) - 1u)) & 1) == 0;
            desired[i] = (even == even_on) ? effect_level : 0;
        }
    }

    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        if ((selected & (1u << i)) &&
            (force || desired[i] != status.duty[i]))
            changed |= 1u << i;
    if (changed == 0)
        return ESP_OK;
    esp_err_t err = apply_duties_locked(changed, desired);
    if (err != ESP_OK)
        mark_offline_locked();
    return err;
}

static void controller_task(void *argument)
{
    (void)argument;
    int64_t last_heartbeat = 0;
    int64_t last_state_poll = 0;
    int64_t last_audio_poll = 0;
    int64_t last_reconnect = 0;
    TickType_t last_wake = xTaskGetTickCount();

    while (!stop_requested) {
        xSemaphoreTake(controller_lock, portMAX_DELAY);
        int64_t now = esp_timer_get_time();
        if (suspended) {
            xSemaphoreGive(controller_lock);
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CONTROLLER_LOOP_MS));
            continue;
        }
        if (status.online) {
            uint32_t settle = 0;
            uint16_t duties[LIGHT_CHANNEL_COUNT] = {0};
            for (unsigned i = 0; i < DDP_MOTORS; i++) {
                if (motor_settle_at[i] && now >= motor_settle_at[i]) {
                    motor_settle_at[i] = 0;
                    settle |= 1u << i;
                    duties[i] = motor_settle[i];
                }
            }
            if (settle && apply_duties_locked(settle, duties) != ESP_OK)
                mark_offline_locked();
        }
        if (status.online && laser_active && now >= laser_off_at) {
            const uint16_t zero[LIGHT_CHANNEL_COUNT] = {0};
            if (apply_duties_locked(laser_active, zero) != ESP_OK)
                mark_offline_locked();
            laser_active = 0;
        }
        if (!status.online) {
            if (now - last_reconnect >= RECONNECT_INTERVAL_US) {
                last_reconnect = now;
                if (enumerate_locked() == ESP_OK) {
                    last_heartbeat = now;
                    last_state_poll = now;
                    last_audio_poll = now;
                    ESP_LOGI(TAG, "target online, available mask 0x%05x",
                             (unsigned)status.available_mask);
                }
            }
        } else {
            if (effect_active &&
                apply_effect_frame_locked(now_ms(), false) != ESP_OK) {
                last_heartbeat = now;
            }
            if (now - last_heartbeat >= HEARTBEAT_INTERVAL_US) {
                last_heartbeat = now;
                if (heartbeat_locked() != ESP_OK) {
                    ESP_LOGW(TAG, "target heartbeat lost");
                    mark_offline_locked();
                    last_reconnect = now;
                }
            }
            if (status.online && now - last_state_poll >= STATE_POLL_INTERVAL_US) {
                last_state_poll = now;
                if (state_poll_locked(status.channel_count) != ESP_OK) {
                    ESP_LOGW(TAG, "target state read failed");
                    mark_offline_locked();
                }
            }
            if (status.online && now - last_audio_poll >= AUDIO_POLL_INTERVAL_US) {
                last_audio_poll = now;
                audio_poll_locked();
            }
        }
        xSemaphoreGive(controller_lock);
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CONTROLLER_LOOP_MS));
    }

    xSemaphoreGive(task_done);
    vTaskDelete(NULL);
}

void controller_init(void)
{
    controller_lock = xSemaphoreCreateMutex();
    memset(&status, 0, sizeof(status));
    clear_effect_locked();
}

esp_err_t controller_start(void)
{
    if (controller_lock == NULL)
        return ESP_ERR_INVALID_STATE;
    if (task_running)
        return ESP_OK;

    xSemaphoreTake(controller_lock, portMAX_DELAY);
    memset(&status, 0, sizeof(status));
    clear_effect_locked();
    xSemaphoreGive(controller_lock);

    esp_err_t err = peripheral_link_start();
    if (err != ESP_OK)
        return err;
    task_done = xSemaphoreCreateBinary();
    if (task_done == NULL) {
        peripheral_link_stop();
        return ESP_ERR_NO_MEM;
    }
    stop_requested = false;
    if (xTaskCreate(controller_task, "light_controller",
                    CONTROLLER_STACK_SIZE, NULL, CONTROLLER_PRIORITY,
                    &controller_task_handle) != pdPASS) {
        vSemaphoreDelete(task_done);
        task_done = NULL;
        peripheral_link_stop();
        return ESP_ERR_NO_MEM;
    }
    task_running = true;
    return ESP_OK;
}

void controller_stop(void)
{
    if (!task_running)
        return;
    stop_requested = true;
    if (xSemaphoreTake(task_done, pdMS_TO_TICKS(2000)) != pdTRUE)
        ESP_LOGE(TAG, "controller task did not stop");
    controller_task_handle = NULL;
    task_running = false;
    vSemaphoreDelete(task_done);
    task_done = NULL;
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    mark_offline_locked();
    xSemaphoreGive(controller_lock);
    peripheral_link_stop();
}

void controller_get_status(struct controller_status *out)
{
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    *out = status;
    out->effect_active = effect_active;
    out->effect_type = effect_type;
    out->effect_mask = effect_mask;
    out->effect_level = effect_level;
    out->effect_period_ms = effect_period_ms;
    xSemaphoreGive(controller_lock);
}

esp_err_t controller_all_off(void)
{
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    ddp_owned = ddp_overridden = 0;
    procedural_owned = 0;
    laser_active = 0;
    laser_armed_until = 0;
    memset(motor_settle_at, 0, sizeof(motor_settle_at));
    clear_effect_locked();
    if (!status.online) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = send_command_locked(PROTOCOL_COMMAND_ALL_OFF, NULL, 0,
            NULL, 0, NULL, CONTROLLER_CMD_TIMEOUT_MS);
    if (err == ESP_OK)
        err = state_poll_locked(status.channel_count);
    if (err != ESP_OK) {
        mark_offline_locked();
    } else if ((status.active_mask & status.available_mask) != 0) {
        clear_outputs_locked();
        err = ESP_ERR_INVALID_RESPONSE;
    }
    xSemaphoreGive(controller_lock);
    return err;
}

static void cancel_motor_settle_locked(uint32_t mask)
{
    for (unsigned i = 0; i < DDP_MOTORS; i++)
        if (mask & (1u << i))
            motor_settle_at[i] = 0;
}

static uint32_t manual_mask_locked(uint32_t mask)
{
    if (emergency || suspended)
        return 0;
    mask &= status.available_mask;
    for (unsigned i = 0; i < DDP_MOTORS; i++)
        if (manual_motor[i].mode == MOTOR_OFF && manual_motor[i].output == i)
            mask &= ~(1u << i);
    if (ddp_allow_manual) {
        ddp_overridden |= mask & ddp_owned;
        ddp_owned &= ~mask;
    }
    return mask & ~ddp_owned;
}

esp_err_t controller_set_channel(uint8_t channel, uint16_t duty)
{
    if (channel >= LIGHT_CHANNEL_COUNT || duty > 1000)
        return ESP_ERR_INVALID_ARG;
    effects_manual_takeover();
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    if (!status.online) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (!manual_mask_locked(1u << channel)) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (channel < DDP_MOTORS) {
        const struct ddp_motor *m = &manual_motor[channel];
        if (duty == 0) {
            motor_settle_at[channel] = 0;
        } else {
            duty = duty < m->minimum ? m->minimum : duty;
            duty = duty > m->maximum ? m->maximum : duty;
            if (motor_settle_at[channel]) {
                motor_settle[channel] = duty;
                xSemaphoreGive(controller_lock);
                return ESP_OK;
            }
            if (!status.duty[channel] && m->boost_ms && duty && m->boost > duty) {
                motor_settle[channel] = duty;
                motor_settle_at[channel] = esp_timer_get_time() + 1000 * (int64_t)m->boost_ms;
                duty = m->boost > m->maximum ? m->maximum : m->boost;
            }
        }
    }
    uint8_t payload[3] = { channel, (uint8_t)duty, (uint8_t)(duty >> 8) };
    clear_effect_locked();
    esp_err_t err = send_command_locked(PROTOCOL_COMMAND_SET_CHANNEL,
            payload, sizeof(payload), NULL, 0, NULL,
            CONTROLLER_CMD_TIMEOUT_MS);
    if (err != ESP_OK && channel < DDP_MOTORS)
        motor_settle_at[channel] = 0;
    if (err == ESP_OK) {
        status.duty[channel] = duty;
        if (duty != 0)
            status.active_mask |= 1u << channel;
        else
            status.active_mask &= ~(1u << channel);
    } else if (err != ESP_ERR_INVALID_ARG && err != ESP_ERR_NOT_SUPPORTED) {
        mark_offline_locked();
    }
    xSemaphoreGive(controller_lock);
    return err;
}

esp_err_t controller_apply_duties(const uint16_t *duty)
{
    if (duty == NULL)
        return ESP_ERR_INVALID_ARG;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        if (duty[i] > 1000)
            return ESP_ERR_INVALID_ARG;

    effects_manual_takeover();
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    if (!status.online) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t mask = manual_mask_locked(status.available_mask);
    if (!mask) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint16_t safe_duty[LIGHT_CHANNEL_COUNT];
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        safe_duty[i] = (mask & (1u << i)) ? duty[i] : 0;
    clear_effect_locked();
    cancel_motor_settle_locked(mask);
    esp_err_t err = apply_duties_locked(mask, safe_duty);
    if (err != ESP_OK && err != ESP_ERR_INVALID_ARG &&
        err != ESP_ERR_NOT_SUPPORTED)
        mark_offline_locked();
    xSemaphoreGive(controller_lock);
    return err;
}

esp_err_t controller_set_group(uint8_t group_index, uint16_t duty)
{
    if (group_index >= LIGHT_GROUP_COUNT || duty > 1000)
        return ESP_ERR_INVALID_ARG;
    struct light_config config;
    light_config_snapshot(&config);
    uint32_t mask = config.groups[group_index].mask;
    if (mask == 0)
        return ESP_ERR_INVALID_ARG;

    effects_manual_takeover();
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    if (!status.online) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }
    mask = manual_mask_locked(mask);
    if (mask == 0) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint16_t duties[LIGHT_CHANNEL_COUNT];
    memset(duties, 0, sizeof(duties));
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        if (mask & (1u << i))
            duties[i] = duty;
    clear_effect_locked();
    cancel_motor_settle_locked(mask);
    esp_err_t err = apply_duties_locked(mask, duties);
    if (err != ESP_OK && err != ESP_ERR_INVALID_ARG &&
        err != ESP_ERR_NOT_SUPPORTED)
        mark_offline_locked();
    xSemaphoreGive(controller_lock);
    return err;
}

esp_err_t controller_set_effect(uint8_t type, uint32_t mask,
        uint16_t level, uint16_t period_ms)
{
    if (type > LIGHT_EFFECT_ALTERNATE || level > 1000 ||
        period_ms < 100 || period_ms > 60000)
        return ESP_ERR_INVALID_ARG;
    if (type != LIGHT_EFFECT_OFF &&
        (mask == 0 || (mask & ~((1u << LIGHT_CHANNEL_COUNT) - 1u)) != 0))
        return ESP_ERR_INVALID_ARG;

    controller_procedural_release(true);
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    if (type == LIGHT_EFFECT_OFF) {
        clear_effect_locked();
        xSemaphoreGive(controller_lock);
        return ESP_OK;
    }
    if (!status.online) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if ((mask & ~status.available_mask) != 0) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!manual_mask_locked(mask)) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_NOT_SUPPORTED;
    }
    effect_active = true;
    effect_type = type;
    effect_mask = mask;
    effect_level = level;
    effect_period_ms = period_ms;
    effect_start_ms = now_ms();
    esp_err_t err = apply_effect_frame_locked(effect_start_ms, true);
    xSemaphoreGive(controller_lock);
    return err;
}

bool controller_return_swd(void)
{
    if (controller_lock == NULL || !task_running)
        return false;
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    bool result = false;
    suspended = true;
    laser_armed_until = 0;
    if (status.online) {
        esp_err_t err = send_command_locked(PROTOCOL_COMMAND_RETURN_SWD,
                NULL, 0, NULL, 0, NULL, CONTROLLER_CMD_TIMEOUT_MS);
        result = err == ESP_OK;
    }
    if (result)
        peripheral_link_stop();
    else
        suspended = false;
    laser_active = 0;
    clear_effect_locked();
    clear_outputs_locked();
    status.online = false;
    xSemaphoreGive(controller_lock);
    return result;
}

esp_err_t controller_ddp_apply(uint32_t mask, const uint16_t *duties,
        bool manual_override, uint8_t fallback, bool *sent)
{
    *sent = false;
    if (xSemaphoreTake(controller_lock, 0) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    if (emergency || suspended || !status.online) {
        ddp_owned = ddp_overridden = 0;
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }

    ddp_allow_manual = manual_override;
    if (mask == 0 || !manual_override)
        ddp_overridden = 0;
    /* Emitter mappings use the normal DDP renderer, but retain fail-off on
     * release/timeout below regardless of the selected lighting fallback. */
    mask &= status.available_mask & (DDP_RENDER_MASK | DDP_MOTOR_MASK) & ~ddp_overridden;
    cancel_motor_settle_locked(mask);
    uint32_t removed = ddp_owned & ~mask;
    uint32_t affected = mask | removed;
    uint32_t changed = 0;
    uint16_t desired[LIGHT_CHANNEL_COUNT] = {0};
    for (unsigned i = 0; i < LIGHT_CHANNEL_COUNT; i++) {
        uint32_t bit = 1u << i;
        if (!(affected & bit))
            continue;
        if (mask & bit) {
            if (!(ddp_owned & bit))
                ddp_previous[i] = status.duty[i];
            desired[i] = duties[i] <= 1000 ? duties[i] : 0;
        } else if (!(bit & (DDP_MOTOR_MASK | DDP_LASER_MASK))) {
            if (fallback == DDP_HOLD)
                desired[i] = status.duty[i];
            else if (fallback == DDP_RESTORE)
                desired[i] = ddp_previous[i];
        }
        if (status.duty[i] != desired[i])
            changed |= bit;
    }

    esp_err_t err = ESP_OK;
    if (changed) {
        err = apply_duties_locked(changed, desired);
        *sent = err == ESP_OK;
    }
    if (err == ESP_OK)
        ddp_owned = mask;
    else
        mark_offline_locked();
    xSemaphoreGive(controller_lock);
    return err;
}

esp_err_t controller_procedural_apply(uint32_t mask, const uint16_t *duties)
{
    if (duties == NULL)
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(controller_lock, 0) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    if (emergency || suspended || !status.online) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }
    /* Effects never claim the fan or laser emitters; only established fixture
     * and motor roles flow through the existing controller interface. */
    mask &= status.available_mask & (DDP_LIGHT_MASK | DDP_MOTOR_MASK);
    uint32_t removed = procedural_owned & ~mask;
    uint32_t affected = mask | removed;
    uint16_t desired[LIGHT_CHANNEL_COUNT] = {0};
    uint32_t changed = 0;
    for (unsigned i = 0; i < LIGHT_CHANNEL_COUNT; ++i) {
        uint32_t bit = 1u << i;
        if (!(affected & bit)) continue;
        desired[i] = (mask & bit && duties[i] <= 1000) ? duties[i] : 0;
        if (desired[i] != status.duty[i]) changed |= bit;
    }
    esp_err_t err = changed ? apply_duties_locked(changed, desired) : ESP_OK;
    if (err == ESP_OK) procedural_owned = mask;
    else mark_offline_locked();
    xSemaphoreGive(controller_lock);
    return err;
}

void controller_procedural_release(bool turn_off)
{
    if (controller_lock == NULL) return;
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    procedural_release_locked(turn_off);
    if (!turn_off) procedural_owned = 0;
    xSemaphoreGive(controller_lock);
}

void controller_ownership(uint32_t *mask, uint32_t *override, bool *latched)
{
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    *mask = ddp_owned;
    *override = ddp_overridden;
    *latched = emergency;
    xSemaphoreGive(controller_lock);
}

esp_err_t controller_emergency(bool latched)
{
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    emergency = latched;
    laser_armed_until = 0;
    if (latched) {
        ddp_owned = ddp_overridden = procedural_owned = laser_active = 0;
        memset(motor_settle_at, 0, sizeof(motor_settle_at));
        clear_effect_locked();
    }
    esp_err_t err = ESP_OK;
    if (latched && status.online && !suspended) {
        err = send_command_locked(PROTOCOL_COMMAND_ALL_OFF, NULL, 0,
                NULL, 0, NULL, CONTROLLER_CMD_TIMEOUT_MS);
        if (err == ESP_OK)
            err = state_poll_locked(status.channel_count);
        if (err != ESP_OK)
            mark_offline_locked();
    }
    xSemaphoreGive(controller_lock);
    return err;
}

esp_err_t controller_laser_arm(void)
{
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    bool allowed = status.online && !emergency && !suspended && !laser_active;
    if (allowed)
        laser_armed_until = esp_timer_get_time() + 5000000;
    xSemaphoreGive(controller_lock);
    return allowed ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t controller_laser_pulse(uint8_t channel, uint16_t duty, uint16_t ms)
{
    if (channel >= LIGHT_CHANNEL_COUNT || !(DDP_LASER_MASK & (1u << channel)) ||
        duty == 0 || duty > 1000 || ms == 0 || ms > 1000)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    int64_t now = esp_timer_get_time();
    uint32_t bit = 1u << channel;
    if (emergency || suspended || !status.online || laser_active ||
        now >= laser_armed_until || !(status.available_mask & bit)) {
        xSemaphoreGive(controller_lock);
        return ESP_ERR_INVALID_STATE;
    }
    laser_armed_until = 0;
    uint16_t duties[LIGHT_CHANNEL_COUNT] = {0};
    duties[channel] = duty;
    esp_err_t err = apply_duties_locked(bit, duties);
    if (err == ESP_OK) {
        laser_active = bit;
        laser_off_at = now + 1000 * (int64_t)ms;
    } else {
        mark_offline_locked();
    }
    xSemaphoreGive(controller_lock);
    return err;
}

void controller_motor_config(const struct ddp_config *config)
{
    xSemaphoreTake(controller_lock, portMAX_DELAY);
    for (unsigned i = 0; i < DDP_MOTORS; i++) {
        manual_motor[i] = (struct ddp_motor){
            .output = i, .mode = MOTOR_MANUAL, .minimum = 400, .maximum = 1000,
            .boost = 750, .boost_ms = 300,
        };
    }
    for (unsigned i = 0; i < DDP_MOTORS; i++)
        if (config->motors[i].output < DDP_MOTORS)
            manual_motor[config->motors[i].output] = config->motors[i];
    xSemaphoreGive(controller_lock);
}
