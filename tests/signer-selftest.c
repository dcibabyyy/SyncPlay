/* Synthetic signer self-test for the local identity provider.
 *
 * It uses only OpenSSL calls that exist in both 0.9.8 and 3.x, so the same
 * source runs as a host fixture and as a QNX 6.5 ARMv7 executable linked
 * against the SDK's static libcrypto. Every key is generated in memory for this
 * run and discarded. The test never reads identity files.
 *
 * Output is one key=value line per check and a final result line. The exit
 * status is zero only when every check passes. */
#define _POSIX_C_SOURCE 199309L

#include "accessory-auth.h"
#include "local-identity-provider.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/opensslv.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

enum { SIGNING_ROUNDS = 20 };

static int failures;

static void check(const char *name, int passed)
{
    printf("%s=%s\n", name, passed ? "passed" : "failed");
    if (!passed) {
        failures++;
    }
}

static int verify_raw(EC_KEY *key, const unsigned char *digest,
                      const unsigned char *raw)
{
    ECDSA_SIG *signature = ECDSA_SIG_new();
    BIGNUM *r = BN_bin2bn(raw, 32, NULL);
    BIGNUM *s = BN_bin2bn(raw + 32, 32, NULL);
    int verified = -1;

    if (signature == NULL || r == NULL || s == NULL) {
        BN_free(r);
        BN_free(s);
        ECDSA_SIG_free(signature);
        return -1;
    }
#if OPENSSL_VERSION_NUMBER < 0x10100000L
    BN_free(signature->r);
    BN_free(signature->s);
    signature->r = r;
    signature->s = s;
#else
    if (ECDSA_SIG_set0(signature, r, s) != 1) {
        BN_free(r);
        BN_free(s);
        ECDSA_SIG_free(signature);
        return -1;
    }
#endif
    verified = ECDSA_do_verify(digest, 32, signature, key);
    ECDSA_SIG_free(signature);
    return verified;
}

static long elapsed_microseconds(const struct timespec *start,
                                 const struct timespec *end)
{
    return (long)(end->tv_sec - start->tv_sec) * 1000000L +
           (end->tv_nsec - start->tv_nsec) / 1000L;
}

int main(void)
{
    static const unsigned char certificate_bytes[] = {
        0x30, 0x03, 0x02, 0x01, 0x00
    };
    static const unsigned char digest[32] = {
        0x08, 0x0f, 0x16, 0x1d, 0x24, 0x2b, 0x32, 0x39,
        0x40, 0x47, 0x4e, 0x55, 0x5c, 0x63, 0x6a, 0x71,
        0x78, 0x7f, 0x86, 0x8d, 0x94, 0x9b, 0xa2, 0xa9,
        0xb0, 0xb7, 0xbe, 0xc5, 0xcc, 0xd3, 0xda, 0xe1
    };
    struct syncplay_auth_provider provider = { NULL, NULL };
    struct syncplay_auth_provider rejected = { NULL, NULL };
    unsigned char signature[64], other[64], tampered[32], certificate[16];
    unsigned char *key_der = NULL;
    unsigned char *cursor;
    unsigned char *padded = NULL;
    size_t written = 0;
    int key_size = 0;
    int round, generated, initialized, signed_all = 1;
    long total_microseconds = 0;
    struct timespec start, end;
    EC_KEY *ec_key = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EVP_PKEY *key = EVP_PKEY_new();
    PKCS8_PRIV_KEY_INFO *pkcs8 = NULL;

    printf("SyncPlay signer self-test started.\n");
    printf("openssl_headers=%s\n", OPENSSL_VERSION_TEXT);
    printf("rand_status=%d\n", RAND_status());

    generated = ec_key != NULL && key != NULL;
    if (generated) {
        /* Match the named-curve encoding of a real P-256 identity. 0.9.8
         * otherwise writes explicit curve parameters. */
        EC_KEY_set_asn1_flag(ec_key, OPENSSL_EC_NAMED_CURVE);
        generated = EC_KEY_generate_key(ec_key) == 1 &&
                    EVP_PKEY_set1_EC_KEY(key, ec_key) == 1;
    }
    if (generated) {
        pkcs8 = EVP_PKEY2PKCS8(key);
        generated = pkcs8 != NULL;
    }
    if (generated) {
        key_size = i2d_PKCS8_PRIV_KEY_INFO(pkcs8, NULL);
        key_der = key_size > 0 ? OPENSSL_malloc((size_t)key_size + 1) : NULL;
        cursor = key_der;
        generated = key_der != NULL &&
                    i2d_PKCS8_PRIV_KEY_INFO(pkcs8, &cursor) == key_size;
    }
    check("synthetic_key", generated);
    if (!generated) {
        goto done;
    }

    initialized = syncplay_local_identity_provider_init(
        &provider, key_der, (size_t)key_size,
        certificate_bytes, sizeof(certificate_bytes)) == 0;
    check("provider_init", initialized);
    if (!initialized) {
        goto done;
    }

    check("certificate_copy",
          syncplay_auth_request(&provider, SYNCPLAY_AUTH_READ_CERTIFICATE, NULL, 0,
              certificate, sizeof(certificate), &written) == SYNCPLAY_AUTH_OK &&
          written == sizeof(certificate_bytes) &&
          memcmp(certificate, certificate_bytes, written) == 0);

    for (round = 0; round < SIGNING_ROUNDS; round++) {
        int ok;

        clock_gettime(CLOCK_MONOTONIC, &start);
        ok = syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE,
                 digest, sizeof(digest), signature, sizeof(signature), &written) ==
             SYNCPLAY_AUTH_OK && written == 64;
        clock_gettime(CLOCK_MONOTONIC, &end);
        total_microseconds += elapsed_microseconds(&start, &end);
        if (!ok || verify_raw(ec_key, digest, signature) != 1) {
            signed_all = 0;
            break;
        }
    }
    check("sign_verify_rounds", signed_all);
    if (signed_all) {
        printf("sign_average_us=%ld\n", total_microseconds / SIGNING_ROUNDS);
    }

    memcpy(tampered, digest, sizeof(digest));
    tampered[0] ^= 1;
    check("tampered_digest_rejected", verify_raw(ec_key, tampered, signature) == 0);

    check("nonce_varies",
          syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE,
              digest, sizeof(digest), other, sizeof(other), &written) ==
              SYNCPLAY_AUTH_OK &&
          memcmp(other, signature, sizeof(signature)) != 0);

    check("short_digest_rejected",
          syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE,
              digest, 31, signature, sizeof(signature), &written) ==
              SYNCPLAY_AUTH_PROVIDER_FAILED && written == 0);

    check("small_buffer_rejected",
          syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE,
              digest, sizeof(digest), signature, 32, &written) ==
              SYNCPLAY_AUTH_PROVIDER_FAILED && written == 0);

    check("truncated_key_rejected",
          syncplay_local_identity_provider_init(&rejected, key_der,
              (size_t)key_size - 1, certificate_bytes, sizeof(certificate_bytes)) == -1);

    padded = OPENSSL_malloc((size_t)key_size + 1);
    if (padded != NULL) {
        memcpy(padded, key_der, (size_t)key_size);
        padded[key_size] = 0;
    }
    check("trailing_byte_rejected",
          padded != NULL &&
          syncplay_local_identity_provider_init(&rejected, padded,
              (size_t)key_size + 1, certificate_bytes, sizeof(certificate_bytes)) == -1);

    check("garbage_key_rejected",
          syncplay_local_identity_provider_init(&rejected, certificate_bytes,
              sizeof(certificate_bytes), certificate_bytes, sizeof(certificate_bytes)) == -1);

done:
    syncplay_local_identity_provider_destroy(&provider);
    syncplay_local_identity_provider_destroy(&rejected);
    if (padded != NULL) {
        OPENSSL_cleanse(padded, (size_t)key_size + 1);
        OPENSSL_free(padded);
    }
    if (key_der != NULL) {
        OPENSSL_cleanse(key_der, (size_t)key_size);
        OPENSSL_free(key_der);
    }
    PKCS8_PRIV_KEY_INFO_free(pkcs8);
    EVP_PKEY_free(key);
    EC_KEY_free(ec_key);
    printf("result=%s\n", failures == 0 ? "passed" : "failed");
    return failures == 0 ? 0 : 1;
}
