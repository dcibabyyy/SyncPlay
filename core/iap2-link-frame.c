#include "iap2-link-frame.h"

#include <string.h>

enum { HEADER_SIZE = 9, FRAME_OVERHEAD = HEADER_SIZE + 1 };

static uint8_t checksum(const uint8_t *bytes, size_t size)
{
    uint8_t sum = 0;

    while (size-- > 0)
        sum = (uint8_t)(sum + *bytes++);

    return (uint8_t)(0u - sum);
}

enum syncplay_iap2_frame_status syncplay_iap2_decode_frame(
    const uint8_t *bytes, size_t size, size_t frame_limit,
    struct syncplay_iap2_frame *frame, size_t *consumed)
{
    size_t frame_size;
    size_t payload_size;

    if (consumed == NULL)
        return SYNCPLAY_IAP2_FRAME_INVALID;
    *consumed = 0;

    if (bytes == NULL || frame == NULL || frame_limit < HEADER_SIZE)
        return SYNCPLAY_IAP2_FRAME_INVALID;
    if (size < HEADER_SIZE)
        return SYNCPLAY_IAP2_FRAME_INCOMPLETE;

    frame_size = ((size_t)bytes[2] << 8) | bytes[3];
    if (bytes[0] != 0xff || bytes[1] != 0x5a ||
        frame_size < HEADER_SIZE || frame_size == FRAME_OVERHEAD ||
        frame_size > frame_limit || checksum(bytes, HEADER_SIZE) != 0)
        return SYNCPLAY_IAP2_FRAME_INVALID;
    if (size < frame_size)
        return SYNCPLAY_IAP2_FRAME_INCOMPLETE;

    payload_size = frame_size == HEADER_SIZE ? 0 : frame_size - FRAME_OVERHEAD;
    if (payload_size != 0 && checksum(bytes + HEADER_SIZE, payload_size + 1) != 0)
        return SYNCPLAY_IAP2_FRAME_INVALID;

    frame->control = bytes[4];
    frame->sequence = bytes[5];
    frame->acknowledgement = bytes[6];
    frame->session = bytes[7];
    frame->payload = payload_size == 0 ? NULL : bytes + HEADER_SIZE;
    frame->payload_size = payload_size;
    *consumed = frame_size;
    return SYNCPLAY_IAP2_FRAME_COMPLETE;
}

size_t syncplay_iap2_encode_frame(
    const struct syncplay_iap2_frame *frame, uint8_t *output, size_t capacity)
{
    size_t size;

    if (frame == NULL || output == NULL ||
        frame->payload_size > UINT16_MAX - FRAME_OVERHEAD ||
        (frame->payload_size != 0 && frame->payload == NULL))
        return 0;
    size = HEADER_SIZE;
    if (frame->payload_size != 0)
        size = FRAME_OVERHEAD + frame->payload_size;
    if (size > capacity)
        return 0;

    output[0] = 0xff;
    output[1] = 0x5a;
    output[2] = (uint8_t)(size >> 8);
    output[3] = (uint8_t)size;
    output[4] = frame->control;
    output[5] = frame->sequence;
    output[6] = frame->acknowledgement;
    output[7] = frame->session;
    output[8] = checksum(output, HEADER_SIZE - 1);
    if (frame->payload_size != 0) {
        memcpy(output + HEADER_SIZE, frame->payload, frame->payload_size);
        output[size - 1] = checksum(frame->payload, frame->payload_size);
    }
    return size;
}
