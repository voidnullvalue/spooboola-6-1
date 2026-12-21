#ifndef PERIPHERAL_PROTOCOL_H
#define PERIPHERAL_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

enum {
    PROTOCOL_VERSION = 1,
    PROTOCOL_LEGACY_CHANNEL_COUNT = 20,
    PROTOCOL_CHANNEL_COUNT = 22,
    PROTOCOL_CAPS_MAX_SIZE = 4 + PROTOCOL_CHANNEL_COUNT,
    PROTOCOL_STATE_MAX_SIZE = 4 + 2 * PROTOCOL_CHANNEL_COUNT,
    PROTOCOL_MAX_PAYLOAD = 64,
    PROTOCOL_HEADER_SIZE = 8,
    PROTOCOL_OVERHEAD = 10,
    PROTOCOL_MAX_FRAME = PROTOCOL_MAX_PAYLOAD + PROTOCOL_OVERHEAD
};

enum protocol_frame_type {
    PROTOCOL_FRAME_REQUEST = 1,
    PROTOCOL_FRAME_RESPONSE = 2
};

enum protocol_command {
    PROTOCOL_COMMAND_PING = 1,
    PROTOCOL_COMMAND_GET_INFO = 2,
    PROTOCOL_COMMAND_GET_CAPS = 3,
    PROTOCOL_COMMAND_GET_STATE = 4,
    PROTOCOL_COMMAND_SET_CHANNEL = 5,
    PROTOCOL_COMMAND_SET_CHANNELS = 6,
    PROTOCOL_COMMAND_ALL_OFF = 7,
    PROTOCOL_COMMAND_RETURN_SWD = 8,
    /* Windowed activity from the factory PA11 sound-gate input. */
    PROTOCOL_COMMAND_GET_AUDIO = 9
};

enum protocol_status {
    PROTOCOL_STATUS_OK = 0,
    PROTOCOL_STATUS_INVALID = 1,
    PROTOCOL_STATUS_UNKNOWN_COMMAND = 2,
    PROTOCOL_STATUS_INVALID_LENGTH = 3,
    PROTOCOL_STATUS_INVALID_CRC = 4,
    PROTOCOL_STATUS_LOCKED = 5,
    PROTOCOL_STATUS_UNAVAILABLE = 6
};

enum protocol_parse_result {
    PROTOCOL_PARSE_BAD_SYNC = -1,
    PROTOCOL_PARSE_BAD_VERSION = -2,
    PROTOCOL_PARSE_BAD_LENGTH = -3,
    PROTOCOL_PARSE_BAD_CRC = -4
};

struct protocol_frame {
    uint8_t type;
    uint8_t sequence;
    uint8_t command;
    uint16_t payload_length;
    uint8_t payload[PROTOCOL_MAX_PAYLOAD];
};

uint16_t protocol_crc16(const uint8_t *data, size_t length);
size_t protocol_encode(uint8_t *output, size_t capacity, uint8_t type,
                       uint8_t sequence, uint8_t command,
                       const uint8_t *payload, uint16_t payload_length);
int protocol_parse(const uint8_t *data, size_t length,
                   struct protocol_frame *frame);
uint16_t protocol_read_u16(const uint8_t *data);
void protocol_write_u16(uint8_t *data, uint16_t value);

#endif
