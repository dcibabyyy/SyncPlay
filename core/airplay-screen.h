/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The CarPlay screen stream (revision 28): its key, its messages, and what
 * an H.264 configuration and frame contain.
 *
 * Ported to C for SyncPlay, 2026, from DiPlay at commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54 (GPL-3.0, Copyright (c) the
 * DiPlay contributors):
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/ScreenStream.kt
 *       (ScreenStream.run and onMessage, ScreenCodec: the 128-byte header,
 *       the opcodes, the frame cipher, detectConfig, senderNanos),
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/CarPlayMediaEngine.kt
 *       (dataStreamKey and the DataStream-Output-Encryption-Key label).
 * The H.264 sequence parameter set reader follows ITU-T H.264 7.3.2.1.1
 * and is SyncPlay code. */
#ifndef SYNCPLAY_AIRPLAY_SCREEN_H
#define SYNCPLAY_AIRPLAY_SCREEN_H

#include <stddef.h>
#include <stdint.h>

/* HKDF-SHA512(shared, "DataStream-Salt" + connection_id as an unsigned
 * decimal, "DataStream-Output-Encryption-Key"). Returns 0. */
int syncplay_screen_key(const uint8_t shared[32], uint64_t connection_id, uint8_t key[32]);

enum {
    SYNCPLAY_SCREEN_HEADER = 128,
    SYNCPLAY_SCREEN_OP_FRAME = 0,
    SYNCPLAY_SCREEN_OP_CONFIG = 1,
    SYNCPLAY_SCREEN_TAG = 16
};

/* One whole message. For a frame, payload is the decrypted body (4-byte
 * length-prefixed NAL units); for a configuration, the body as sent; for
 * other opcodes, the body as sent. sender_ns is the header's NTP 32.32
 * little-endian time at byte 8, in nanoseconds. */
struct syncplay_screen_message {
    unsigned opcode;
    const uint8_t *payload;
    size_t payload_size;
    uint64_t sender_ns;
};

typedef void (*syncplay_screen_callback)(void *context,
                                         const struct syncplay_screen_message *message);

struct syncplay_screen_reader {
    uint8_t key[32];
    uint64_t counter; /* frames decrypted so far: the next nonce */
    uint8_t header[SYNCPLAY_SCREEN_HEADER];
    size_t header_have;
    uint8_t *body;
    size_t body_capacity, body_size, body_have;
    int failed; /* 1 too large, 2 bad tag */
    unsigned long messages, frames, configs, others;
};

/* body is the caller's buffer for one message body. */
void syncplay_screen_reader_init(struct syncplay_screen_reader *r, const uint8_t key[32],
                                 uint8_t *body, size_t body_capacity);
/* Feed stream bytes in order. Calls back once per whole message. Returns
 * 0, or -1 once failed (a body larger than the buffer, or a frame whose
 * tag does not verify); nothing more is read after that. */
int syncplay_screen_feed(struct syncplay_screen_reader *r, const uint8_t *data, size_t size,
                         syncplay_screen_callback callback, void *context);

/* ---- H.264 ---- */

struct syncplay_h264_config {
    const uint8_t *avcc; /* the AVCDecoderConfigurationRecord inside the body */
    size_t avcc_size;
    int profile, compatibility, level, length_size;
    const uint8_t *sps, *pps; /* the first of each */
    size_t sps_size, pps_size;
    int width, height; /* from the SPS, after cropping */
    int chroma_format;
};

/* Find the avcC record in a configuration body as DiPlay's detectConfig
 * does (after an "avcC" four-character code, or the body itself when it
 * looks like one), then read it and its first SPS. Returns 0, or -1 (also
 * for HEVC). */
int syncplay_h264_config_parse(const uint8_t *body, size_t size,
                               struct syncplay_h264_config *config);
/* Read width and height from one SPS NAL unit (with its header byte).
 * Returns 0, or -1. */
int syncplay_h264_sps_size(const uint8_t *sps, size_t size, int *width, int *height,
                           int *chroma_format);

/* Walk a length-prefixed frame: NAL units, and whether one is an IDR
 * slice. Returns the NAL unit count, or -1 when the lengths do not add up. */
int syncplay_h264_frame_scan(const uint8_t *frame, size_t size, int length_size, int *idr);

#endif
