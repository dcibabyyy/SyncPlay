#include "local-identity-provider.h"

#include <stdlib.h>
#include <string.h>

#include <openssl/evp.h>
#include <openssl/opensslv.h>
#include <openssl/x509.h>

/* OpenSSL before 1.0.0, including the 0.9.8m library in the QNX 6.5 SDK, has
 * no EVP_PKEY_sign and its d2i_AutoPrivateKey does not accept PKCS#8. The
 * legacy path uses PKCS8_PRIV_KEY_INFO and ECDSA_do_sign instead. Host tests
 * can force it with SYNCPLAY_OPENSSL_LEGACY_ECDSA to exercise the same code
 * against a current OpenSSL. */
#if OPENSSL_VERSION_NUMBER < 0x10000000L || defined(SYNCPLAY_OPENSSL_LEGACY_ECDSA)
#define SYNCPLAY_LEGACY_ECDSA 1
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#endif

struct syncplay_local_identity {
    EVP_PKEY *key;
    unsigned char *certificate;
    size_t certificate_size;
};

#ifdef SYNCPLAY_LEGACY_ECDSA

/* Write a nonnegative big number as a right-aligned 32-byte field. */
static int write_scalar(const BIGNUM *value, unsigned char *out)
{
    int size = BN_num_bytes(value);

    if (size < 0 || size > 32) {
        return -1;
    }
    memset(out, 0, 32);
    return BN_bn2bin(value, out + 32 - size) == size ? 0 : -1;
}

/* ECDSA_do_sign takes the precomputed digest. Writes 64 raw bytes. */
static int sign_raw(EVP_PKEY *key, const unsigned char *digest,
                    unsigned char *response, size_t capacity)
{
    EC_KEY *ec_key;
    ECDSA_SIG *signature = NULL;
    const BIGNUM *r = NULL;
    const BIGNUM *s = NULL;
    int result = -1;

    if (capacity < 64) {
        return -1;
    }
    ec_key = EVP_PKEY_get1_EC_KEY(key);
    if (ec_key != NULL) {
        signature = ECDSA_do_sign(digest, 32, ec_key);
    }
    if (signature != NULL) {
#if OPENSSL_VERSION_NUMBER < 0x10100000L
        r = signature->r;
        s = signature->s;
#else
        ECDSA_SIG_get0(signature, &r, &s);
#endif
        if (r != NULL && s != NULL && write_scalar(r, response) == 0 &&
            write_scalar(s, response + 32) == 0) {
            result = 0;
        }
        ECDSA_SIG_free(signature);
    }
    EC_KEY_free(ec_key);
    if (result != 0) {
        memset(response, 0, 64);
    }
    return result;
}

static EVP_PKEY *load_key(const unsigned char *der, size_t der_size)
{
    const unsigned char *cursor = der;
    PKCS8_PRIV_KEY_INFO *info;
    EVP_PKEY *key = NULL;

    info = d2i_PKCS8_PRIV_KEY_INFO(NULL, &cursor, (long)der_size);
    if (info == NULL) {
        return NULL;
    }
    if (cursor == der + der_size) {
        key = EVP_PKCS82PKEY(info);
    }
    PKCS8_PRIV_KEY_INFO_free(info);
    return key;
}

static int is_ec_key(EVP_PKEY *key)
{
#if OPENSSL_VERSION_NUMBER < 0x10000000L
    return EVP_PKEY_type(key->type) == EVP_PKEY_EC;
#else
    return EVP_PKEY_base_id(key) == EVP_PKEY_EC;
#endif
}

#else

/* Parse one DER INTEGER as a right-aligned unsigned 256-bit value.
 * Accepts the optional 0x00 sign padding (33-byte form); rejects negative
 * values, zero lengths, overlong lengths and non-minimal padding. */
static int read_integer(const unsigned char *der, size_t *i, size_t der_size,
                        unsigned char *out)
{
    size_t j;
    unsigned int value_length;

    if (*i >= der_size || der[(*i)++] != 0x02) {
        return -1;
    }
    if (*i >= der_size) {
        return -1;
    }
    if (der[*i] < 0x80) {
        value_length = der[(*i)++];
    } else if (der[*i] == 0x81) {
        (*i)++;
        if (*i >= der_size) {
            return -1;
        }
        value_length = der[(*i)++];
    } else {
        return -1;
    }
    if (value_length == 0 || value_length > 33 || *i + value_length > der_size) {
        return -1;
    }
    if (value_length == 33) {
        if (der[*i] != 0x00) {
            return -1;
        }
        (*i)++;
        value_length = 32;
    } else if ((der[*i] & 0x80u) != 0) {
        return -1;
    }
    memset(out, 0, 32);
    for (j = 0; j < value_length; j++) {
        out[32 - value_length + j] = der[(*i)++];
    }
    return 0;
}

/* Convert a DER ECDSA-Sig-Value (SEQUENCE { INTEGER r, INTEGER s }) into the
 * 64-byte r||s form the iAP2 MFi response uses. */
static int der_to_raw(const unsigned char *der, size_t der_size,
                      unsigned char *raw)
{
    size_t i = 0;
    unsigned int content_length;

    if (der_size < 8 || der[0] != 0x30) {
        return -1;
    }
    i = 1;
    if (der[i] < 0x80) {
        content_length = der[i++];
    } else if (der[i] == 0x81 && i + 1 < der_size) {
        content_length = der[i + 1];
        i += 2;
    } else {
        return -1;
    }
    if (content_length != der_size - i) {
        return -1;
    }
    if (read_integer(der, &i, der_size, raw) != 0) {
        return -1;
    }
    if (read_integer(der, &i, der_size, raw + 32) != 0) {
        return -1;
    }
    return i == der_size ? 0 : -1;
}

/* EVP_PKEY_sign takes the precomputed digest. Writes 64 raw bytes. */
static int sign_raw(EVP_PKEY *key, const unsigned char *digest,
                    unsigned char *response, size_t capacity)
{
    EVP_PKEY_CTX *context;
    unsigned char der[72];
    size_t der_size = sizeof(der);
    int signed_digest;

    if (capacity < 64) {
        return -1;
    }
    context = EVP_PKEY_CTX_new(key, NULL);
    if (context == NULL) {
        return -1;
    }
    signed_digest = EVP_PKEY_sign_init(context) > 0 &&
                    EVP_PKEY_CTX_set_signature_md(context, EVP_sha256()) > 0 &&
                    EVP_PKEY_sign(context, der, &der_size, digest, 32) > 0;
    EVP_PKEY_CTX_free(context);
    return signed_digest ? der_to_raw(der, der_size, response) : -1;
}

static EVP_PKEY *load_key(const unsigned char *der, size_t der_size)
{
    const unsigned char *cursor = der;
    EVP_PKEY *key = d2i_AutoPrivateKey(NULL, &cursor, (long)der_size);

    if (key != NULL && cursor != der + der_size) {
        EVP_PKEY_free(key);
        key = NULL;
    }
    return key;
}

static int is_ec_key(EVP_PKEY *key)
{
    return EVP_PKEY_base_id(key) == EVP_PKEY_EC;
}

#endif

static int identity_respond(void *context, enum syncplay_auth_operation operation,
                            const uint8_t *challenge, size_t challenge_size,
                            uint8_t *response, size_t capacity, size_t *written)
{
    struct syncplay_local_identity *identity = context;

    if (operation == SYNCPLAY_AUTH_READ_CERTIFICATE) {
        if (capacity < identity->certificate_size) {
            return -1;
        }
        memcpy(response, identity->certificate, identity->certificate_size);
        *written = identity->certificate_size;
        return 0;
    }
    if (operation == SYNCPLAY_AUTH_SIGN_CHALLENGE) {
        if (challenge_size != 32) {
            return -1;
        }
        if (sign_raw(identity->key, challenge, response, capacity) != 0) {
            return -1;
        }
        *written = 64;
        return 0;
    }
    return -1;
}

int syncplay_local_identity_provider_init(
    struct syncplay_auth_provider *provider,
    const unsigned char *private_key_pkcs8, size_t private_key_pkcs8_size,
    const unsigned char *certificate_p7b, size_t certificate_p7b_size)
{
    struct syncplay_local_identity *identity;

    if (provider == NULL || private_key_pkcs8 == NULL || private_key_pkcs8_size == 0 ||
        certificate_p7b == NULL || certificate_p7b_size == 0) {
        return -1;
    }
    identity = calloc(1, sizeof(*identity));
    if (identity == NULL) {
        return -1;
    }
    identity->key = load_key(private_key_pkcs8, private_key_pkcs8_size);
    if (identity->key == NULL || !is_ec_key(identity->key)) {
        goto fail;
    }
    identity->certificate = malloc(certificate_p7b_size);
    if (identity->certificate == NULL) {
        goto fail;
    }
    memcpy(identity->certificate, certificate_p7b, certificate_p7b_size);
    identity->certificate_size = certificate_p7b_size;

    provider->context = identity;
    provider->respond = identity_respond;
    return 0;

fail:
    EVP_PKEY_free(identity->key);
    free(identity->certificate);
    free(identity);
    provider->context = NULL;
    provider->respond = NULL;
    return -1;
}

void syncplay_local_identity_provider_destroy(
    struct syncplay_auth_provider *provider)
{
    struct syncplay_local_identity *identity;

    if (provider == NULL || provider->context == NULL) {
        return;
    }
    identity = provider->context;
    EVP_PKEY_free(identity->key);
    if (identity->certificate != NULL) {
        memset(identity->certificate, 0, identity->certificate_size);
        free(identity->certificate);
    }
    free(identity);
    provider->context = NULL;
    provider->respond = NULL;
}
