#include "light_config.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

#define CONFIG_VERSION 3u
#define LEGACY_CONFIG_VERSION 2u
#define CONFIG_NAMESPACE "light_cfg"
#define CONFIG_KEY "config_v3"
#define LEGACY_CONFIG_KEY "config"

struct legacy_light_config {
    uint32_t version;
    char names[PROTOCOL_LEGACY_CHANNEL_COUNT][LIGHT_NAME_MAX];
    struct light_group_config groups[LIGHT_GROUP_COUNT];
    struct {
        char name[LIGHT_PRESET_NAME_MAX];
        uint16_t duty[PROTOCOL_LEGACY_CHANNEL_COUNT];
    } presets[LIGHT_PRESET_COUNT];
    struct light_mqtt_config mqtt;
};

static struct light_config config;
static SemaphoreHandle_t config_lock;

static void set_defaults(struct light_config *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->version = CONFIG_VERSION;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        snprintf(cfg->names[i], sizeof(cfg->names[i]), "Channel %u", i);
    snprintf(cfg->names[20], sizeof(cfg->names[20]), "Derby Blue");
    snprintf(cfg->names[21], sizeof(cfg->names[21]), "Derby Green");
    cfg->mqtt.port = 1883;
    snprintf(cfg->mqtt.prefix, sizeof(cfg->mqtt.prefix), "spoo");
}

static esp_err_t save_locked(const struct light_config *cfg)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK)
        return err;
    err = nvs_set_blob(handle, CONFIG_KEY, cfg, sizeof(*cfg));
    if (err == ESP_OK)
        err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static bool valid_text(const char *text, size_t max_length, bool allow_empty)
{
    if (text == NULL)
        return false;
    size_t length = strlen(text);
    if (length > max_length || (!allow_empty && length == 0))
        return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x20 || c == 0x7f)
            return false;
    }
    return true;
}

static void load_legacy(nvs_handle_t handle)
{
    struct legacy_light_config stored;
    size_t size = sizeof(stored);
    if (nvs_get_blob(handle, LEGACY_CONFIG_KEY, &stored, &size) != ESP_OK ||
        size != sizeof(stored) || stored.version != LEGACY_CONFIG_VERSION)
        return;

    memcpy(config.names, stored.names, sizeof(stored.names));
    memcpy(config.groups, stored.groups, sizeof(stored.groups));
    for (uint8_t i = 0; i < LIGHT_PRESET_COUNT; ++i) {
        memcpy(config.presets[i].name, stored.presets[i].name, sizeof(stored.presets[i].name));
        memcpy(config.presets[i].duty, stored.presets[i].duty, sizeof(stored.presets[i].duty));
    }
    config.mqtt = stored.mqtt;
}

void light_config_init(void)
{
    config_lock = xSemaphoreCreateMutex();
    set_defaults(&config);

    nvs_handle_t handle;
    if (nvs_open(CONFIG_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
        return;
    size_t size = sizeof(config);
    if (nvs_get_blob(handle, CONFIG_KEY, &config, &size) != ESP_OK ||
        size != sizeof(config) || config.version != CONFIG_VERSION) {
        set_defaults(&config);
        load_legacy(handle);
    }
    nvs_close(handle);
}

void light_config_snapshot(struct light_config *out)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    *out = config;
    xSemaphoreGive(config_lock);
}

esp_err_t light_config_set_name(uint8_t channel, const char *name)
{
    if (channel >= LIGHT_CHANNEL_COUNT ||
        !valid_text(name, LIGHT_NAME_MAX - 1, true))
        return ESP_ERR_INVALID_ARG;
    struct light_config updated;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    updated = config;
    memset(updated.names[channel], 0, LIGHT_NAME_MAX);
    snprintf(updated.names[channel], LIGHT_NAME_MAX, "%s", name);
    esp_err_t err = save_locked(&updated);
    if (err == ESP_OK)
        config = updated;
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t light_config_set_group(uint8_t index, const char *name, uint32_t mask)
{
    if (index >= LIGHT_GROUP_COUNT ||
        !valid_text(name, LIGHT_GROUP_NAME_MAX - 1, false))
        return ESP_ERR_INVALID_ARG;
    if (mask == 0 || (mask & ~((1u << LIGHT_CHANNEL_COUNT) - 1u)) != 0)
        return ESP_ERR_INVALID_ARG;
    struct light_config updated;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    updated = config;
    memset(updated.groups[index].name, 0, LIGHT_GROUP_NAME_MAX);
    snprintf(updated.groups[index].name, LIGHT_GROUP_NAME_MAX, "%s", name);
    updated.groups[index].mask = mask;
    esp_err_t err = save_locked(&updated);
    if (err == ESP_OK)
        config = updated;
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t light_config_clear_group(uint8_t index)
{
    if (index >= LIGHT_GROUP_COUNT)
        return ESP_ERR_INVALID_ARG;
    struct light_config updated;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    updated = config;
    memset(&updated.groups[index], 0, sizeof(updated.groups[index]));
    esp_err_t err = save_locked(&updated);
    if (err == ESP_OK)
        config = updated;
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t light_config_set_preset(uint8_t index, const char *name,
        const uint16_t *duty)
{
    if (index >= LIGHT_PRESET_COUNT || duty == NULL ||
        !valid_text(name, LIGHT_PRESET_NAME_MAX - 1, false))
        return ESP_ERR_INVALID_ARG;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        if (duty[i] > 1000)
            return ESP_ERR_INVALID_ARG;

    struct light_config updated;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    updated = config;
    memset(updated.presets[index].name, 0, LIGHT_PRESET_NAME_MAX);
    snprintf(updated.presets[index].name, LIGHT_PRESET_NAME_MAX, "%s", name);
    memcpy(updated.presets[index].duty, duty,
           sizeof(updated.presets[index].duty));
    esp_err_t err = save_locked(&updated);
    if (err == ESP_OK)
        config = updated;
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t light_config_clear_preset(uint8_t index)
{
    if (index >= LIGHT_PRESET_COUNT)
        return ESP_ERR_INVALID_ARG;
    struct light_config updated;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    updated = config;
    memset(&updated.presets[index], 0, sizeof(updated.presets[index]));
    esp_err_t err = save_locked(&updated);
    if (err == ESP_OK)
        config = updated;
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t light_config_set_mqtt(const char *host, uint16_t port,
        const char *username, const char *password, const char *prefix,
        bool enabled)
{
    if (!valid_text(host, LIGHT_MQTT_HOST_MAX - 1, true) ||
        !valid_text(username, LIGHT_MQTT_USER_MAX - 1, true) ||
        !valid_text(prefix, LIGHT_MQTT_PREFIX_MAX - 1, false) ||
        strpbrk(prefix, "#+") != NULL)
        return ESP_ERR_INVALID_ARG;
    if (password != NULL && !valid_text(password, LIGHT_MQTT_PASS_MAX - 1, true))
        return ESP_ERR_INVALID_ARG;
    if (enabled && host[0] == '\0')
        return ESP_ERR_INVALID_ARG;
    if (port == 0)
        port = 1883;

    struct light_config updated;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    updated = config;
    updated.mqtt.enabled = enabled;
    updated.mqtt.port = port;
    snprintf(updated.mqtt.host, sizeof(updated.mqtt.host), "%s", host);
    snprintf(updated.mqtt.username, sizeof(updated.mqtt.username), "%s", username);
    snprintf(updated.mqtt.prefix, sizeof(updated.mqtt.prefix), "%s", prefix);
    if (password != NULL)
        snprintf(updated.mqtt.password, sizeof(updated.mqtt.password), "%s", password);
    esp_err_t err = save_locked(&updated);
    if (err == ESP_OK)
        config = updated;
    xSemaphoreGive(config_lock);
    return err;
}

