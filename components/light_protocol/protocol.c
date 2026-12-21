#include "protocol.h"

uint16_t protocol_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xffffu;
    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                                  : (uint16_t)(crc << 1);
    }
    return crc;
}

uint16_t protocol_read_u16(const uint8_t *data)
{
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

void protocol_write_u16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
}

size_t protocol_encode(uint8_t *output, size_t capacity, uint8_t type,
                       uint8_t sequence, uint8_t command,
                       const uint8_t *payload, uint16_t payload_length)
{
    if (payload_length > PROTOCOL_MAX_PAYLOAD ||
        capacity < (size_t)payload_length + PROTOCOL_OVERHEAD)
        return 0;
    if (payload_length != 0 && payload == NULL)
        return 0;

    output[0] = 0xa5u;
    output[1] = 0x5au;
    output[2] = PROTOCOL_VERSION;
    output[3] = type;
    output[4] = sequence;
    output[5] = command;
    output[6] = (uint8_t)payload_length;
    output[7] = (uint8_t)(payload_length >> 8);
    for (uint16_t i = 0; i < payload_length; ++i)
        output[PROTOCOL_HEADER_SIZE + i] = payload[i];

    size_t body = PROTOCOL_HEADER_SIZE + payload_length;
    uint16_t crc = protocol_crc16(output, body);
    output[body] = (uint8_t)crc;
    output[body + 1] = (uint8_t)(crc >> 8);
    return body + 2;
}

int protocol_parse(const uint8_t *data, size_t length,
                   struct protocol_frame *frame)
{
    if (length < 2)
        return 0;
    if (data[0] != 0xa5u || data[1] != 0x5au)
        return PROTOCOL_PARSE_BAD_SYNC;
    if (length < PROTOCOL_HEADER_SIZE)
        return 0;
    if (data[2] != PROTOCOL_VERSION)
        return PROTOCOL_PARSE_BAD_VERSION;

    uint16_t payload_length = protocol_read_u16(data + 6);
    if (payload_length > PROTOCOL_MAX_PAYLOAD)
        return PROTOCOL_PARSE_BAD_LENGTH;

    size_t total = (size_t)payload_length + PROTOCOL_OVERHEAD;
    if (length < total)
        return 0;

    uint16_t received = protocol_read_u16(data + PROTOCOL_HEADER_SIZE +
                                          payload_length);
    if (protocol_crc16(data, PROTOCOL_HEADER_SIZE + payload_length) != received)
        return PROTOCOL_PARSE_BAD_CRC;

    frame->type = data[3];
    frame->sequence = data[4];
    frame->command = data[5];
    frame->payload_length = payload_length;
    for (uint16_t i = 0; i < payload_length; ++i)
        frame->payload[i] = data[PROTOCOL_HEADER_SIZE + i];
    return (int)total;
}
