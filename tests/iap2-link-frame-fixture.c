#include "iap2-link-frame.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    static const uint8_t expected[] = {
        0xff, 0x5a, 0x00, 0x0d, 0x40, 0x01, 0x02, 0x03, 0x54,
        0x12, 0x34, 0x56, 0x64
    };
    const struct syncplay_iap2_frame data = { 0x40, 1, 2, 3, expected + 9, 3 };
    const struct syncplay_iap2_frame ack = { 0x40, 2, 3, 0, NULL, 0 };
    struct syncplay_iap2_frame decoded;
    uint8_t bytes[sizeof(expected) + 9];
    size_t consumed, i;

    assert(syncplay_iap2_encode_frame(&data, bytes, sizeof(expected) - 1) == 0);
    assert(syncplay_iap2_encode_frame(&data, bytes, sizeof(bytes)) == sizeof(expected));
    assert(memcmp(bytes, expected, sizeof(expected)) == 0);
    assert(syncplay_iap2_encode_frame(&ack, bytes + sizeof(expected), 9) == 9);

    for (i = 0; i < sizeof(expected); i++) {
        assert(syncplay_iap2_decode_frame(bytes, i, sizeof(bytes), &decoded, &consumed) ==
               SYNCPLAY_IAP2_FRAME_INCOMPLETE);
        assert(consumed == 0);
    }
    assert(syncplay_iap2_decode_frame(bytes, sizeof(bytes), sizeof(bytes), &decoded, &consumed) ==
           SYNCPLAY_IAP2_FRAME_COMPLETE);
    assert(consumed == sizeof(expected) && decoded.payload_size == 3);
    assert(decoded.control == 0x40 && decoded.sequence == 1 &&
           decoded.acknowledgement == 2 && decoded.session == 3);
    assert(memcmp(decoded.payload, expected + 9, 3) == 0);
    assert(syncplay_iap2_decode_frame(bytes + consumed, sizeof(bytes) - consumed,
                                    sizeof(bytes), &decoded, &consumed) ==
           SYNCPLAY_IAP2_FRAME_COMPLETE);
    assert(consumed == 9 && decoded.payload_size == 0 && decoded.payload == NULL);

    assert(syncplay_iap2_decode_frame(bytes, sizeof(bytes), sizeof(expected) - 1, &decoded, &consumed) ==
           SYNCPLAY_IAP2_FRAME_INVALID);
    bytes[8] ^= 1;
    assert(syncplay_iap2_decode_frame(bytes, sizeof(bytes), sizeof(bytes), &decoded, &consumed) ==
           SYNCPLAY_IAP2_FRAME_INVALID);
    bytes[8] ^= 1;
    bytes[9] ^= 1;
    assert(syncplay_iap2_decode_frame(bytes, sizeof(bytes), sizeof(bytes), &decoded, &consumed) ==
           SYNCPLAY_IAP2_FRAME_INVALID);
    assert(consumed == 0);
    puts("Synthetic iAP2 link frames passed length, split, concatenation and checksum checks.");
    return 0;
}
