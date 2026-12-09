/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * iAP2 control session messages (session 10): the CSM frame, parameters,
 * and the wired CarPlay IdentificationInformation.
 *
 * Ported from DiPlay (https://github.com/shihabal3amri/DiPlay), commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/iap2/wire/Iap2WireCodec.kt
 *     (u8, u16, NUL-terminated strings, string lists, u16 lists, void)
 *   shared/src/main/java/com/shilapi/xcertplay/iap2/wire/Iap2CsmFramer.kt
 *     (0x4040, u16 length, u16 message id, parameters)
 *   shared/src/main/java/com/shilapi/xcertplay/transport/Iap2IdentificationClient.kt
 *     (identificationInformation for the wired link, the sent and received
 *      message lists, and the rejection lists in parameters 6 and 7)
 * Copyright (c) the DiPlay contributors. Rewritten in C by the SyncPlay
 * contributors, 2026. */
#ifndef SYNCPLAY_IAP2_CONTROL_H
#define SYNCPLAY_IAP2_CONTROL_H

#include <stddef.h>
#include <stdint.h>

enum {
    SYNCPLAY_IAP2_CSM_HEADER = 6,
    SYNCPLAY_IAP2_PARAMETER_HEADER = 4,
    SYNCPLAY_IAP2_START_IDENTIFICATION = 0x1d00,
    SYNCPLAY_IAP2_IDENTIFICATION_INFORMATION = 0x1d01,
    SYNCPLAY_IAP2_IDENTIFICATION_ACCEPTED = 0x1d02,
    SYNCPLAY_IAP2_IDENTIFICATION_REJECTED = 0x1d03,
    SYNCPLAY_IAP2_REQUEST_AUTHENTICATION_CERTIFICATE = 0xaa00,
    SYNCPLAY_IAP2_MAX_REJECTED_IDS = 32
};

/* A parsed control message; parameters borrows the input bytes. */
struct syncplay_iap2_message {
    uint16_t id;
    const uint8_t *parameters;
    size_t parameters_size;
};

struct syncplay_iap2_parameter {
    uint16_t id;
    const uint8_t *data;
    size_t size;
};

/* Parse one complete control message (the whole session payload). Returns
 * 0, or -1 when the start bytes or the length do not match. */
int syncplay_iap2_message_parse(const uint8_t *bytes, size_t size,
                                struct syncplay_iap2_message *message);

/* Iterate parameters: *offset starts at 0. Returns 1 with the next one, 0
 * at the end, -1 for a malformed list. */
int syncplay_iap2_parameter_next(const uint8_t *parameters, size_t size, size_t *offset,
                                 struct syncplay_iap2_parameter *parameter);

/* Find the first parameter with this id. Returns 1, 0 when absent, -1 when
 * the list is malformed. */
int syncplay_iap2_parameter_find(const struct syncplay_iap2_message *message, uint16_t id,
                                 struct syncplay_iap2_parameter *parameter);

/* A message with one parameter, as AuthenticationCertificate (0xAA01) and
 * AuthenticationResponse (0xAA03) are (DiPlay Iap2AuthenticationMessages).
 * Returns the size or zero. */
size_t syncplay_iap2_single_parameter(uint16_t message_id, uint16_t parameter_id,
                                      const uint8_t *data, size_t size,
                                      uint8_t *output, size_t capacity);

/* PowerSourceUpdate (0xAE03): available current and the charge flag, as
 * DiPlay's wired bring-up sends after authentication. Returns the size. */
size_t syncplay_iap2_power_source_update(unsigned current_ma, int charging,
                                         uint8_t *output, size_t capacity);

enum { SYNCPLAY_IAP2_SUBSCRIPTION_COUNT = 5 };

/* The five subscriptions of DiPlay's wired bring-up, by index 0 to 4:
 * StartNowPlayingUpdates (0x5000), StartRouteGuidanceUpdates (0x5200),
 * StartPowerUpdates (0xAE00), StartCommunicationsUpdates (0x4157) and
 * StartCallStateUpdates (0x4154). Returns the size, or zero for an index
 * out of range. */
size_t syncplay_iap2_subscription(unsigned index, uint8_t *output, size_t capacity);

/* CarPlayAvailability (0x4300) summary. Availability values are 1, 0, or
 * -1 when absent. The USB identifier is never copied, only its length
 * (-1 when absent). */
struct syncplay_iap2_carplay_availability {
    int wired_present;
    int wired_available;
    long usb_identifier_length;
    int wireless_present;
    int wireless_available;
    int theme_present;
    int theme_available;
    int malformed;
};

int syncplay_iap2_carplay_availability_parse(const struct syncplay_iap2_message *message,
                                             struct syncplay_iap2_carplay_availability *out);

/* Wired CarPlayStartSession (0x4301), DiPlay Iap2CarPlayMessages.startSession:
 * group 0 with the accessory's IPv6 text address, u32 2 the AirPlay port,
 * string 3 the device identifier, string 4 the AirPlay public key (hex) and
 * string 5 the source version. Returns the size or zero. */
size_t syncplay_iap2_carplay_start_session(const char *ipv6_address, unsigned long airplay_port,
                                           const char *device_identifier, const char *public_key,
                                           const char *source_version,
                                           uint8_t *output, size_t capacity);

/* Accessory strings for identification. They must be non-empty, without
 * NUL, '<' or control characters, and are generic: never the owner's MFi
 * identity. */
struct syncplay_iap2_identity {
    const char *name;
    const char *model;
    const char *manufacturer;
    const char *serial;
    const char *firmware;
    const char *hardware;
    const char *language;
    const char *external_accessory_protocol;
    uint8_t carplay_usb_interface;
};

/* Wired IdentificationInformation (0x1D01). Message IDs listed in omitted
 * are left out of parameters 6 and 7, for the single retry after a
 * rejection. Returns the size or zero. */
size_t syncplay_iap2_identification(const struct syncplay_iap2_identity *identity,
                                    const uint16_t *omitted, size_t omitted_count,
                                    uint8_t *output, size_t capacity);

/* An IdentificationRejected (0x1D03) summary. */
struct syncplay_iap2_rejection {
    size_t parameter_count;
    uint16_t parameter_ids[SYNCPLAY_IAP2_MAX_REJECTED_IDS];
    size_t message_count;  /* IDs from parameters 6 (sent) and 7 (received) */
    uint16_t message_ids[SYNCPLAY_IAP2_MAX_REJECTED_IDS];
    int malformed;
};

int syncplay_iap2_rejection_parse(const struct syncplay_iap2_message *message,
                                  struct syncplay_iap2_rejection *rejection);

/* 1 when the rejection only lists unsupported messages (parameters 6 and
 * 7), none of them an authentication message, so identification may be
 * sent once more without them (DiPlay omittableMessages). */
int syncplay_iap2_rejection_omittable(const struct syncplay_iap2_rejection *rejection);

#endif
