/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The accessory side of AirPlay pairing as CarPlay uses it: pair-setup
 * (SRP-6a, RFC 5054 3072-bit group with SHA-512, user "Pair-Setup", fixed
 * code "3939", then an encrypted exchange of Ed25519 long-term keys),
 * pair-verify (X25519 plus Ed25519 signatures), the TLV8 bodies both use,
 * and the ChaCha20-Poly1305 framing of the control channel afterwards.
 *
 * Behaviour follows DiPlay (https://github.com/shihabal3amri/DiPlay),
 * commit 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/PairSetup.kt
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/Srp6a.kt
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/PairVerify.kt
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/Tlv8Codec.kt
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/ControlCipher.kt
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/AirPlayCrypto.kt
 *     (nonceLabel, nonce64, hkdfSha512)
 *   shared/src/main/java/com/shilapi/xcertplay/airplay/AirPlaySession.kt
 *     (acceptEvent: the event channel keys, revision 27)
 * Copyright (c) the DiPlay contributors. Written in C for SyncPlay, 2026,
 * with OpenSSL BIGNUM for SRP (0.9.8m and 3.x). */
#ifndef SYNCPLAY_AIRPLAY_PAIRING_H
#define SYNCPLAY_AIRPLAY_PAIRING_H

#include <stddef.h>
#include <stdint.h>

enum {
    SYNCPLAY_TLV_METHOD = 0x00,
    SYNCPLAY_TLV_IDENTIFIER = 0x01,
    SYNCPLAY_TLV_SALT = 0x02,
    SYNCPLAY_TLV_PUBLIC_KEY = 0x03,
    SYNCPLAY_TLV_PROOF = 0x04,
    SYNCPLAY_TLV_ENCRYPTED_DATA = 0x05,
    SYNCPLAY_TLV_STATE = 0x06,
    SYNCPLAY_TLV_ERROR = 0x07,
    SYNCPLAY_TLV_SIGNATURE = 0x0a,
    SYNCPLAY_TLV_FLAGS = 0x13,
    SYNCPLAY_AIRPLAY_MAX_CONTROLLERS = 4,
    SYNCPLAY_AIRPLAY_ID_MAX = 64
};

/* TLV8: find one item, joining 255-byte fragments. Returns its size, or
 * -1 when absent or larger than capacity. */
long syncplay_tlv8_get(const uint8_t *body, size_t size, uint8_t type, uint8_t *value,
                       size_t capacity);
/* Append one item (fragmented as needed). Returns the new size, or 0 when
 * it does not fit. */
size_t syncplay_tlv8_put(uint8_t *out, size_t used, size_t capacity, uint8_t type,
                         const uint8_t *value, size_t size);

/* The accessory's long-term pairing identity and the controllers it knows.
 * Saved with syncplay_airplay_identity_save; the seed is secret. */
struct syncplay_airplay_controller {
    char id[SYNCPLAY_AIRPLAY_ID_MAX + 1];
    uint8_t public_key[32];
};

struct syncplay_airplay_identity {
    uint8_t seed[32], public_key[32];
    char pairing_id[37]; /* lowercase UUID */
    unsigned controller_count;
    struct syncplay_airplay_controller controllers[SYNCPLAY_AIRPLAY_MAX_CONTROLLERS];
};

typedef int (*syncplay_random_fn)(uint8_t *out, size_t size);

int syncplay_airplay_identity_generate(struct syncplay_airplay_identity *identity,
                                       syncplay_random_fn random);
/* Serialise to at most capacity bytes; returns the size or 0. */
size_t syncplay_airplay_identity_save(const struct syncplay_airplay_identity *identity,
                                      uint8_t *out, size_t capacity);
int syncplay_airplay_identity_load(struct syncplay_airplay_identity *identity,
                                   const uint8_t *data, size_t size);

/* Outcomes, for the report. */
enum syncplay_pairing_event {
    SYNCPLAY_PAIRING_NONE,
    SYNCPLAY_PAIRING_SETUP_M2_SENT,
    SYNCPLAY_PAIRING_SETUP_M4_SENT,        /* the controller's SRP proof matched */
    SYNCPLAY_PAIRING_SETUP_PROOF_REJECTED, /* wrong proof: M4 with an error */
    SYNCPLAY_PAIRING_SETUP_M6_SENT,        /* controller key verified and saved */
    SYNCPLAY_PAIRING_SETUP_M5_REJECTED,
    SYNCPLAY_PAIRING_VERIFY_M2_SENT,
    SYNCPLAY_PAIRING_VERIFY_M4_SENT,       /* verified: control keys ready */
    SYNCPLAY_PAIRING_VERIFY_UNKNOWN_CONTROLLER,
    SYNCPLAY_PAIRING_VERIFY_REJECTED,
    SYNCPLAY_PAIRING_UNEXPECTED
};

struct syncplay_pairing {
    struct syncplay_airplay_identity *identity;
    syncplay_random_fn random;
    /* pair-setup */
    int setup_state;
    uint8_t salt[16], server_secret[32], server_public[384], session_key[64];
    /* pair-verify */
    int verify_state;
    uint8_t ephemeral_secret[32], ephemeral_public[32], peer_ephemeral[32], shared[32];
    uint8_t verify_key[32];
    /* results */
    int verified, identity_changed;
    uint8_t read_key[32], write_key[32];
    /* what the controller's M1 asked for (setup): method and flags */
    int m1_method;
    long m1_flags;
    unsigned controller_index;
};

void syncplay_pairing_init(struct syncplay_pairing *pairing,
                           struct syncplay_airplay_identity *identity, syncplay_random_fn random);
/* Handle one /pair-setup or /pair-verify body; writes the response body.
 * Returns the event; *out_size is 0 only when nothing can be answered. */
enum syncplay_pairing_event syncplay_pair_setup(struct syncplay_pairing *pairing,
                                                const uint8_t *body, size_t size, uint8_t *out,
                                                size_t capacity, size_t *out_size);
enum syncplay_pairing_event syncplay_pair_verify(struct syncplay_pairing *pairing,
                                                 const uint8_t *body, size_t size, uint8_t *out,
                                                 size_t capacity, size_t *out_size);
const char *syncplay_pairing_event_name(enum syncplay_pairing_event event);

/* The event channel's keys after pair-verify (DiPlay AirPlaySession
 * acceptEvent): HKDF-SHA512 of the pair-verify shared secret with salt
 * "Events-Salt"; the accessory reads with "Events-Read-Encryption-Key"
 * and writes with "Events-Write-Encryption-Key" (the control channel
 * names its keys the other way round). Returns 0, or -1 before
 * pair-verify completed. */
int syncplay_pairing_event_keys(const struct syncplay_pairing *pairing, uint8_t read_key[32],
                                uint8_t write_key[32]);

/* The control channel after pair-verify: frames of a 2-byte little-endian
 * length (also the associated data), ciphertext, and a 16-byte tag; nonce
 * = four zero bytes and a 64-bit little-endian counter per direction. */
struct syncplay_control_cipher {
    uint8_t read_key[32], write_key[32];
    uint64_t read_counter, write_counter;
};

void syncplay_control_cipher_init(struct syncplay_control_cipher *cipher,
                                  const uint8_t read_key[32], const uint8_t write_key[32]);
/* Decrypt whole frames from in; plaintext to out. Returns the bytes of in
 * consumed (whole frames only), or -1 for a bad tag or a too small out. */
long syncplay_control_decrypt(struct syncplay_control_cipher *cipher, const uint8_t *in,
                              size_t size, uint8_t *out, size_t capacity, size_t *out_size);
/* Encrypt in into frames of at most 1024 bytes; returns the size or 0. */
size_t syncplay_control_encrypt(struct syncplay_control_cipher *cipher, const uint8_t *in,
                                size_t size, uint8_t *out, size_t capacity);

#endif
