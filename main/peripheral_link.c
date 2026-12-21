#include "peripheral_link.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "protocol.h"

#define LINK_UART UART_NUM_1
#define LINK_TX_GPIO GPIO_NUM_3
#define LINK_RX_GPIO GPIO_NUM_4
#define LINK_RX_CAPACITY 160

static bool link_started;
static uint8_t sequence = 1;

esp_err_t peripheral_link_start(void)
{
    if (link_started)
        return ESP_OK;

    const uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    if (uart_driver_install(LINK_UART, 4096, 2048, 0, NULL, 0) != ESP_OK)
        return ESP_FAIL;
    esp_err_t err = uart_param_config(LINK_UART, &uart_config);
    if (err == ESP_OK)
        err = uart_set_pin(LINK_UART, LINK_TX_GPIO, LINK_RX_GPIO,
                           UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        uart_driver_delete(LINK_UART);
        return err;
    }
    uart_flush_input(LINK_UART);
    link_started = true;
    return ESP_OK;
}

void peripheral_link_stop(void)
{
    if (!link_started)
        return;
    uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(100));
    uart_driver_delete(LINK_UART);
    gpio_reset_pin(LINK_TX_GPIO);
    gpio_reset_pin(LINK_RX_GPIO);
    link_started = false;
}

esp_err_t peripheral_link_command(uint8_t command, const uint8_t *payload,
        uint16_t payload_length, uint8_t *status, uint8_t *response,
        size_t response_capacity, uint16_t *response_length,
        uint32_t timeout_ms)
{
    if (!link_started || payload_length > PROTOCOL_MAX_PAYLOAD)
        return ESP_ERR_INVALID_STATE;
    if (payload_length != 0 && payload == NULL)
        return ESP_ERR_INVALID_ARG;

    uint8_t request[PROTOCOL_MAX_FRAME];
    uint8_t current_sequence = sequence++;
    if (current_sequence == 0)
        current_sequence = sequence++;
    size_t request_size = protocol_encode(request, sizeof(request),
            PROTOCOL_FRAME_REQUEST, current_sequence, command,
            payload, payload_length);
    if (request_size == 0)
        return ESP_ERR_INVALID_ARG;

    uart_flush_input(LINK_UART);
    int written = uart_write_bytes(LINK_UART, request, request_size);
    if (written != (int)request_size)
        return ESP_FAIL;

    uint8_t frame_buffer[LINK_RX_CAPACITY];
    size_t used = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < deadline) {
        uint8_t byte;
        int count = uart_read_bytes(LINK_UART, &byte, 1, pdMS_TO_TICKS(10));
        if (count < 0)
            return ESP_FAIL;
        if (count == 0)
            continue;
        if (used == 0 && byte != 0xa5)
            continue;
        if (used >= sizeof(frame_buffer)) {
            memmove(frame_buffer, frame_buffer + 1, sizeof(frame_buffer) - 1);
            used = sizeof(frame_buffer) - 1;
        }
        frame_buffer[used++] = byte;

        for (;;) {
            if (used < 2)
                break;
            if (frame_buffer[0] != 0xa5 || frame_buffer[1] != 0x5a) {
                memmove(frame_buffer, frame_buffer + 1, --used);
                continue;
            }
            if (used < PROTOCOL_HEADER_SIZE)
                break;
            if (frame_buffer[2] != PROTOCOL_VERSION) {
                memmove(frame_buffer, frame_buffer + 1, --used);
                continue;
            }
            uint16_t length = protocol_read_u16(frame_buffer + 6);
            if (length > PROTOCOL_MAX_PAYLOAD) {
                memmove(frame_buffer, frame_buffer + 1, --used);
                continue;
            }
            size_t total = (size_t)length + PROTOCOL_OVERHEAD;
            if (used < total)
                break;

            struct protocol_frame frame;
            int parsed = protocol_parse(frame_buffer, used, &frame);
            if (parsed < 0) {
                memmove(frame_buffer, frame_buffer + 1, --used);
                continue;
            }
            if (parsed == 0)
                break;
            memmove(frame_buffer, frame_buffer + parsed, used - parsed);
            used -= parsed;

            if (frame.type != PROTOCOL_FRAME_RESPONSE ||
                frame.sequence != current_sequence ||
                frame.command != command ||
                frame.payload_length == 0)
                continue;

            if (status != NULL)
                *status = frame.payload[0];
            uint16_t data_length = frame.payload_length - 1;
            if (response_length != NULL)
                *response_length = data_length;
            if (data_length != 0) {
                if (response == NULL || data_length > response_capacity)
                    return ESP_ERR_INVALID_SIZE;
                memcpy(response, frame.payload + 1, data_length);
            }
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}
