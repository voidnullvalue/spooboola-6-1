#include "party_light.h"

#include "app_mode.h"
#include "controller.h"
#include "ddp_service.h"
#include "effects_engine.h"
#include "audio_engine.h"
#include "esp_err.h"
#include "esp_log.h"
#include "light_config.h"
#include "mqtt_bridge.h"
#include "reboot.h"
#include "web_server.h"
#include "wifi.h"

static const char *TAG = "party_light";

void party_light_run(void)
{
    ESP_LOGI(TAG, "starting party light controller mode");
    light_config_init();
    controller_init();
    audio_engine_init();
    effects_engine_init();

#ifdef CONFIG_ESP_DAP_MANAGE_WIFI
    if (wifi_init() != 0) {
        if (wifi_get_operating_mode() == WIFI_OPERATING_MODE_AP) {
            ESP_LOGE(TAG, "SoftAP failed to start; network services disabled. "
                     "Fix settings and reboot.");
        } else {
            ESP_LOGE(TAG, "WiFi connection failed; restarting");
            reboot();
        }
    }
#endif

    esp_err_t err = controller_start();
    if (err != ESP_OK)
        ESP_LOGE(TAG, "target link start failed: %s", esp_err_to_name(err));

    ddp_service_start();
    err = effects_engine_start();
    if (err != ESP_OK)
        ESP_LOGE(TAG, "effects engine failed: %s", esp_err_to_name(err));
    err = web_server_start();
    if (err != ESP_OK)
        ESP_LOGE(TAG, "web server start failed: %s", esp_err_to_name(err));
    mqtt_bridge_start();

#ifdef CONFIG_ESP_DAP_MANAGE_WIFI
    if (err == ESP_OK)
        wifi_mark_service_started();
#endif
    ESP_LOGI(TAG, "controller mode ready");
}
