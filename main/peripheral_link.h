#ifndef PERIPHERAL_LINK_H
#define PERIPHERAL_LINK_H

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t peripheral_link_start(void);
void peripheral_link_stop(void);
esp_err_t peripheral_link_command(uint8_t command, const uint8_t *payload,
        uint16_t payload_length, uint8_t *status, uint8_t *response,
        size_t response_capacity, uint16_t *response_length,
        uint32_t timeout_ms);

#endif
