#include "accessory-auth.h"

#include <assert.h>
#include <stdio.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

struct fixture_identity {
    EVP_PKEY *key;
    X509 *certificate;
};

/* This test certificate is self-signed and has no Apple trust chain. */
static X509 *make_certificate(EVP_PKEY *key)
{
    X509 *certificate = X509_new();
    X509_NAME *name;

    assert(certificate != NULL);
    assert(ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1) == 1);
    assert(X509_gmtime_adj(X509_getm_notBefore(certificate), 0) != NULL);
    assert(X509_gmtime_adj(X509_getm_notAfter(certificate), 60) != NULL);
    name = X509_get_subject_name(certificate);
    assert(name != NULL);
    assert(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
        (const unsigned char *)"SyncPlay local fixture", -1, -1, 0) == 1);
    assert(X509_set_issuer_name(certificate, name) == 1);
    assert(X509_set_pubkey(certificate, key) == 1);
    assert(X509_sign(certificate, key, EVP_sha256()) > 0);
    return certificate;
}

static int fixture_respond(void *context, enum syncplay_auth_operation operation,
                           const uint8_t *challenge, size_t challenge_size,
                           uint8_t *response, size_t capacity, size_t *written)
{
    struct fixture_identity *identity = context;
    EVP_PKEY_CTX *signature;
    int ok;

    if (operation == SYNCPLAY_AUTH_READ_CERTIFICATE) {
        int size = i2d_X509(identity->certificate, NULL);
        if (size <= 0 || (size_t)size > capacity ||
            i2d_X509(identity->certificate, &response) != size) {
            return -1;
        }
        *written = (size_t)size;
        return 0;
    }

    signature = EVP_PKEY_CTX_new(identity->key, NULL);
    if (signature == NULL) {
        return -1;
    }
    *written = capacity;
    ok = EVP_PKEY_sign_init(signature) > 0 &&
         EVP_PKEY_CTX_set_signature_md(signature, EVP_sha256()) > 0 &&
         EVP_PKEY_sign(signature, response, written, challenge, challenge_size) > 0;
    EVP_PKEY_CTX_free(signature);
    return ok ? 0 : -1;
}

static int oversized_response(void *context, enum syncplay_auth_operation operation,
                              const uint8_t *challenge, size_t challenge_size,
                              uint8_t *response, size_t capacity, size_t *written)
{
    (void)context;
    (void)operation;
    (void)challenge;
    (void)challenge_size;
    (void)response;
    *written = capacity + 1;
    return 0;
}

int main(void)
{
    static const uint8_t fixture_message[] = "SyncPlay synthetic challenge";
    struct fixture_identity identity = { NULL, NULL };
    struct syncplay_auth_provider provider = { &identity, fixture_respond };
    const struct syncplay_auth_provider malformed = { NULL, oversized_response };
    uint8_t certificate[1024], signature[128], digest[EVP_MAX_MD_SIZE];
    const uint8_t *next = certificate;
    size_t certificate_size, signature_size;
    unsigned int digest_size;
    EVP_PKEY_CTX *verifier;
    EVP_PKEY *public_key;
    X509 *parsed;

    identity.key = EVP_EC_gen("prime256v1");
    assert(identity.key != NULL);
    identity.certificate = make_certificate(identity.key);
    assert(EVP_Digest(fixture_message, sizeof(fixture_message) - 1, digest,
                      &digest_size, EVP_sha256(), NULL) == 1);

    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_READ_CERTIFICATE,
        NULL, 0, certificate, sizeof(certificate), &certificate_size) == SYNCPLAY_AUTH_OK);
    parsed = d2i_X509(NULL, &next, (long)certificate_size);
    assert(parsed != NULL && next == certificate + certificate_size);
    public_key = X509_get_pubkey(parsed);
    assert(public_key != NULL && X509_verify(parsed, public_key) == 1);
    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE, digest,
        digest_size, signature, sizeof(signature), &signature_size) == SYNCPLAY_AUTH_OK);

    verifier = EVP_PKEY_CTX_new(public_key, NULL);
    assert(verifier != NULL && EVP_PKEY_verify_init(verifier) > 0);
    assert(EVP_PKEY_CTX_set_signature_md(verifier, EVP_sha256()) > 0);
    assert(EVP_PKEY_verify(verifier, signature, signature_size, digest, digest_size) == 1);
    digest[0] ^= 1;
    assert(EVP_PKEY_verify(verifier, signature, signature_size, digest, digest_size) == 0);

    assert(syncplay_auth_request(NULL, SYNCPLAY_AUTH_SIGN_CHALLENGE, digest,
        digest_size, signature, sizeof(signature), &signature_size) == SYNCPLAY_AUTH_UNAVAILABLE);
    assert(signature_size == 0);
    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_SIGN_CHALLENGE, NULL, 0,
        signature, sizeof(signature), &signature_size) == SYNCPLAY_AUTH_INVALID_REQUEST);
    assert(signature_size == 0);
    assert(syncplay_auth_request(&provider, SYNCPLAY_AUTH_READ_CERTIFICATE, NULL, 0,
        certificate, 1, &certificate_size) == SYNCPLAY_AUTH_PROVIDER_FAILED);
    assert(certificate_size == 0);
    assert(syncplay_auth_request(&malformed, SYNCPLAY_AUTH_READ_CERTIFICATE, NULL, 0,
        certificate, sizeof(certificate), &certificate_size) == SYNCPLAY_AUTH_INVALID_RESPONSE);
    assert(certificate_size == 0);

    EVP_PKEY_CTX_free(verifier);
    EVP_PKEY_free(public_key);
    X509_free(parsed);
    X509_free(identity.certificate);
    EVP_PKEY_free(identity.key);
    puts("Synthetic certificate and signature passed; tampering and invalid provider calls were rejected.");
    return 0;
}
