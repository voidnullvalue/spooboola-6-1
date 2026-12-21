#ifndef LIGHT_CONFIG_H
#define LIGHT_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "protocol.h"

#define LIGHT_CHANNEL_COUNT PROTOCOL_CHANNEL_COUNT
#define LIGHT_NAME_MAX 32
#define LIGHT_GROUP_COUNT 8
#define LIGHT_GROUP_NAME_MAX 24
#define LIGHT_PRESET_COUNT 8
#define LIGHT_PRESET_NAME_MAX 24
#define LIGHT_MQTT_HOST_MAX 64
#define LIGHT_MQTT_USER_MAX 33
#define LIGHT_MQTT_PASS_MAX 65
#define LIGHT_MQTT_PREFIX_MAX 48

struct light_group_config {
    char name[LIGHT_GROUP_NAME_MAX];
    uint32_t mask;
};

struct light_preset_config {
    char name[LIGHT_PRESET_NAME_MAX];
    uint16_t duty[LIGHT_CHANNEL_COUNT];
};

struct light_mqtt_config {
    bool enabled;
    char host[LIGHT_MQTT_HOST_MAX];
    uint16_t port;
    char username[LIGHT_MQTT_USER_MAX];
    char password[LIGHT_MQTT_PASS_MAX];
    char prefix[LIGHT_MQTT_PREFIX_MAX];
};

struct light_config {
    uint32_t version;
    char names[LIGHT_CHANNEL_COUNT][LIGHT_NAME_MAX];
    struct light_group_config groups[LIGHT_GROUP_COUNT];
    struct light_preset_config presets[LIGHT_PRESET_COUNT];
    struct light_mqtt_config mqtt;
};

void light_config_init(void);
void light_config_snapshot(struct light_config *out);
esp_err_t light_config_set_name(uint8_t channel, const char *name);
esp_err_t light_config_set_group(uint8_t index, const char *name, uint32_t mask);
esp_err_t light_config_clear_group(uint8_t index);
esp_err_t light_config_set_preset(uint8_t index, const char *name,
        const uint16_t *duty);
esp_err_t light_config_clear_preset(uint8_t index);
esp_err_t light_config_set_mqtt(const char *host, uint16_t port,
        const char *username, const char *password, const char *prefix,
        bool enabled);

#endif
