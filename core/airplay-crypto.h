/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The primitives AirPlay pairing needs and the QNX SDK's OpenSSL 0.9.8m
 * lacks: ChaCha20-Poly1305 (RFC 8439), X25519 (RFC 7748) and Ed25519
 * (RFC 8032), plus HKDF-SHA512 (RFC 5869). SHA-512 comes from OpenSSL's
 * EVP interface, which 0.9.8m and 3.x share.
 *
 * Written for SyncPlay from the RFCs, 2026. The field arithmetic modulo
 * 2^255-19 (sixteen 16-bit limbs) and the scalar reduction modulo the group
 * order follow the layout of TweetNaCl (Bernstein, Janssen, Lange, Schwabe,
 * Dempsky, Smetsers; public domain), see THIRD_PARTY_NOTICES.md.
 * Not constant-time beyond the conditional swaps; it runs on the head unit
 * for pairing only. */
#ifndef SYNCPLAY_AIRPLAY_CRYPTO_H
#define SYNCPLAY_AIRPLAY_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

/* RFC 8439 2.8: ciphertext is written to out (same size as the input) and
 * the 16-byte tag to tag. open returns 0, or -1 when the tag is wrong (out
 * is then cleared). out may equal in. */
void syncplay_aead_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                        size_t aad_size, const uint8_t *in, size_t size, uint8_t *out,
                        uint8_t tag[16]);
int syncplay_aead_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                       size_t aad_size, const uint8_t *in, size_t size, const uint8_t tag[16],
                       uint8_t *out);

/* RFC 8439 2.4 keystream XOR, starting at block counter. */
void syncplay_chacha20(const uint8_t key[32], const uint8_t nonce[12], uint32_t counter,
                       const uint8_t *in, size_t size, uint8_t *out);
/* RFC 8439 2.5. */
void syncplay_poly1305(const uint8_t key[32], const uint8_t *message, size_t size,
                       uint8_t tag[16]);

/* RFC 7748 X25519; base is NULL for the base point 9. Returns -1 when the
 * result is all zero (a low-order peer key). */
int syncplay_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t *base);

/* RFC 8032 Ed25519 from a 32-byte seed. */
int syncplay_ed25519_public(uint8_t public_key[32], const uint8_t seed[32]);
int syncplay_ed25519_sign(uint8_t signature[64], const uint8_t seed[32],
                          const uint8_t public_key[32], const uint8_t *message, size_t size);
/* Returns 0 for a valid signature. */
int syncplay_ed25519_verify(const uint8_t signature[64], const uint8_t public_key[32],
                            const uint8_t *message, size_t size);

/* SHA-512 over parts (NULL-terminated list of pointer/size pairs is awkward
 * in C, so up to four parts; unused ones have size 0). Returns 0. */
int syncplay_sha512(uint8_t digest[64], const uint8_t *a, size_t a_size, const uint8_t *b,
                    size_t b_size, const uint8_t *c, size_t c_size, const uint8_t *d,
                    size_t d_size);
/* RFC 5869 with SHA-512; size at most 255 * 64. Returns 0. */
int syncplay_hkdf_sha512(uint8_t *out, size_t size, const uint8_t *key, size_t key_size,
                         const char *salt, const char *info);

/* Compare without early exit: 0 when equal. */
int syncplay_crypto_differ(const uint8_t *a, const uint8_t *b, size_t size);

#endif
