/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The AirPlay receiver's answers after pair-verify, on the encrypted
 * control channel.
 *
 * Ported to C for SyncPlay, 2026, from DiPlay at commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54 (GPL-3.0, Copyright (c) the
 * DiPlay contributors):
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/MfiSapAuthSetup.kt
 *       (/auth-setup, the MFi certificate type),
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/AirPlayInfoPlist.kt
 *       (/info, without audio, cluster display, icons or HEVC),
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/AirPlayHid.kt
 *       (the four HID device descriptors),
 *   common/src/main/java/com/shilapi/xcertplay/DiPlayBootstrap.kt
 *       (deviceId from the accessory's public key),
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/AirPlaySession.kt
 *       (handleSetup and setupEnabledFeatures: the session SETUP answer),
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/NtpClock.kt
 *       (the timing packets). */
#ifndef SYNCPLAY_AIRPLAY_RECEIVER_H
#define SYNCPLAY_AIRPLAY_RECEIVER_H

#include <stddef.h>
#include <stdint.h>

#include "accessory-auth.h"

enum syncplay_auth_setup_result {
    SYNCPLAY_AUTH_SETUP_OK,
    SYNCPLAY_AUTH_SETUP_MALFORMED, /* not [version 1][32-byte X25519 key] */
    SYNCPLAY_AUTH_SETUP_WEAK_KEY, /* the shared secret is all zero */
    SYNCPLAY_AUTH_SETUP_NO_CERTIFICATE,
    SYNCPLAY_AUTH_SETUP_SIGN_FAILED,
    SYNCPLAY_AUTH_SETUP_TOO_LARGE,
    SYNCPLAY_AUTH_SETUP_CRYPTO_FAILED
};

/* MFi-SAP /auth-setup, accessory side. body is the request: version 1 and
 * the controller's X25519 public key. secret is a fresh X25519 secret for
 * this answer. The response is
 *   [our X25519 public key, 32][u32 BE certificate size][certificate]
 *   [u32 BE signature size][signature, AES-128-CTR encrypted]
 * where the signature is the MFi provider's over SHA-1 (mfi_major 2) or
 * SHA-256 (otherwise) of our key then theirs, and the AES key and IV are the
 * first 16 bytes of SHA-1("AES-KEY" | shared) and SHA-1("AES-IV" | shared). */
enum syncplay_auth_setup_result syncplay_airplay_auth_setup(
    const uint8_t *body, size_t size, const uint8_t secret[32],
    const struct syncplay_auth_provider *mfi, int mfi_major, uint8_t *out, size_t capacity,
    size_t *written);
const char *syncplay_auth_setup_result_name(enum syncplay_auth_setup_result result);

/* AES-128 in counter mode, the whole 16-byte IV counting big-endian (as
 * Java's AES/CTR/NoPadding). out may equal in. Returns 0. */
int syncplay_aes128_ctr(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in,
                        size_t size, uint8_t *out);

/* "XX:XX:XX:XX:XX:XX" from the first six bytes of SHA-256(public key), with
 * the locally administered bit set and the multicast bit clear. */
int syncplay_airplay_device_id(const uint8_t public_key[32], char out[18]);

struct syncplay_airplay_info {
    const char *name, *model, *manufacturer, *device_id, *source_version, *display_uuid;
    int width, height, width_mm, height_mm, fps;
    /* Revision 64: declare audio output (48 kHz PCM only, DiPlay's
     * audioFormats and audioLatencies without the compressed formats,
     * telephony and speech input). */
    int audio;
};

/* The /info binary plist. Returns its size, or 0. */
size_t syncplay_airplay_info_plist(const struct syncplay_airplay_info *info, uint8_t *out,
                                   size_t capacity);
/* The features value /info declares (DiPlay's CarPlay features without the
 * audio bits). */
int64_t syncplay_airplay_info_features(void);
/* Revision 64: DiPlay's CARPLAY_FEATURES with the audio bits. */
int64_t syncplay_airplay_info_features_audio(void);

/* Revision 64: the audio stream formats this receiver offers: PCM 48 kHz,
 * mono (0x4000) or stereo (0x8000). */
#define SYNCPLAY_AIRPLAY_AUDIO_FORMATS 0xc000

/* Revision 64: the answer to an audio stream SETUP (types 100 and 101):
 * {streams: [{type, dataPort, controlPort, streamConnectionID}, ...]}. */
struct syncplay_airplay_audio_answer {
    int type, data_port, control_port;
    int64_t connection_id;
};
size_t syncplay_airplay_setup_audio_plist(const struct syncplay_airplay_audio_answer *answers,
                                          unsigned count, uint8_t *out, size_t capacity);
/* Sample rate and channels of one audioFormat bit (PCM only); 0 when the
 * value is not a single PCM format. */
int syncplay_airplay_pcm_format(int64_t bits, int *rate, int *channels);

/* The answer to the session SETUP (the one without "streams"):
 * {timingPort, eventPort, keepAlivePort (only when keep_alive_port > 0),
 * enabledFeatures: ["iAPChannel", "viewAreas"]}, as DiPlay answers with no
 * HEVC, cluster, corner masks, video in car or buffered audio. Returns the
 * size, or 0. */
size_t syncplay_airplay_setup_session_plist(int timing_port, int event_port,
                                            int keep_alive_port, uint8_t *out,
                                            size_t capacity);

/* The answer to a stream SETUP (revision 28; DiPlay handleStreams):
 * {streams: [{type, dataPort}, ...]} for the streams accepted, in order.
 * Returns the size, or 0. */
size_t syncplay_airplay_setup_streams_plist(const int *types, const int *ports, unsigned count,
                                            uint8_t *out, size_t capacity);

/* Revision 30: touch and commands on the event channel (DiPlay
 * AirPlayHid.touchReport and AirPlaySession.sendHidReport/showClusterUrl).
 * The touch report has two 6-byte slots: slot number, 1 when the finger is
 * down, x and y in display pixels, little-endian. A slot without a contact
 * is reported up at 0,0. */
enum { SYNCPLAY_TOUCH_SLOTS = 2, SYNCPLAY_TOUCH_REPORT = 12 };

struct syncplay_touch_contact {
    int slot, down, x, y;
};

/* Contacts with a slot outside 0-1 are ignored; x and y are clamped to
 * 0..width-1 and 0..height-1. */
void syncplay_airplay_touch_report(const struct syncplay_touch_contact *contacts, unsigned count,
                                   int width, int height, uint8_t out[SYNCPLAY_TOUCH_REPORT]);
/* {type: "hidSendReport", uuid, hidReport: <data>}. Returns the size, or 0. */
size_t syncplay_airplay_hid_command(const char *uuid, const uint8_t *report, size_t size,
                                    uint8_t *out, size_t capacity);
/* {type: "forceKeyFrame", params: {uuid}}: asks the iPhone for an IDR on
 * the display uuid. Returns the size, or 0. */
size_t syncplay_airplay_keyframe_command(const char *display_uuid, uint8_t *out, size_t capacity);

/* The timing exchange on the timing ports (UDP): 32-byte packets, byte 0
 * 0x80, byte 1 the type (210 request, 211 response), bytes 2-3 0x0007,
 * then NTP64 big-endian timestamps: originate at 8, receive at 16,
 * transmit at 24. A request carries only its transmit time; the answer
 * copies it into originate and adds its own receive and transmit times. */
enum {
    SYNCPLAY_TIMING_PACKET = 32,
    SYNCPLAY_TIMING_REQUEST = 210,
    SYNCPLAY_TIMING_RESPONSE = 211
};

void syncplay_timing_request(uint8_t out[32], uint64_t transmit);
/* Answer a request; returns 0, or -1 when packet is not a request. */
int syncplay_timing_answer(const uint8_t *packet, size_t size, uint64_t receive, uint64_t transmit,
                           uint8_t out[32]);
/* Read a response's times; returns 0, or -1 when packet is not one. */
int syncplay_timing_read_response(const uint8_t *packet, size_t size, uint64_t *originate,
                                  uint64_t *receive, uint64_t *transmit);
/* From t1 (our request), t2 and t3 (the peer's receive and transmit) and
 * t4 (our receipt): round trip (t4 - t1) - (t3 - t2) and offset
 * ((t2 - t1) + (t3 - t4)) / 2, both in microseconds. */
void syncplay_timing_measure(uint64_t t1, uint64_t t2, uint64_t t3, uint64_t t4,
                             int64_t *rtt_us, int64_t *offset_us);

#endif
