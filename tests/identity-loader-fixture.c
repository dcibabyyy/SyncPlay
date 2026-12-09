/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Synthetic checks for core/identity-loader.c. Every key and certificate is
 * generated here in a temporary directory and deleted at the end; no real
 * identity is involved and nothing secret is printed. */
#define _POSIX_C_SOURCE 200809L

#include "identity-loader.h"
#include "local-identity-provider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pkcs7.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

static int failures;

#define CHECK(condition)                                                             \
    do {                                                                             \
        if (!(condition)) {                                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

static char base[256];

static EVP_PKEY *make_key(int rsa)
{
    EVP_PKEY_CTX *context = EVP_PKEY_CTX_new_id(rsa ? EVP_PKEY_RSA : EVP_PKEY_EC, NULL);
    EVP_PKEY *key = NULL;

    if (context != NULL && EVP_PKEY_keygen_init(context) == 1 &&
        (rsa ? EVP_PKEY_CTX_set_rsa_keygen_bits(context, 2048)
             : EVP_PKEY_CTX_set_ec_paramgen_curve_nid(context, NID_X9_62_prime256v1)) == 1)
        (void)EVP_PKEY_keygen(context, &key);
    EVP_PKEY_CTX_free(context);
    return key;
}

static void write_bytes(const char *name, const unsigned char *bytes, size_t size)
{
    char path[512];
    FILE *file;

    snprintf(path, sizeof(path), "%s/%s", base, name);
    file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file != NULL) {
        CHECK(fwrite(bytes, 1, size, file) == size);
        fclose(file);
    }
}

static void write_key(const char *name, EVP_PKEY *key)
{
    PKCS8_PRIV_KEY_INFO *info = EVP_PKEY2PKCS8(key);
    unsigned char *der = NULL;
    int size = info != NULL ? i2d_PKCS8_PRIV_KEY_INFO(info, &der) : 0;

    CHECK(size > 0);
    if (size > 0)
        write_bytes(name, der, (size_t)size);
    OPENSSL_free(der);
    PKCS8_PRIV_KEY_INFO_free(info);
}

/* A certificates-only PKCS#7 SignedData around a self-signed certificate. */
static void write_certificate(const char *name, EVP_PKEY *key)
{
    X509 *certificate = X509_new();
    X509_NAME *subject = X509_NAME_new();
    PKCS7 *container = PKCS7_new();
    unsigned char *der = NULL;
    int size = 0;

    if (certificate != NULL && subject != NULL && container != NULL &&
        X509_set_version(certificate, 2) == 1 &&
        X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
                                   (const unsigned char *)"Synthetic accessory", -1, -1, 0) == 1 &&
        X509_set_subject_name(certificate, subject) == 1 &&
        X509_set_issuer_name(certificate, subject) == 1 &&
        X509_gmtime_adj(X509_getm_notBefore(certificate), 0) != NULL &&
        X509_gmtime_adj(X509_getm_notAfter(certificate), 86400) != NULL &&
        X509_set_pubkey(certificate, key) == 1 && X509_sign(certificate, key, EVP_sha256()) > 0 &&
        PKCS7_set_type(container, NID_pkcs7_signed) == 1 &&
        PKCS7_content_new(container, NID_pkcs7_data) == 1 &&
        PKCS7_add_certificate(container, certificate) == 1)
        size = i2d_PKCS7(container, &der);
    CHECK(size > 0);
    if (size > 0)
        write_bytes(name, der, (size_t)size);
    OPENSSL_free(der);
    PKCS7_free(container);
    X509_NAME_free(subject);
    X509_free(certificate);
}

static void clear_directory(void)
{
    static const char *const names[] = {
        "accessory.pk8", "accessory.p7b", "other.pk8", "other.p7b", "ACCESSORY.PK8",
        "ACCESSORY.P7B", "big.pk8", "empty.p7b", "notes.txt", "certificate.der"
    };
    char path[512];
    size_t i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", base, names[i]);
        (void)unlink(path);
    }
}

/* Load, initialise the provider and self-check. Returns the problem word,
 * or "ok". */
static const char *run(void)
{
    static struct syncplay_identity_files files;
    struct syncplay_auth_provider provider;
    const char *problem = "ok";
    int initialised;

    if (syncplay_identity_load(base, &files, &problem) != 0)
        return problem;
    memset(&provider, 0, sizeof(provider));
    initialised = syncplay_local_identity_provider_init(&provider, files.key, files.key_size,
                                                        files.certificate,
                                                        files.certificate_size) == 0;
    if (!initialised) {
        problem = "key_unusable";
    } else if (syncplay_identity_self_check(&provider, files.certificate, files.certificate_size,
                                            &problem) == 0) {
        problem = "ok";
    }
    syncplay_local_identity_provider_destroy(&provider);
    syncplay_identity_clear(&files);
    CHECK(files.key_size == 0 && files.certificate_size == 0 && files.key[0] == 0);
    return problem;
}

int main(void)
{
    EVP_PKEY *key = make_key(0), *other = make_key(0), *rsa = make_key(1);
    unsigned char big[SYNCPLAY_IDENTITY_MAX_FILE + 1];
    const char *problem = NULL;
    static struct syncplay_identity_files files;
    char *made;

    CHECK(key != NULL && other != NULL && rsa != NULL);
    snprintf(base, sizeof(base), "/tmp/syncplay-identity-XXXXXX");
    made = mkdtemp(base);
    CHECK(made != NULL);
    if (made == NULL || key == NULL || other == NULL || rsa == NULL)
        return 1;

    CHECK(syncplay_identity_load("/nonexistent/syncplay", &files, &problem) == -1 &&
          strcmp(problem, "directory_missing") == 0);
    CHECK(strcmp(run(), "key_missing") == 0);

    /* The owner's layout: a .pk8 key, a .p7b certificate and other files. */
    write_key("accessory.pk8", key);
    CHECK(strcmp(run(), "certificate_missing") == 0);
    write_certificate("accessory.p7b", key);
    write_bytes("certificate.der", (const unsigned char *)"ignored", 7);
    write_bytes("notes.txt", (const unsigned char *)"ignored", 7);
    CHECK(strcmp(run(), "ok") == 0);

    /* A certificate for another key. */
    clear_directory();
    write_key("accessory.pk8", key);
    write_certificate("accessory.p7b", other);
    CHECK(strcmp(run(), "signature_mismatch") == 0);

    /* Upper-case extensions are accepted. */
    clear_directory();
    write_key("ACCESSORY.PK8", key);
    write_certificate("ACCESSORY.P7B", key);
    CHECK(strcmp(run(), "ok") == 0);

    /* Ambiguous folders are refused rather than guessed. */
    write_key("other.pk8", other);
    CHECK(strcmp(run(), "several_keys") == 0);
    clear_directory();
    write_key("accessory.pk8", key);
    write_certificate("accessory.p7b", key);
    write_certificate("other.p7b", key);
    CHECK(strcmp(run(), "several_certificates") == 0);

    /* Bad certificate containers. */
    clear_directory();
    write_key("accessory.pk8", key);
    write_bytes("accessory.p7b", (const unsigned char *)"\x30\x03\x02\x01\x00", 5);
    CHECK(strcmp(run(), "certificate_unparsable") == 0);
    clear_directory();
    write_key("accessory.pk8", key);
    write_certificate("accessory.p7b", rsa);
    CHECK(strcmp(run(), "certificate_not_ec") == 0);
    clear_directory();
    write_key("accessory.pk8", key);
    write_bytes("empty.p7b", (const unsigned char *)"", 0);
    CHECK(strcmp(run(), "read_failed") == 0);

    /* A key that is not a P-256 PKCS#8 key, and an oversized file. */
    clear_directory();
    write_key("accessory.pk8", rsa);
    write_certificate("accessory.p7b", key);
    CHECK(strcmp(run(), "key_unusable") == 0);
    clear_directory();
    memset(big, 0x30, sizeof(big));
    write_bytes("big.pk8", big, sizeof(big));
    write_certificate("accessory.p7b", key);
    CHECK(strcmp(run(), "too_large") == 0);

    clear_directory();
    write_certificate("accessory.p7b", key);
    clear_directory();
    CHECK(rmdir(base) == 0);
    EVP_PKEY_free(key);
    EVP_PKEY_free(other);
    EVP_PKEY_free(rsa);
    if (failures != 0) {
        fprintf(stderr, "identity loader fixture: %d failure(s)\n", failures);
        return 1;
    }
    printf("Identity loader fixture passed loading, self-check, mismatch, ambiguity and bad-input checks.\n");
    return 0;
}
