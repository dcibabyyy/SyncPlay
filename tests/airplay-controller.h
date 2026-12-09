/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A test-only AirPlay pairing controller (the iPhone's side), written
 * independently of core/airplay-pairing.c on OpenSSL 3: its own TLV8, an
 * SRP-6a client with BIGNUM, and OpenSSL's Ed25519, X25519,
 * ChaCha20-Poly1305 and HKDF. Host tests and the fake iPhone use it to
 * check the accessory's pair-setup, pair-verify and control channel. */
#ifndef SYNCPLAY_TEST_AIRPLAY_CONTROLLER_H
#define SYNCPLAY_TEST_AIRPLAY_CONTROLLER_H

#include <stddef.h>
#include <stdint.h>

struct airplay_controller {
    uint8_t seed[32], ltpk[32];
    char id[40];
    const char *code;
    uint8_t a[32], big_a[384], salt[16], session_key[64], server_proof[64];
    uint8_t ephemeral_secret[32], ephemeral_public[32], shared[32], verify_key[32];
    uint8_t accessory_ltpk[32];
    char accessory_id[65];
    int accessory_known;
    uint8_t read_key[32], write_key[32];
    uint64_t read_counter, write_counter;
    uint8_t auth_secret[32], auth_public[32];
    /* The event channel (revision 27): keys from the pair-verify secret. */
    uint8_t event_read_key[32], event_write_key[32];
    uint64_t event_read_counter, event_write_counter;
};

/* MFi-SAP /auth-setup, the iPhone's side: the request (version 1 and a
 * fresh X25519 key), then the check of the accessory's answer. The check
 * decrypts the signature (AES-128-CTR), and verifies it as ECDSA P-256 over
 * SHA-256 of the two keys with the key of the certificate in the answer.
 * Returns 0 and points certificate at it. */
size_t controller_auth_setup_m1(struct airplay_controller *c, uint8_t out[33]);
int controller_auth_setup_check(struct airplay_controller *c, const uint8_t *response,
                                size_t size, const uint8_t **certificate,
                                size_t *certificate_size);

/* A deterministic controller from one byte (same key on every run). */
void controller_init(struct airplay_controller *c, uint8_t seed_byte, const char *code);

size_t controller_setup_m1(struct airplay_controller *c, uint8_t *out, size_t capacity);
size_t controller_setup_m3(struct airplay_controller *c, const uint8_t *m2, size_t size,
                           uint8_t *out, size_t capacity);
size_t controller_setup_m5(struct airplay_controller *c, const uint8_t *m4, size_t size,
                           uint8_t *out, size_t capacity);
int controller_setup_m6(struct airplay_controller *c, const uint8_t *m6, size_t size);
size_t controller_verify_m1(struct airplay_controller *c, uint8_t *out, size_t capacity);
size_t controller_verify_m3(struct airplay_controller *c, const uint8_t *m2, size_t size,
                            uint8_t *out, size_t capacity);
int controller_verify_m4(struct airplay_controller *c, const uint8_t *m4, size_t size);

/* The error item of a pairing response, or 0. */
int controller_error(const uint8_t *body, size_t size);

size_t controller_encrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                          uint8_t *out, size_t capacity);
/* The event channel, after pair-verify: the iPhone writes with
 * HKDF(shared, "Events-Salt", "Events-Read-Encryption-Key") and reads with
 * "Events-Write-Encryption-Key" (the accessory's names). Same framing as
 * the control channel. */
void controller_event_keys(struct airplay_controller *c);
size_t controller_event_encrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                                uint8_t *out, size_t capacity);
long controller_event_decrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                              uint8_t *out, size_t capacity, size_t *out_size);
/* The screen stream (revision 28), the iPhone's side, on OpenSSL:
 * HKDF-SHA512(shared, "DataStream-Salt<id>", "DataStream-Output-Encryption-Key")
 * and one message: a 128-byte header (body size u32 LE at 0, opcode at 4,
 * sender time NTP 32.32 LE at 8) and the body, sealed with ChaCha20-Poly1305
 * (nonce: 4 zero bytes and the frame counter LE, AAD the header) for frames
 * (opcode 0), in clear otherwise. Returns the message size, or 0. */
void controller_screen_key(const struct airplay_controller *c, uint64_t connection_id,
                           uint8_t key[32]);
size_t controller_screen_message(const uint8_t key[32], uint64_t counter, unsigned opcode,
                                 uint64_t sender_ntp, const uint8_t *body, size_t size,
                                 uint8_t *out, size_t capacity);
/* Whole frames only; returns bytes of in consumed, or -1. */
long controller_decrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                        uint8_t *out, size_t capacity, size_t *out_size);

#endif
