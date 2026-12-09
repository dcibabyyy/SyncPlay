#include "accessory-auth.h"
#include "local-identity-provider.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <openssl/evp.h>
#include <openssl/pkcs7.h>
#include <openssl/x509.h>

static X509 *make_certificate(EVP_PKEY *key)
{
    X509 *certificate = X509_new();
    X509_NAME *name;

    assert(certificate != NULL);
    assert(ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1) == 1);
    assert(X509_gmtime_adj(X509_getm_notBefore(certificate), 0) != NULL);
    assert(X509_gmtime_adj(X509_getm_notAfter(certificate), 60) != NULL);
    name = X509_get_subject_name(certificate);
    assert(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
        (const unsigned char *)"SyncPlay identity fixture", -1, -1, 0) == 1);
    assert(X509_set_issuer_name(certificate, name) == 1);
    assert(X509_set_pubkey(certificate, key) == 1);
    assert(X509_sign(certificate, key, EVP_sha256()) > 0);
    return certificate;
}

/* Encode one unsigned big-endian value as a DER INTEGER (minimal, positive).
 * Returns the number of bytes written to out (at most length + 3). */
static size_t der_integer(const unsigned char *value, size_t length,
                          unsigned char *out)
{
    size_t start = 0;

    while (start + 1 < length && value[start] == 0x00 &&
           (value[start + 1] & 0x80u) == 0) {
        start++;
    }
    out[0] = 0x02;
    if (value[start] & 0x80u) {
        out[1] = (unsigned char)(length - start + 1);
        out[2] = 0x00;
        memcpy(out + 3, value + start, length - start);
        return length - start + 3;
    }
    out[1] = (unsigned char)(length - start);
    memcpy(out + 2, value + start, length - start);
    return length - start + 2;
}

/* Encode a 64-byte r||s signature as a DER ECDSA-Sig-Value so OpenSSL's
 * EVP_PKEY_verify (which only accepts DER) can check the provider output.
 * Returns the encoded length, at most 72 bytes. */
static size_t raw_to_der(const unsigned char *raw, unsigned char *der)
{
    size_t r_size = der_integer(raw, 32, der + 2);
    size_t s_size = der_integer(raw + 32, 32, der + 2 + r_size);

    der[0] = 0x30;
    der[1] = (unsigned char)(r_size + s_size);
    return 2 + r_size + s_size;
}

int main(void)
{
    struct syncplay_auth_provider provider = { NULL, NULL };
    struct syncplay_auth_provider failed = { NULL, NULL };
    uint8_t certificate[1024], signature[128], der[72];
    size_t certificate_size, signature_size, der_size;
    static const uint8_t digest[32] = {
        0x08, 0x0f, 0x16, 0x1d, 0x24, 0x2b, 0x32, 0x39,
        0x40, 0x47, 0x4e, 0x55, 0x5c, 0x63, 0x6a, 0x71,
        0x78, 0x7f, 0x86, 0x8d, 0x94, 0x9b, 0xa2, 0xa9,
        0xb0, 0xb7, 0xbe, 0xc5, 0xcc, 0xd3, 0xda, 0xe1
    };
    unsigned char tampered[32];
    EVP_PKEY *key = EVP_EC_gen("prime256v1");
    PKCS8_PRIV_KEY_INFO *pkcs8;
    PKCS7 *bundle = PKCS7_new();
    unsigned char *key_der = NULL;
    unsigned char *certificate_der = NULL;
    int key_size, bundle_size;
    X509 *leaf;
    EVP_PKEY *public_key;
    EVP_PKEY_CTX *verifier;

    assert(key != NULL && bundle != NULL);
    leaf = make_certificate(key);
    pkcs8 = EVP_PKEY2PKCS8(key);
    assert(pkcs8 != NULL);
    key_size = i2d_PKCS8_PRIV_KEY_INFO(pkcs8, &key_der);
    PKCS8_PRIV_KEY_INFO_free(pkcs8);
    assert(key_size > 1);
    assert(PKCS7_set_type(bundle, NID_pkcs7_signed) == 1);
    assert(PKCS7_content_new(bundle, NID_pkcs7_data) == 1);
    assert(PKCS7_add_certificate(bundle, leaf) == 1);
    bundle_size = i2d_PKCS7(bundle, &certificate_der);
    assert(bundle_size > 0);

    assert(syncplay_local_identity_provider_init(
        &provider, key_der, (size_t)key_size,
        certificate_der, (size_t)bundle_size) == 0);

    /* READ_CERTIFICATE returns the whole PKCS#7 blob, byte for byte. */
    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_READ_CERTIFICATE,
        NULL, 0, certificate, sizeof(certificate), &certificate_size) ==
        SYNCPLAY_AUTH_OK);
    assert(certificate_size == (size_t)bundle_size);
    assert(memcmp(certificate, certificate_der, certificate_size) == 0);

    public_key = X509_get_pubkey(leaf);
    assert(public_key != NULL);

    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE,
        digest, sizeof(digest), signature, sizeof(signature),
        &signature_size) == SYNCPLAY_AUTH_OK);
    assert(signature_size == 64);
    der_size = raw_to_der(signature, der);
    assert(der_size >= 8 && der_size <= 72);
    /* Verify against the raw digest independently of the signing operation. */
    verifier = EVP_PKEY_CTX_new(public_key, NULL);
    assert(verifier != NULL);
    assert(EVP_PKEY_verify_init(verifier) > 0);
    assert(EVP_PKEY_CTX_set_signature_md(verifier, EVP_sha256()) > 0);
    assert(EVP_PKEY_verify(verifier, der, der_size, digest, sizeof(digest)) == 1);
    memcpy(tampered, digest, sizeof(digest));
    tampered[0] ^= 1;
    assert(EVP_PKEY_verify(verifier, der, der_size, tampered, sizeof(tampered)) == 0);
    EVP_PKEY_CTX_free(verifier);

    /* Wrong challenge length is a provider failure, not a valid response. */
    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE,
        digest, 31, signature, sizeof(signature), &signature_size) ==
        SYNCPLAY_AUTH_PROVIDER_FAILED);
    assert(signature_size == 0);
    /* Response buffers too small for the signature or certificate fail. */
    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE,
        digest, sizeof(digest), signature, 32, &signature_size) ==
        SYNCPLAY_AUTH_PROVIDER_FAILED);
    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_READ_CERTIFICATE,
        NULL, 0, certificate, 1, &certificate_size) ==
        SYNCPLAY_AUTH_PROVIDER_FAILED);
    /* The portable boundary still reports a missing provider. */
    assert(syncplay_auth_request(NULL, SYNCPLAY_AUTH_SIGN_CHALLENGE,
        digest, sizeof(digest), signature, sizeof(signature),
        &signature_size) == SYNCPLAY_AUTH_UNAVAILABLE);

    /* Reject broken identity material. */
    assert(syncplay_local_identity_provider_init(
        &failed, key_der, (size_t)key_size - 1,
        certificate_der, (size_t)bundle_size) == -1);
    assert(syncplay_local_identity_provider_init(
        &failed, key_der, (size_t)key_size, NULL, 0) == -1);

    syncplay_local_identity_provider_destroy(&provider);
    syncplay_local_identity_provider_destroy(&failed);
    EVP_PKEY_free(public_key);
    OPENSSL_clear_free(key_der, (size_t)key_size);
    OPENSSL_free(certificate_der);
    PKCS7_free(bundle);
    X509_free(leaf);
    EVP_PKEY_free(key);
    puts("Local identity fixture passed with a synthetic P-256 key and certificate.");
    return 0;
}
