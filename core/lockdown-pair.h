/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Lockdown pairing material and messages for a host that pairs with an
 * iPhone over USBMUX.
 *
 * Ported from DiPlay (https://github.com/shihabal3amri/DiPlay), commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/transport/LockdownPairRecord.kt
 *     (certificate profile: RSA-2048 root and host keys, empty names,
 *      serial 0, SHA-256 with RSA, ten-year validity, root CA:TRUE, leaf
 *      CA:FALSE with digitalSignature and keyEncipherment, and a subject
 *      key identifier on the device certificate)
 *   shared/src/main/java/com/shilapi/xcertplay/transport/LockdownPairingClient.kt
 *     (request sequence: SetValue UntrustedHostBUID, GetValue
 *      DevicePublicKey and WiFiAddress, Pair with ProtocolVersion 2 and
 *      ExtendedPairingErrors, retry while PairingDialogResponsePending)
 * Copyright (c) the DiPlay contributors. Rewritten in C on OpenSSL by the
 * SyncPlay contributors, 2026.
 *
 * The code builds against the QNX 6.5 SDK's OpenSSL 0.9.8m and against
 * OpenSSL 3.x for host tests. Nothing here prints or logs key material. */
#ifndef SYNCPLAY_LOCKDOWN_PAIR_H
#define SYNCPLAY_LOCKDOWN_PAIR_H

#include <stddef.h>
#include <stdint.h>

enum { SYNCPLAY_PAIR_ID_SIZE = 37 };

/* The host's root and host RSA keys, generated before the iPhone arrives. */
struct syncplay_pair_keys;

/* PEM text of a complete pair record. Every pointer is heap memory owned
 * by the record and NUL-terminated; syncplay_pair_record_clear wipes it. */
struct syncplay_pair_record {
    char host_id[SYNCPLAY_PAIR_ID_SIZE];
    char system_buid[SYNCPLAY_PAIR_ID_SIZE];
    char wifi_address[32];
    char *device_certificate;
    char *host_certificate;
    char *root_certificate;
    char *host_private_key;
    char *root_private_key;
};

/* Make sure the random generator is seeded, from /dev/urandom if OpenSSL
 * did not seed itself. *source names what was used. Returns 0 when ready. */
int syncplay_pair_random_ready(const char **source);

/* Write an upper-case random UUID (36 characters and a NUL). */
int syncplay_pair_uuid(char output[SYNCPLAY_PAIR_ID_SIZE]);

/* After a failed keygen or record build: the stage that failed, such as
 * "wifi_address" or "device_certificate_verify", and the first OpenSSL
 * error code (0 if none). Neither carries key material. */
const char *syncplay_pair_failure(unsigned long *openssl_error);

struct syncplay_pair_keys *syncplay_pair_keys_generate(void);
void syncplay_pair_keys_free(struct syncplay_pair_keys *keys);

/* Build the three certificates from the iPhone's DevicePublicKey (PKCS#1
 * "RSA PUBLIC KEY" PEM bytes) and export both private keys as PKCS#8 PEM.
 * Returns 0, or -1 with the record cleared. */
int syncplay_pair_record_build(const struct syncplay_pair_keys *keys,
                               const uint8_t *device_public_key, size_t device_public_key_size,
                               const char *host_id, const char *system_buid,
                               const char *wifi_address, struct syncplay_pair_record *record);
void syncplay_pair_record_clear(struct syncplay_pair_record *record);

/* Length-prefixed lockdown requests. Each returns the total size or zero. */
size_t syncplay_lockdown_set_value(const char *label, const char *key, const char *value,
                                   uint8_t *output, size_t capacity);
size_t syncplay_lockdown_pair(const char *label, const struct syncplay_pair_record *record,
                              uint8_t *output, size_t capacity);
size_t syncplay_lockdown_start_session(const char *label, const char *host_id,
                                       const char *system_buid, uint8_t *output, size_t capacity);
/* StartService, sent inside the TLS session (DiPlay LockdownCarKitClient.kt). */
size_t syncplay_lockdown_start_service(const char *label, const char *service, uint8_t *output,
                                       size_t capacity);

/* The pair record as a stand-alone XML plist (no length prefix), with the
 * key names libimobiledevice uses. escrow_bag may be NULL. Returns the size
 * or zero. */
size_t syncplay_pair_record_plist(const struct syncplay_pair_record *record,
                                  const uint8_t *escrow_bag, size_t escrow_bag_size,
                                  char *output, size_t capacity);

/* Decode the base64 <data> that follows <key>name</key>. Returns 0 with
 * *size set, or -1 when absent, malformed or larger than capacity. */
int syncplay_plist_data(const char *xml, size_t xml_size, const char *name,
                        uint8_t *output, size_t capacity, size_t *size);

/* A non-negative <integer> of at most nine digits. Returns 0 or -1. */
int syncplay_plist_integer(const char *xml, size_t xml_size, const char *name, long *value);

/* 1 for <true/>, 0 for <false/>, -1 when absent or another type. */
int syncplay_plist_bool(const char *xml, size_t xml_size, const char *name);

/* Copy the lockdown Error as text: the string itself, or ErrorString when
 * Error is another type. Returns 1 when an error is present, 0 when the
 * reply has none, -1 when it cannot be read. */
int syncplay_lockdown_error(const char *xml, size_t xml_size, char *output, size_t capacity);

/* Standard base64 with no line breaks. Returns the length or zero. */
size_t syncplay_base64_encode(const uint8_t *input, size_t size, char *output, size_t capacity);

#endif
