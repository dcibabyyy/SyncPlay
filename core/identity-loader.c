/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See identity-loader.h. Original SyncPlay code. */
#include "identity-loader.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>

#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/opensslv.h>
#include <openssl/pkcs7.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

/* Same switch as core/local-identity-provider.c: OpenSSL before 1.0.0 (the
 * QNX SDK's 0.9.8m) verifies with ECDSA_do_verify. */
#if OPENSSL_VERSION_NUMBER < 0x10000000L || defined(SYNCPLAY_OPENSSL_LEGACY_ECDSA)
#define SYNCPLAY_LEGACY_VERIFY 1
#endif

static int has_extension(const char *name, const char *extension)
{
    size_t length = strlen(name), wanted = strlen(extension), i;

    if (length <= wanted || name[length - wanted - 1] != '.')
        return 0;
    for (i = 0; i < wanted; i++) {
        char c = name[length - wanted + i];

        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != extension[i])
            return 0;
    }
    return 1;
}

static int read_file(const char *path, uint8_t *output, size_t capacity, size_t *size,
                     const char **problem)
{
    FILE *file = fopen(path, "rb");
    size_t count;

    if (file == NULL) {
        *problem = "read_failed";
        return -1;
    }
    count = fread(output, 1, capacity, file);
    if (count == capacity && fgetc(file) != EOF) {
        fclose(file);
        OPENSSL_cleanse(output, capacity);
        *problem = "too_large";
        return -1;
    }
    if (ferror(file) || count == 0) {
        fclose(file);
        OPENSSL_cleanse(output, capacity);
        *problem = "read_failed";
        return -1;
    }
    fclose(file);
    *size = count;
    return 0;
}

int syncplay_identity_load(const char *directory, struct syncplay_identity_files *files,
                           const char **problem)
{
    char key_path[512], certificate_path[512];
    const char *ignored;
    unsigned keys = 0, certificates = 0;
    struct dirent *entry;
    DIR *dir;

    if (problem == NULL)
        problem = &ignored;
    if (files == NULL) {
        *problem = "read_failed";
        return -1;
    }
    memset(files, 0, sizeof(*files));
    if (directory == NULL || (dir = opendir(directory)) == NULL) {
        *problem = "directory_missing";
        return -1;
    }
    while ((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        int key = has_extension(name, "pk8"), certificate = has_extension(name, "p7b");

        if (!key && !certificate)
            continue;
        if (snprintf(key == 1 ? key_path : certificate_path, sizeof(key_path), "%s/%s",
                     directory, name) >= (int)sizeof(key_path)) {
            closedir(dir);
            *problem = "read_failed";
            return -1;
        }
        if (key)
            keys++;
        else
            certificates++;
    }
    closedir(dir);
    if (keys == 0 || certificates == 0 || keys > 1 || certificates > 1) {
        *problem = keys == 0 ? "key_missing" : certificates == 0 ? "certificate_missing"
                 : keys > 1 ? "several_keys" : "several_certificates";
        return -1;
    }
    if (read_file(key_path, files->key, sizeof(files->key), &files->key_size, problem) != 0 ||
        read_file(certificate_path, files->certificate, sizeof(files->certificate),
                  &files->certificate_size, problem) != 0) {
        syncplay_identity_clear(files);
        return -1;
    }
    return 0;
}

void syncplay_identity_clear(struct syncplay_identity_files *files)
{
    if (files == NULL)
        return;
    OPENSSL_cleanse(files, sizeof(*files));
    memset(files, 0, sizeof(*files));
}

/* The public key of the first certificate in a PKCS#7 SignedData. */
static EVP_PKEY *certificate_key(const uint8_t *p7b, size_t size)
{
    const unsigned char *cursor = p7b;
    PKCS7 *container = d2i_PKCS7(NULL, &cursor, (long)size);
    EVP_PKEY *key = NULL;

    if (container != NULL && PKCS7_type_is_signed(container) && container->d.sign != NULL &&
        container->d.sign->cert != NULL && sk_X509_num(container->d.sign->cert) > 0)
        key = X509_get_pubkey(sk_X509_value(container->d.sign->cert, 0));
    PKCS7_free(container);
    return key;
}

static int is_ec(EVP_PKEY *key)
{
#if OPENSSL_VERSION_NUMBER < 0x10000000L
    return key->type == EVP_PKEY_EC;
#else
    return EVP_PKEY_base_id(key) == EVP_PKEY_EC;
#endif
}

static int verify_raw(EVP_PKEY *key, const uint8_t *digest, const uint8_t *raw)
{
    ECDSA_SIG *signature = ECDSA_SIG_new();
    int verified = 0;
#ifdef SYNCPLAY_LEGACY_VERIFY
    EC_KEY *ec = EVP_PKEY_get1_EC_KEY(key);
#if OPENSSL_VERSION_NUMBER < 0x10100000L
    if (signature != NULL && BN_bin2bn(raw, 32, signature->r) != NULL &&
        BN_bin2bn(raw + 32, 32, signature->s) != NULL && ec != NULL)
        verified = ECDSA_do_verify(digest, 32, signature, ec) == 1;
#else
    BIGNUM *r = BN_bin2bn(raw, 32, NULL), *s = BN_bin2bn(raw + 32, 32, NULL);

    if (signature != NULL && r != NULL && s != NULL && ECDSA_SIG_set0(signature, r, s) == 1) {
        r = s = NULL;
        verified = ec != NULL && ECDSA_do_verify(digest, 32, signature, ec) == 1;
    }
    BN_free(r);
    BN_free(s);
#endif
    EC_KEY_free(ec);
#else
    BIGNUM *r = BN_bin2bn(raw, 32, NULL), *s = BN_bin2bn(raw + 32, 32, NULL);
    unsigned char der[80], *cursor = der;
    EVP_PKEY_CTX *context = NULL;
    int der_size;

    if (signature != NULL && r != NULL && s != NULL && ECDSA_SIG_set0(signature, r, s) == 1) {
        r = s = NULL;
        der_size = i2d_ECDSA_SIG(signature, NULL);
        if (der_size > 0 && der_size <= (int)sizeof(der) && i2d_ECDSA_SIG(signature, &cursor) == der_size &&
            (context = EVP_PKEY_CTX_new(key, NULL)) != NULL && EVP_PKEY_verify_init(context) == 1)
            verified = EVP_PKEY_verify(context, der, (size_t)der_size, digest, 32) == 1;
    }
    EVP_PKEY_CTX_free(context);
    BN_free(r);
    BN_free(s);
#endif
    ECDSA_SIG_free(signature);
    return verified;
}

int syncplay_identity_self_check(const struct syncplay_auth_provider *provider,
                                 const uint8_t *certificate_p7b, size_t certificate_size,
                                 const char **problem)
{
    uint8_t digest[32], signature[64];
    size_t written = 0;
    const char *ignored;
    EVP_PKEY *key;
    int result = -1;

    if (problem == NULL)
        problem = &ignored;
    if (certificate_p7b == NULL || certificate_size == 0 ||
        (key = certificate_key(certificate_p7b, certificate_size)) == NULL) {
        *problem = "certificate_unparsable";
        return -1;
    }
    if (!is_ec(key)) {
        *problem = "certificate_not_ec";
    } else if (RAND_bytes(digest, sizeof(digest)) != 1 ||
               syncplay_auth_request(provider, SYNCPLAY_AUTH_SIGN_CHALLENGE, digest, sizeof(digest),
                                     signature, sizeof(signature), &written) != SYNCPLAY_AUTH_OK ||
               written != sizeof(signature)) {
        *problem = "sign_failed";
    } else if (!verify_raw(key, digest, signature)) {
        *problem = "signature_mismatch";
    } else {
        result = 0;
    }
    EVP_PKEY_free(key);
    OPENSSL_cleanse(signature, sizeof(signature));
    return result;
}
