#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "protocol.h"

int main(void)
{
    static const uint8_t crc_vector[] = "123456789";
    assert(protocol_crc16(crc_vector, 9) == 0x29b1);

    uint8_t frame[PROTOCOL_MAX_FRAME];
    uint8_t payload[PROTOCOL_MAX_PAYLOAD];
    for (uint16_t i = 0; i < PROTOCOL_MAX_PAYLOAD; ++i)
        payload[i] = (uint8_t)(i * 7u + 3u);

    for (uint16_t length = 0; length <= PROTOCOL_MAX_PAYLOAD; ++length) {
        size_t size = protocol_encode(frame, sizeof(frame), PROTOCOL_FRAME_REQUEST,
                                      0x5au, PROTOCOL_COMMAND_SET_CHANNELS,
                                      length == 0 ? NULL : payload, length);
        assert(size == (size_t)length + PROTOCOL_OVERHEAD);
        assert(frame[0] == 0xa5 && frame[1] == 0x5a);
        assert(frame[2] == PROTOCOL_VERSION);
        assert(frame[3] == PROTOCOL_FRAME_REQUEST);
        assert(frame[4] == 0x5a && frame[5] == PROTOCOL_COMMAND_SET_CHANNELS);
        assert(protocol_read_u16(frame + 6) == length);
        assert(memcmp(frame + 8, payload, length) == 0);

        struct protocol_frame parsed;
        assert(protocol_parse(frame, size, &parsed) == (int)size);
        assert(parsed.type == PROTOCOL_FRAME_REQUEST);
        assert(parsed.sequence == 0x5a);
        assert(parsed.command == PROTOCOL_COMMAND_SET_CHANNELS);
        assert(parsed.payload_length == length);
        assert(memcmp(parsed.payload, payload, length) == 0);

        if (size > 0) {
            assert(protocol_parse(frame, size - 1, &parsed) == 0);
            frame[size - 1] ^= 0x80;
            assert(protocol_parse(frame, size, &parsed) == PROTOCOL_PARSE_BAD_CRC);
            frame[size - 1] ^= 0x80;
        }
    }

    assert(protocol_encode(frame, sizeof(frame), 1, 0, 0, payload,
                           PROTOCOL_MAX_PAYLOAD + 1) == 0);
    assert(protocol_encode(frame, PROTOCOL_OVERHEAD - 1, 1, 0, 0, NULL, 0) == 0);
    assert(protocol_encode(frame, sizeof(frame), 1, 0, 0, NULL, 1) == 0);

    uint8_t bad[PROTOCOL_OVERHEAD];
    memcpy(bad, frame, sizeof(bad));
    bad[0] = 0;
    struct protocol_frame parsed;
    assert(protocol_parse(bad, sizeof(bad), &parsed) == PROTOCOL_PARSE_BAD_SYNC);
    bad[0] = 0xa5;
    bad[1] = 0x5a;
    bad[2] = PROTOCOL_VERSION + 1;
    bad[6] = bad[7] = 0;
    assert(protocol_parse(bad, sizeof(bad), &parsed) == PROTOCOL_PARSE_BAD_VERSION);
    bad[2] = PROTOCOL_VERSION;
    bad[6] = PROTOCOL_MAX_PAYLOAD + 1;
    assert(protocol_parse(bad, sizeof(bad), &parsed) == PROTOCOL_PARSE_BAD_LENGTH);

    uint8_t value[2];
    protocol_write_u16(value, 0xbeef);
    assert(value[0] == 0xef && value[1] == 0xbe);
    assert(protocol_read_u16(value) == 0xbeef);

    puts("protocol codec tests passed");
    return 0;
}
