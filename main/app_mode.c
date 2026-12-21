#include "app_mode.h"

#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"

#define APP_MODE_NAMESPACE "app_cfg"
#define APP_MODE_KEY "mode"

static enum app_mode current_mode = APP_MODE_PROGRAMMER;
static enum app_mode next_mode = APP_MODE_PROGRAMMER;

void app_mode_init(void)
{
    nvs_handle_t handle;
    if (nvs_open(APP_MODE_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
        return;
    uint8_t stored = 0;
    if (nvs_get_u8(handle, APP_MODE_KEY, &stored) == ESP_OK &&
        stored <= APP_MODE_CONTROLLER)
        current_mode = (enum app_mode)stored;
    nvs_close(handle);
    next_mode = current_mode;
}

enum app_mode app_mode_get(void)
{
    return current_mode;
}

enum app_mode app_mode_get_next(void)
{
    return next_mode;
}

const char *app_mode_name(enum app_mode mode)
{
    switch (mode) {
    case APP_MODE_PROGRAMMER:
        return "programmer";
    case APP_MODE_CONTROLLER:
        return "controller";
    default:
        return "unknown";
    }
}

bool app_mode_parse(const char *text, enum app_mode *mode)
{
    if (text == NULL || mode == NULL)
        return false;
    if (strcmp(text, "programmer") == 0 || strcmp(text, "dap") == 0) {
        *mode = APP_MODE_PROGRAMMER;
        return true;
    }
    if (strcmp(text, "controller") == 0 || strcmp(text, "light") == 0) {
        *mode = APP_MODE_CONTROLLER;
        return true;
    }
    return false;
}

esp_err_t app_mode_set(enum app_mode mode)
{
    if (mode != APP_MODE_PROGRAMMER && mode != APP_MODE_CONTROLLER)
        return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_MODE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK)
        return err;
    err = nvs_set_u8(handle, APP_MODE_KEY, (uint8_t)mode);
    if (err == ESP_OK)
        err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK)
        next_mode = mode;
    return err;
}
