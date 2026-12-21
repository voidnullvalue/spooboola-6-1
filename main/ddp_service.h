#ifndef SPOO_DDP_SERVICE_H
#define SPOO_DDP_SERVICE_H
#include <stdint.h>
#include "esp_err.h"
#include "ddp_model.h"
struct ddp_status {
    uint32_t packets, errors, pushes, applied, coalesced;
    uint32_t incoming_fps, applied_fps;
    int32_t age_ms;
    bool listening, active, released;
    uint8_t preview[DDP_MAX_PIXELS * 3];
};

void ddp_service_start(void);
void ddp_config_get(struct ddp_config *config);
esp_err_t ddp_config_save(const struct ddp_config *config);
void ddp_status_get(struct ddp_status *status);
void ddp_release(bool release);
esp_err_t ddp_all_off(void);
esp_err_t ddp_emergency(bool stop);
esp_err_t ddp_test_pixel(uint16_t pixel, const uint8_t color[3]);
#endif
