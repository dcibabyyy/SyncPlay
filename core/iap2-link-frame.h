#ifndef SYNCPLAY_IAP2_LINK_FRAME_H
#define SYNCPLAY_IAP2_LINK_FRAME_H

#include <stddef.h>
#include <stdint.h>

enum syncplay_iap2_frame_status {
    SYNCPLAY_IAP2_FRAME_INVALID = -1,
    SYNCPLAY_IAP2_FRAME_INCOMPLETE = 0,
    SYNCPLAY_IAP2_FRAME_COMPLETE = 1
};

struct syncplay_iap2_frame {
    uint8_t control;
    uint8_t sequence;
    uint8_t acknowledgement;
    uint8_t session;
    const uint8_t *payload;
    size_t payload_size;
};

/* Decode the first frame at an established frame boundary. Keep incomplete
 * bytes until more arrive and advance by consumed on success. An invalid
 * frame or excessive declared length is an error for the calling transport.
 * The decoded payload borrows the supplied bytes. */
enum syncplay_iap2_frame_status syncplay_iap2_decode_frame(
    const uint8_t *bytes, size_t size, size_t frame_limit,
    struct syncplay_iap2_frame *frame, size_t *consumed);

/* Encode to a separate output buffer. Returns the size, or zero on error. */
size_t syncplay_iap2_encode_frame(
    const struct syncplay_iap2_frame *frame, uint8_t *output, size_t capacity);

#endif
