/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Checks core/airplay-crypto.c against RFC 8439, RFC 7748 and RFC 8032 test
 * vectors, HKDF-SHA512 values computed with Python's hmac module, and
 * random inputs against OpenSSL 3's own ChaCha20-Poly1305, X25519 and
 * Ed25519 (host only; the APIM's OpenSSL 0.9.8m has none of them). */
#include "airplay-crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/evp.h>
#include <openssl/rand.h>

static int failures;

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);          \
            failures++;                                                                        \
        }                                                                                      \
    } while (0)

static size_t hex(uint8_t *out, const char *text)
{
    size_t n = 0;
    unsigned v;

    while (text[0] != '\0' && text[1] != '\0' && sscanf(text, "%2x", &v) == 1) {
        out[n++] = (uint8_t)v;
        text += 2;
    }
    return n;
}

static void test_vectors(void)
{
    uint8_t key[32], nonce[12], out[256], tag[16], expected[256], seed[32], pk[32], sig[64];
    uint8_t scalar[32], u[32];
    size_t n;
    const char *sunscreen =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for "
        "the future, sunscreen would be it.";

    /* RFC 8439 2.5.2 */
    hex(key, "85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b");
    syncplay_poly1305(key, (const uint8_t *)"Cryptographic Forum Research Group", 34, tag);
    hex(expected, "a8061dc1305136c6c22b8baf0c0127a9");
    CHECK(memcmp(tag, expected, 16) == 0);

    /* RFC 8439 2.4.2: only the first and last 16 bytes are quoted here. */
    for (n = 0; n < 32; n++)
        key[n] = (uint8_t)n;
    hex(nonce, "000000000000004a00000000");
    syncplay_chacha20(key, nonce, 1, (const uint8_t *)sunscreen, strlen(sunscreen), out);
    hex(expected, "6e2e359a2568f98041ba0728dd0d6981");
    CHECK(memcmp(out, expected, 16) == 0);
    hex(expected, "5af90bbf74a35be6b40b8eedf2785e42874d");
    CHECK(memcmp(out + strlen(sunscreen) - 18, expected, 18) == 0);

    /* RFC 8439 2.8.2 AEAD: tag only. */
    hex(key, "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
    hex(nonce, "070000004041424344454647");
    hex(expected, "50515253c0c1c2c3c4c5c6c7");
    syncplay_aead_seal(key, nonce, expected, 12, (const uint8_t *)sunscreen, strlen(sunscreen),
                       out, tag);
    hex(expected, "1ae10b594f09e26a7e902ecbd0600691");
    CHECK(memcmp(tag, expected, 16) == 0);
    hex(expected, "d31a8d34648e60db7b86afbc53ef7ec2");
    CHECK(memcmp(out, expected, 16) == 0);

    /* RFC 7748 5.2, first vector, and 6.1 Alice's public key. */
    hex(scalar, "a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4");
    hex(u, "e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c");
    CHECK(syncplay_x25519(out, scalar, u) == 0);
    hex(expected, "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");
    CHECK(memcmp(out, expected, 32) == 0);
    hex(scalar, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    CHECK(syncplay_x25519(out, scalar, NULL) == 0);
    hex(expected, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    CHECK(memcmp(out, expected, 32) == 0);
    memset(u, 0, sizeof(u));
    CHECK(syncplay_x25519(out, scalar, u) == -1); /* low-order point */

    /* RFC 8032 7.1 TEST 1 (empty message). */
    hex(seed, "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    CHECK(syncplay_ed25519_public(pk, seed) == 0);
    hex(expected, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    CHECK(memcmp(pk, expected, 32) == 0);
    CHECK(syncplay_ed25519_sign(sig, seed, pk, NULL, 0) == 0);
    hex(expected, "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    CHECK(memcmp(sig, expected, 64) == 0);
    CHECK(syncplay_ed25519_verify(sig, pk, NULL, 0) == 0);
    sig[10] ^= 1;
    CHECK(syncplay_ed25519_verify(sig, pk, NULL, 0) == -1);
    sig[10] ^= 1;
    sig[63] |= 0xe0; /* S above the group order */
    CHECK(syncplay_ed25519_verify(sig, pk, NULL, 0) == -1);

    /* HKDF-SHA512, values from Python hmac/hashlib. */
    for (n = 0; n < 32; n++)
        key[n] = (uint8_t)n;
    CHECK(syncplay_hkdf_sha512(out, 32, key, 32, "Pair-Setup-Encrypt-Salt",
                               "Pair-Setup-Encrypt-Info") == 0);
    hex(expected, "52890146745a52e57b82b859a7a3679c7f3d40bb295b055a0c8fa8af92a3746d");
    CHECK(memcmp(out, expected, 32) == 0);
    for (n = 0; n < 64; n++)
        expected[n] = (uint8_t)n;
    CHECK(syncplay_hkdf_sha512(out, 100, expected, 64, "Control-Salt",
                               "Control-Read-Encryption-Key") == 0);
    hex(expected, "c2f56f1912e2fc1f6604fd5bccab619272f687345aa4bce1c3c857421bd3b821d1ccc81e3c1dc9c4baed48054b1a5563e187cd948c3919f242334772d21e1b989276d04d8bc405a9f0e494f4a7ee9f7653c920a69736d8377f2d2bc0a6732145c7322fe0");
    CHECK(memcmp(out, expected, 100) == 0);
}

static int openssl_aead(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                        int aad_size, const uint8_t *in, int size, uint8_t *out, uint8_t tag[16])
{
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int len, ok;

    ok = ctx != NULL && EVP_EncryptInit_ex(ctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
         EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
         EVP_EncryptInit_ex(ctx, NULL, NULL, key, nonce) == 1 &&
         (aad_size == 0 || EVP_EncryptUpdate(ctx, NULL, &len, aad, aad_size) == 1) &&
         (size == 0 || EVP_EncryptUpdate(ctx, out, &len, in, size) == 1) &&
         EVP_EncryptFinal_ex(ctx, out + size, &len) == 1 &&
         EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, tag) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok ? 0 : -1;
}

static void test_against_openssl(void)
{
    uint8_t key[32], nonce[12], aad[40], in[700], a[700], b[700], tag_a[16], tag_b[16];
    uint8_t seed[32], pk[32], pk2[32], sig[64], sig2[64], s1[32], s2[32], p1[32], p2[32];
    int round;

    for (round = 0; round < 200; round++) {
        size_t size = (size_t)(round * 37) % sizeof(in), aad_size = (size_t)round % sizeof(aad);
        size_t len;
        EVP_PKEY *key_ed, *key_x, *peer;
        EVP_MD_CTX *md;
        EVP_PKEY_CTX *derive;

        RAND_bytes(key, 32);
        RAND_bytes(nonce, 12);
        RAND_bytes(aad, sizeof(aad));
        RAND_bytes(in, (int)sizeof(in));
        syncplay_aead_seal(key, nonce, aad, aad_size, in, size, a, tag_a);
        CHECK(openssl_aead(key, nonce, aad, (int)aad_size, in, (int)size, b, tag_b) == 0);
        CHECK(memcmp(a, b, size) == 0 && memcmp(tag_a, tag_b, 16) == 0);
        CHECK(syncplay_aead_open(key, nonce, aad, aad_size, a, size, tag_a, b) == 0);
        CHECK(memcmp(b, in, size) == 0);
        tag_a[round % 16] ^= 0x40;
        CHECK(syncplay_aead_open(key, nonce, aad, aad_size, a, size, tag_a, b) == -1);

        /* Ed25519: same public key and signature as OpenSSL, and each
         * verifies the other's. */
        RAND_bytes(seed, 32);
        CHECK(syncplay_ed25519_public(pk, seed) == 0);
        CHECK(syncplay_ed25519_sign(sig, seed, pk, in, size) == 0);
        key_ed = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, 32);
        len = 32;
        CHECK(key_ed != NULL && EVP_PKEY_get_raw_public_key(key_ed, pk2, &len) == 1);
        CHECK(memcmp(pk, pk2, 32) == 0);
        md = EVP_MD_CTX_new();
        len = 64;
        CHECK(EVP_DigestSignInit(md, NULL, NULL, NULL, key_ed) == 1 &&
              EVP_DigestSign(md, sig2, &len, in, size) == 1);
        CHECK(memcmp(sig, sig2, 64) == 0);
        CHECK(syncplay_ed25519_verify(sig2, pk, in, size) == 0);
        in[0] ^= 1;
        CHECK(size == 0 || syncplay_ed25519_verify(sig2, pk, in, size) == -1);
        in[0] ^= 1;
        EVP_MD_CTX_free(md);
        EVP_PKEY_free(key_ed);

        /* X25519 public keys and shared secrets. */
        RAND_bytes(s1, 32);
        RAND_bytes(s2, 32);
        CHECK(syncplay_x25519(p1, s1, NULL) == 0);
        CHECK(syncplay_x25519(p2, s2, NULL) == 0);
        CHECK(syncplay_x25519(a, s1, p2) == 0);
        key_x = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, s2, 32);
        peer = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, p1, 32);
        len = 32;
        CHECK(key_x != NULL && EVP_PKEY_get_raw_public_key(key_x, pk2, &len) == 1 &&
              memcmp(pk2, p2, 32) == 0);
        derive = EVP_PKEY_CTX_new(key_x, NULL);
        len = 32;
        CHECK(derive != NULL && EVP_PKEY_derive_init(derive) == 1 &&
              EVP_PKEY_derive_set_peer(derive, peer) == 1 &&
              EVP_PKEY_derive(derive, b, &len) == 1 && len == 32);
        CHECK(memcmp(a, b, 32) == 0);
        EVP_PKEY_CTX_free(derive);
        EVP_PKEY_free(peer);
        EVP_PKEY_free(key_x);
    }
}

int main(void)
{
    test_vectors();
    test_against_openssl();
    if (failures != 0) {
        fprintf(stderr, "%d AirPlay crypto checks failed\n", failures);
        return 1;
    }
    printf("AirPlay crypto fixture passed RFC 8439, RFC 7748, RFC 8032 and HKDF vectors and 200 "
           "random rounds against OpenSSL 3.\n");
    return 0;
}
