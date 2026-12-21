#include "mqtt_bridge.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "controller.h"
#include "ddp_service.h"
#include "effects_engine.h"
#include "audio_engine.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "light_config.h"
#include "mqtt_client.h"

#define MQTT_TOPIC_MAX 96
#define MQTT_PAYLOAD_MAX 256
#define MQTT_QUEUE_DEPTH 8
#define MQTT_TASK_STACK 6144
#define MQTT_POLL_MS 200
#define MQTT_CONFIG_POLL_US 1000000
#define MQTT_STATE_REFRESH_US 10000000

static const char *TAG = "mqtt_bridge";

struct mqtt_command {
    char topic[MQTT_TOPIC_MAX];
    char data[MQTT_PAYLOAD_MAX];
};

static TaskHandle_t bridge_task_handle;
static QueueHandle_t command_queue;
static esp_mqtt_client_handle_t client;
static struct light_mqtt_config active_config;
static bool active_config_valid;
static bool client_connected;
static char availability_topic[MQTT_TOPIC_MAX];
static char last_state[MQTT_PAYLOAD_MAX * 4];
static int64_t last_state_publish_us;

static bool config_equal(const struct light_mqtt_config *left,
        const struct light_mqtt_config *right)
{
    return left->enabled == right->enabled &&
           left->port == right->port &&
           strcmp(left->host, right->host) == 0 &&
           strcmp(left->username, right->username) == 0 &&
           strcmp(left->password, right->password) == 0 &&
           strcmp(left->prefix, right->prefix) == 0;
}

static void publish_availability(esp_mqtt_client_handle_t mqtt, bool online)
{
    if (mqtt == NULL || availability_topic[0] == '\0')
        return;
    const char *message = online ? "online" : "offline";
    esp_mqtt_client_publish(mqtt, availability_topic, message,
                            (int)strlen(message), 1, 1);
}

static void subscribe_commands(esp_mqtt_client_handle_t mqtt)
{
    const char *suffixes[] = {
        "/channel/+/set", "/group/+/set", "/all_off",
        "/effect/set", "/preset/set", "/effects/set", "/effects/random", "/audio/set",
    };
    char topic[MQTT_TOPIC_MAX];
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        int length = snprintf(topic, sizeof(topic), "%s%s",
                              active_config.prefix, suffixes[i]);
        if (length <= 0 || (size_t)length >= sizeof(topic))
            continue;
        int message_id = esp_mqtt_client_subscribe(mqtt, topic, 1);
        if (message_id < 0)
            ESP_LOGW(TAG, "subscribe failed for %s", topic);
    }
}

static void mqtt_event_handler(void *argument, esp_event_base_t base,
        int32_t event_id, void *event_data)
{
    (void)argument;
    (void)base;
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t mqtt = event->client;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        client_connected = true;
        ESP_LOGI(TAG, "connected to broker");
        publish_availability(mqtt, true);
        subscribe_commands(mqtt);
        break;
    case MQTT_EVENT_DISCONNECTED:
        client_connected = false;
        ESP_LOGW(TAG, "disconnected from broker");
        break;
    case MQTT_EVENT_DATA:
        if (event->retain || event->topic == NULL || event->data == NULL)
            break;
        if (event->current_data_offset != 0 ||
            event->data_len != event->total_data_len)
            break;
        if (event->topic_len <= 0 || event->topic_len >= MQTT_TOPIC_MAX ||
            event->data_len < 0 || event->data_len >= MQTT_PAYLOAD_MAX)
            break;
        struct mqtt_command command;
        memset(&command, 0, sizeof(command));
        memcpy(command.topic, event->topic, (size_t)event->topic_len);
        memcpy(command.data, event->data, (size_t)event->data_len);
        if (xQueueSend(command_queue, &command, 0) != pdTRUE)
            ESP_LOGW(TAG, "command queue full, dropping message");
        break;
    case MQTT_EVENT_ERROR:
        if (event->error_handle != NULL) {
            ESP_LOGW(TAG, "transport error: type=%d esp_tls=0x%x errno=%d",
                     event->error_handle->error_type,
                     event->error_handle->esp_tls_last_esp_err,
                     event->error_handle->esp_transport_sock_errno);
        }
        break;
    default:
        break;
    }
}

static esp_err_t start_client(void)
{
    memset(availability_topic, 0, sizeof(availability_topic));
    snprintf(availability_topic, sizeof(availability_topic), "%s/availability",
             active_config.prefix);

    esp_mqtt_client_config_t config = {0};
    config.broker.address.hostname = active_config.host;
    config.broker.address.port = active_config.port;
    config.broker.address.transport = MQTT_TRANSPORT_OVER_TCP;
    config.credentials.username = active_config.username[0] != '\0' ?
        active_config.username : NULL;
    config.credentials.authentication.password =
        active_config.password[0] != '\0' ? active_config.password : NULL;
    config.session.keepalive = 30;
    config.session.last_will.topic = availability_topic;
    config.session.last_will.msg = "offline";
    config.session.last_will.msg_len = 7;
    config.session.last_will.qos = 1;
    config.session.last_will.retain = 1;
    config.network.reconnect_timeout_ms = 5000;
    config.network.timeout_ms = 10000;
    config.task.stack_size = 6144;
    config.task.priority = 5;
    config.buffer.size = 1024;
    config.buffer.out_size = 1024;

    client = esp_mqtt_client_init(&config);
    if (client == NULL)
        return ESP_ERR_NO_MEM;
    esp_err_t err = esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID,
                                                   mqtt_event_handler, NULL);
    if (err == ESP_OK)
        err = esp_mqtt_client_start(client);
    if (err != ESP_OK) {
        esp_mqtt_client_destroy(client);
        client = NULL;
        return err;
    }
    return ESP_OK;
}

static void stop_client(void)
{
    if (client == NULL)
        return;
    if (client_connected)
        publish_availability(client, false);
    esp_mqtt_client_stop(client);
    esp_mqtt_client_destroy(client);
    client = NULL;
    client_connected = false;
}

static void sync_config(void)
{
    struct light_config snapshot;
    light_config_snapshot(&snapshot);
    const struct light_mqtt_config *requested = &snapshot.mqtt;
    if (active_config_valid && config_equal(&active_config, requested))
        return;

    stop_client();
    active_config = *requested;
    active_config_valid = true;
    memset(last_state, 0, sizeof(last_state));
    last_state_publish_us = 0;

    if (!active_config.enabled || active_config.host[0] == '\0') {
        ESP_LOGI(TAG, "MQTT disabled");
        return;
    }
    esp_err_t err = start_client();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "failed to start MQTT client: %s", esp_err_to_name(err));
        stop_client();
    } else {
        ESP_LOGI(TAG, "connecting to %s:%u as prefix '%s'",
                 active_config.host, active_config.port,
                 active_config.prefix);
    }
}

static void build_state_json(char *output, size_t capacity)
{
    struct controller_status status;
    struct effects_status effects;
    struct audio_status audio;
    controller_get_status(&status);
    effects_status_get(&effects);
    audio_status_get(&audio);
    size_t used = (size_t)snprintf(output, capacity,
        "{\"online\":%s,\"channel_count\":%u,\"available_mask\":%lu,\"active_mask\":%lu,"
        "\"duty\":[",
        status.online ? "true" : "false",
        (unsigned)status.channel_count,
        (unsigned long)status.available_mask,
        (unsigned long)status.active_mask);
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT && used < capacity; ++i)
        used += (size_t)snprintf(output + used, capacity - used, "%s%u",
                                 i == 0 ? "" : ",", status.duty[i]);
    if (used < capacity)
        used += (size_t)snprintf(output + used, capacity - used,
            "],\"effect\":{\"active\":%s,\"type\":%u,\"mask\":%lu,"
            "\"level\":%u,\"period_ms\":%u},\"effects\":{\"running\":%s,\"mode\":%u,\"effect\":%u,\"brightness\":%u,\"speed\":%u,\"fixture_mask\":%u},\"audio\":{\"enabled\":%s,\"available\":%s,\"level\":%u,\"bass\":%u,\"mid\":%u,\"treble\":%u,\"beat\":%s},\"firmware\":\"%u.%u\"}",
            status.effect_active ? "true" : "false",
            (unsigned)status.effect_type,
            (unsigned long)status.effect_mask,
            (unsigned)status.effect_level,
            (unsigned)status.effect_period_ms,
            effects.running ? "true" : "false", effects.settings.mode,
            effects.settings.effect, effects.settings.brightness, effects.settings.speed,
            effects.settings.fixture_mask, audio.enabled ? "true" : "false",
            audio.available ? "true" : "false", audio.level, audio.bass,
            audio.mid, audio.treble, audio.beat ? "true" : "false",
            (unsigned)status.firmware_major,
            (unsigned)status.firmware_minor);
}

static void publish_state_if_needed(bool force)
{
    if (client == NULL || !client_connected || !active_config.enabled)
        return;
    char state[MQTT_PAYLOAD_MAX * 4];
    build_state_json(state, sizeof(state));
    int64_t now = esp_timer_get_time();
    if (!force && now - last_state_publish_us < MQTT_STATE_REFRESH_US &&
        strcmp(state, last_state) == 0)
        return;
    char topic[MQTT_TOPIC_MAX];
    int length = snprintf(topic, sizeof(topic), "%s/state",
                          active_config.prefix);
    if (length <= 0 || (size_t)length >= sizeof(topic))
        return;
    int message_id = esp_mqtt_client_publish(client, topic, state,
                                             (int)strlen(state), 1, 1);
    if (message_id >= 0) {
        snprintf(last_state, sizeof(last_state), "%s", state);
        last_state_publish_us = now;
    }
}

static bool parse_level(const char *text, uint16_t *level)
{
    if (text == NULL || level == NULL)
        return false;
    if (strcasecmp(text, "on") == 0) {
        *level = 1000;
        return true;
    }
    if (strcasecmp(text, "off") == 0) {
        *level = 0;
        return true;
    }
    size_t length = strlen(text);
    bool percent = length > 0 && text[length - 1] == '%';
    if (percent)
        --length;
    if (length == 0 || length >= 16)
        return false;
    char buffer[16];
    memcpy(buffer, text, length);
    buffer[length] = '\0';
    char *end = NULL;
    unsigned long value = strtoul(buffer, &end, 10);
    if (end == buffer || *end != '\0')
        return false;
    if (percent && value > 100)
        return false;
    if (percent)
        value = (value * 1000u + 50u) / 100u;
    if (value > 1000)
        return false;
    *level = (uint16_t)value;
    return true;
}

static bool parse_effect_type(const char *text, uint8_t *type)
{
    if (strcasecmp(text, "off") == 0)
        *type = LIGHT_EFFECT_OFF;
    else if (strcasecmp(text, "solid") == 0)
        *type = LIGHT_EFFECT_SOLID;
    else if (strcasecmp(text, "breathe") == 0)
        *type = LIGHT_EFFECT_BREATHE;
    else if (strcasecmp(text, "strobe") == 0)
        *type = LIGHT_EFFECT_STROBE;
    else if (strcasecmp(text, "chase") == 0)
        *type = LIGHT_EFFECT_CHASE;
    else if (strcasecmp(text, "alternate") == 0)
        *type = LIGHT_EFFECT_ALTERNATE;
    else {
        char *end = NULL;
        unsigned long value = strtoul(text, &end, 10);
        if (end == text || *end != '\0' || value > LIGHT_EFFECT_ALTERNATE)
            return false;
        *type = (uint8_t)value;
    }
    return true;
}

static void handle_effect_command(const char *data)
{
    char buffer[MQTT_PAYLOAD_MAX];
    snprintf(buffer, sizeof(buffer), "%s", data);
    char *save = NULL;
    bool have_type = false;
    uint8_t type = LIGHT_EFFECT_OFF;
    uint32_t mask = 0, level = 1000, period = 1000;
    bool have_mask = false;
    bool valid = true;

    for (char *token = strtok_r(buffer, ", \t", &save);
         token != NULL && valid;
         token = strtok_r(NULL, ", \t", &save)) {
        char *equals = strchr(token, '=');
        if (equals == NULL) {
            valid = false;
            break;
        }
        *equals = '\0';
        const char *key = token;
        const char *value = equals + 1;
        char *end = NULL;
        if (strcasecmp(key, "type") == 0) {
            valid = parse_effect_type(value, &type);
            have_type = valid;
        } else if (strcasecmp(key, "mask") == 0) {
            unsigned long parsed = strtoul(value, &end, 0);
            valid = end != value && *end == '\0' &&
                    parsed <= (1u << LIGHT_CHANNEL_COUNT) - 1u;
            mask = (uint32_t)parsed;
            have_mask = valid;
        } else if (strcasecmp(key, "level") == 0) {
            unsigned long parsed = strtoul(value, &end, 10);
            valid = end != value && *end == '\0' && parsed <= 1000;
            level = (uint32_t)parsed;
        } else if (strcasecmp(key, "period") == 0) {
            unsigned long parsed = strtoul(value, &end, 10);
            valid = end != value && *end == '\0' &&
                    parsed >= 100 && parsed <= 60000;
            period = (uint32_t)parsed;
        } else {
            valid = false;
        }
    }
    if (!valid || !have_type) {
        ESP_LOGW(TAG, "invalid effect command: %s", data);
        return;
    }
    if (type != LIGHT_EFFECT_OFF && !have_mask) {
        struct controller_status status;
        controller_get_status(&status);
        mask = status.available_mask;
    }
    if (type != LIGHT_EFFECT_OFF && mask == 0) {
        ESP_LOGW(TAG, "effect command has no selectable channels");
        return;
    }
    esp_err_t err = controller_set_effect(type, mask, (uint16_t)level,
                                          (uint16_t)period);
    if (err != ESP_OK)
        ESP_LOGW(TAG, "effect command failed: %s", esp_err_to_name(err));
}

static void handle_procedural_command(const char *data)
{
    struct effects_settings s; effects_settings_get(&s);
    char buffer[MQTT_PAYLOAD_MAX]; snprintf(buffer,sizeof(buffer),"%s",data);
    char *save=NULL;
    for(char *token=strtok_r(buffer,", \\t",&save); token; token=strtok_r(NULL,", \\t",&save)) {
        char *eq=strchr(token,'='); if(!eq) { ESP_LOGW(TAG,"invalid effects command"); return; } *eq++='\0';
        char *end=NULL; unsigned long v=strtoul(eq,&end,0);
        if(*end) { ESP_LOGW(TAG,"invalid effects value"); return; }
        if(!strcasecmp(token,"effect") && v<EFFECT_COUNT) s.effect=v;
        else if(!strcasecmp(token,"mode") && v<=EFFECTS_MODE_OFF) s.mode=v;
        else if(!strcasecmp(token,"brightness") && v<=1000) s.brightness=v;
        else if(!strcasecmp(token,"speed") && v<=1000) s.speed=v;
        else if(!strcasecmp(token,"fixture_mask") && v && v<=0xffff) s.fixture_mask=v;
        else if(!strcasecmp(token,"cycle_seconds") && v<=3600) s.cycle_seconds=v;
        else { ESP_LOGW(TAG,"unsupported effects field"); return; }
    }
    s.enabled=s.mode==EFFECTS_MODE_AUTONOMOUS || s.mode==EFFECTS_MODE_AUDIO;
    esp_err_t err=effects_settings_save(&s);
    if(err==ESP_OK && s.enabled) err=effects_activate(s.effect,s.mode);
    if(err!=ESP_OK) ESP_LOGW(TAG,"effects command failed: %s",esp_err_to_name(err));
}

static void handle_command(const struct mqtt_command *command)
{
    if (!active_config_valid)
        return;
    const char *prefix = active_config.prefix;
    size_t prefix_length = strlen(prefix);
    if (strncmp(command->topic, prefix, prefix_length) != 0)
        return;
    const char *relative = command->topic + prefix_length;

    if (strcmp(relative, "/all_off") == 0) {
        esp_err_t err = ddp_all_off();
        if (err != ESP_OK)
            ESP_LOGW(TAG, "all_off failed: %s", esp_err_to_name(err));
        return;
    }

    if (strncmp(relative, "/channel/", 9) == 0) {
        char *end = NULL;
        unsigned long channel = strtoul(relative + 9, &end, 10);
        if (end == relative + 9 || strcmp(end, "/set") != 0 ||
            channel >= LIGHT_CHANNEL_COUNT) {
            ESP_LOGW(TAG, "invalid channel topic: %s", command->topic);
            return;
        }
        uint16_t level;
        if (!parse_level(command->data, &level)) {
            ESP_LOGW(TAG, "invalid channel payload: %s", command->data);
            return;
        }
        esp_err_t err = controller_set_channel((uint8_t)channel, level);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "channel set failed: %s", esp_err_to_name(err));
        return;
    }

    if (strncmp(relative, "/group/", 7) == 0) {
        char *end = NULL;
        unsigned long group = strtoul(relative + 7, &end, 10);
        if (end == relative + 7 || strcmp(end, "/set") != 0 ||
            group >= LIGHT_GROUP_COUNT) {
            ESP_LOGW(TAG, "invalid group topic: %s", command->topic);
            return;
        }
        uint16_t level;
        if (!parse_level(command->data, &level)) {
            ESP_LOGW(TAG, "invalid group payload: %s", command->data);
            return;
        }
        esp_err_t err = controller_set_group((uint8_t)group, level);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "group set failed: %s", esp_err_to_name(err));
        return;
    }

    if (strcmp(relative, "/effect/set") == 0) {
        handle_effect_command(command->data);
        return;
    }

    if (strcmp(relative, "/effects/random") == 0) { (void)effects_random(); return; }
    if (strcmp(relative, "/effects/set") == 0) { handle_procedural_command(command->data); return; }
    if (strcmp(relative, "/audio/set") == 0) {
        /* gpio=-2 selects the factory PA11 digital gate; -1 disables input. */
        unsigned enabled=0,sens=600,attack=700,decay=350; int gpio=-1;
        if (sscanf(command->data,"enabled=%u,gpio=%d,sensitivity=%u,attack=%u,decay=%u",&enabled,&gpio,&sens,&attack,&decay)==5)
            (void)audio_engine_configure(enabled!=0,gpio,sens,attack,decay);
        else ESP_LOGW(TAG,"invalid audio command");
        return;
    }

    if (strcmp(relative, "/preset/set") == 0) {
        char *end = NULL;
        unsigned long index = strtoul(command->data, &end, 10);
        if (end == command->data || *end != '\0' ||
            index >= LIGHT_PRESET_COUNT) {
            ESP_LOGW(TAG, "invalid preset index: %s", command->data);
            return;
        }
        struct light_config config;
        light_config_snapshot(&config);
        if (config.presets[index].name[0] == '\0') {
            ESP_LOGW(TAG, "preset %lu is empty", index);
            return;
        }
        esp_err_t err = controller_apply_duties(
            config.presets[index].duty);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "preset apply failed: %s", esp_err_to_name(err));
        return;
    }
}

static void mqtt_bridge_task(void *argument)
{
    (void)argument;
    int64_t last_config_poll = 0;
    for (;;) {
        struct mqtt_command command;
        if (xQueueReceive(command_queue, &command,
                          pdMS_TO_TICKS(MQTT_POLL_MS)) == pdTRUE) {
            handle_command(&command);
            while (xQueueReceive(command_queue, &command, 0) == pdTRUE)
                handle_command(&command);
        }
        int64_t now = esp_timer_get_time();
        if (now - last_config_poll >= MQTT_CONFIG_POLL_US) {
            last_config_poll = now;
            sync_config();
        }
        publish_state_if_needed(false);
    }
}

void mqtt_bridge_start(void)
{
    if (bridge_task_handle != NULL)
        return;
    command_queue = xQueueCreate(MQTT_QUEUE_DEPTH, sizeof(struct mqtt_command));
    if (command_queue == NULL) {
        ESP_LOGE(TAG, "failed to allocate MQTT command queue");
        return;
    }
    if (xTaskCreate(mqtt_bridge_task, "mqtt_bridge", MQTT_TASK_STACK, NULL, 4,
                    &bridge_task_handle) != pdPASS) {
        ESP_LOGE(TAG, "failed to create MQTT bridge task");
        vQueueDelete(command_queue);
        command_queue = NULL;
    }
}
