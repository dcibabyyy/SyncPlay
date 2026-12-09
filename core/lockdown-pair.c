/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Ported from DiPlay (https://github.com/shihabal3amri/DiPlay), commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/transport/LockdownPairRecord.kt
 *   shared/src/main/java/com/shilapi/xcertplay/transport/LockdownPairingClient.kt
 * Copyright (c) the DiPlay contributors. Rewritten in C on OpenSSL by the
 * SyncPlay contributors, 2026. See lockdown-pair.h. */
#include "lockdown-pair.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/opensslv.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

/* OpenSSL before 1.0.0 (the QNX SDK has 0.9.8m) has no EVP_PKEY_keygen.
 * Host tests can force the RSA_generate_key_ex path on OpenSSL 3. */
#if OPENSSL_VERSION_NUMBER < 0x10000000L || defined(SYNCPLAY_OPENSSL_LEGACY_RSA)
#define SYNCPLAY_LEGACY_RSA 1
#endif

enum {
    RSA_BITS = 2048,
    /* DiPlay's CERTIFICATE_LIFETIME_SECONDS: ten 365-day years. The end
     * (2036 for a 2026 start) stays below the 32-bit time_t limit. */
    CERTIFICATE_LIFETIME_SECONDS = 10L * 365 * 24 * 60 * 60,
    MAX_PUBLIC_KEY_DER = 2048
};

static const char plist_head[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\">\n<dict>\n";
static const char plist_tail[] = "</dict>\n</plist>\n";

struct syncplay_pair_keys {
    EVP_PKEY *root;
    EVP_PKEY *host;
};

/* ---- initialisation and failure reporting ---- */

static char failure_stage[48] = "none";
static unsigned long failure_code;

static void fail(const char *stage)
{
    snprintf(failure_stage, sizeof(failure_stage), "%s", stage);
    failure_code = ERR_peek_error();
    ERR_clear_error();
}

const char *syncplay_pair_failure(unsigned long *openssl_error)
{
    if (openssl_error != NULL)
        *openssl_error = failure_code;
    return failure_stage;
}

/* OpenSSL before 1.1.0 registers no digest names by itself, and
 * X509_verify looks the signature digest up by name (EVP_get_digestbyname).
 * The 2026-12-01 r13 APIM run failed there with pair_record=build_failed.
 * OpenSSL 3 initialises itself, so the host tests did not see it. */
static void crypto_init(void)
{
#if OPENSSL_VERSION_NUMBER < 0x10100000L
    static int done;

    if (!done) {
        OpenSSL_add_all_digests();
        done = 1;
    }
#endif
}

/* ---- randomness and identifiers ---- */

int syncplay_pair_random_ready(const char **source)
{
    const char *ignored;

    crypto_init();
    if (source == NULL)
        source = &ignored;
    *source = "none";
    if (RAND_status() == 1) {
        *source = "openssl";
        return 0;
    }
    if (RAND_load_file("/dev/urandom", 48) >= 32 && RAND_status() == 1) {
        *source = "urandom";
        return 0;
    }
    return -1;
}

int syncplay_pair_uuid(char output[SYNCPLAY_PAIR_ID_SIZE])
{
    static const char hex[] = "0123456789ABCDEF";
    unsigned char bytes[16];
    size_t i, j = 0;

    if (output == NULL || RAND_bytes(bytes, sizeof(bytes)) != 1)
        return -1;
    bytes[6] = (unsigned char)((bytes[6] & 0x0f) | 0x40); /* version 4 */
    bytes[8] = (unsigned char)((bytes[8] & 0x3f) | 0x80); /* RFC 4122 variant */
    for (i = 0; i < sizeof(bytes); i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            output[j++] = '-';
        output[j++] = hex[bytes[i] >> 4];
        output[j++] = hex[bytes[i] & 0x0f];
    }
    output[j] = '\0';
    OPENSSL_cleanse(bytes, sizeof(bytes));
    return 0;
}

/* ---- keys ---- */

static EVP_PKEY *generate_rsa(void)
{
    EVP_PKEY *key = NULL;
#ifdef SYNCPLAY_LEGACY_RSA
    RSA *rsa = RSA_new();
    BIGNUM *exponent = BN_new();

    if (rsa != NULL && exponent != NULL && BN_set_word(exponent, RSA_F4) == 1 &&
        RSA_generate_key_ex(rsa, RSA_BITS, exponent, NULL) == 1) {
        key = EVP_PKEY_new();
        if (key != NULL && EVP_PKEY_assign_RSA(key, rsa) == 1) {
            rsa = NULL;
        } else {
            EVP_PKEY_free(key);
            key = NULL;
        }
    }
    RSA_free(rsa);
    BN_free(exponent);
#else
    EVP_PKEY_CTX *context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);

    if (context == NULL || EVP_PKEY_keygen_init(context) != 1 ||
        EVP_PKEY_CTX_set_rsa_keygen_bits(context, RSA_BITS) != 1 ||
        EVP_PKEY_keygen(context, &key) != 1) {
        EVP_PKEY_free(key);
        key = NULL;
    }
    EVP_PKEY_CTX_free(context);
#endif
    return key;
}

struct syncplay_pair_keys *syncplay_pair_keys_generate(void)
{
    struct syncplay_pair_keys *keys;

    crypto_init();
    keys = calloc(1, sizeof(*keys));
    if (keys == NULL)
        return NULL;
    keys->root = generate_rsa();
    keys->host = keys->root != NULL ? generate_rsa() : NULL;
    if (keys->host == NULL) {
        fail("rsa_keygen");
        syncplay_pair_keys_free(keys);
        return NULL;
    }
    return keys;
}

void syncplay_pair_keys_free(struct syncplay_pair_keys *keys)
{
    if (keys == NULL)
        return;
    EVP_PKEY_free(keys->root);
    EVP_PKEY_free(keys->host);
    free(keys);
}

/* ---- base64 ---- */

static const char base64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t syncplay_base64_encode(const uint8_t *input, size_t size, char *output, size_t capacity)
{
    size_t needed, i, j = 0;

    if ((input == NULL && size != 0) || output == NULL || size > ((size_t)-1 - 1) / 4 * 3 - 3)
        return 0;
    needed = (size + 2) / 3 * 4;
    if (needed + 1 > capacity)
        return 0;
    for (i = 0; i + 2 < size; i += 3) {
        uint32_t v = ((uint32_t)input[i] << 16) | ((uint32_t)input[i + 1] << 8) | input[i + 2];

        output[j++] = base64_alphabet[(v >> 18) & 0x3f];
        output[j++] = base64_alphabet[(v >> 12) & 0x3f];
        output[j++] = base64_alphabet[(v >> 6) & 0x3f];
        output[j++] = base64_alphabet[v & 0x3f];
    }
    if (i < size) {
        uint32_t v = (uint32_t)input[i] << 16;

        if (i + 1 < size)
            v |= (uint32_t)input[i + 1] << 8;
        output[j++] = base64_alphabet[(v >> 18) & 0x3f];
        output[j++] = base64_alphabet[(v >> 12) & 0x3f];
        output[j++] = i + 1 < size ? base64_alphabet[(v >> 6) & 0x3f] : '=';
        output[j++] = '=';
    }
    output[j] = '\0';
    return j;
}

static int base64_value(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

/* Decode base64 text, skipping whitespace. Returns 0 or -1. */
static int base64_decode(const char *text, size_t size, uint8_t *output, size_t capacity,
                         size_t *written)
{
    uint32_t accumulator = 0;
    size_t i, out = 0;
    int bits = 0, padding = 0;

    for (i = 0; i < size; i++) {
        char c = text[i];
        int value;

        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        if (c == '=') {
            padding++;
            continue;
        }
        value = base64_value(c);
        if (value < 0 || padding != 0)
            return -1;
        accumulator = (accumulator << 6) | (uint32_t)value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out >= capacity)
                return -1;
            output[out++] = (uint8_t)(accumulator >> bits);
        }
    }
    if (padding > 2 || bits >= 6)
        return -1;
    *written = out;
    return 0;
}

/* ---- certificates ---- */

static char *pem_from_bio(BIO *bio)
{
    char *data = NULL, *copy;
    long size = BIO_get_mem_data(bio, &data);

    if (size <= 0 || data == NULL)
        return NULL;
    copy = malloc((size_t)size + 1);
    if (copy == NULL)
        return NULL;
    memcpy(copy, data, (size_t)size);
    copy[size] = '\0';
    return copy;
}

static char *certificate_pem(X509 *certificate)
{
    BIO *bio = BIO_new(BIO_s_mem());
    char *pem = NULL;

    if (bio != NULL && PEM_write_bio_X509(bio, certificate) == 1)
        pem = pem_from_bio(bio);
    BIO_free(bio);
    return pem;
}

static char *private_key_pem(EVP_PKEY *key)
{
    BIO *bio = BIO_new(BIO_s_mem());
    char *pem = NULL;

    if (bio != NULL && PEM_write_bio_PKCS8PrivateKey(bio, key, NULL, NULL, 0, NULL, NULL) == 1) {
        char *data = NULL;
        long size = BIO_get_mem_data(bio, &data);

        pem = pem_from_bio(bio);
        if (data != NULL && size > 0)
            OPENSSL_cleanse(data, (size_t)size);
    }
    BIO_free(bio);
    return pem;
}

static int add_extension(X509 *certificate, X509V3_CTX *context, int nid, char *value)
{
    X509_EXTENSION *extension = X509V3_EXT_conf_nid(NULL, context, nid, value);
    int added;

    if (extension == NULL)
        return -1;
    added = X509_add_ext(certificate, extension, -1);
    X509_EXTENSION_free(extension);
    return added == 1 ? 0 : -1;
}

enum certificate_kind { ROOT_CERTIFICATE, HOST_CERTIFICATE, DEVICE_CERTIFICATE };

/* One certificate in DiPlay's profile, signed by the root key. On failure
 * the stage is "<kind>_<step>", for example "device_certificate_verify". */
static X509 *make_certificate(EVP_PKEY *subject_key, EVP_PKEY *root_key, enum certificate_kind kind)
{
    static const char *const names[] = { "root_certificate", "host_certificate",
                                         "device_certificate" };
    char root_constraints[] = "critical,CA:TRUE";
    char leaf_constraints[] = "critical,CA:FALSE";
    char key_usage[] = "critical,digitalSignature,keyEncipherment";
    char key_identifier[] = "hash";
    char stage[48];
    const char *step = "fields";
    X509 *certificate = X509_new();
    X509_NAME *empty = X509_NAME_new();
    X509V3_CTX context;
    int ok;

    ok = certificate != NULL && empty != NULL && X509_set_version(certificate, 2) == 1 &&
         ASN1_INTEGER_set(X509_get_serialNumber(certificate), 0) == 1 &&
         X509_set_issuer_name(certificate, empty) == 1 &&
         X509_set_subject_name(certificate, empty) == 1 &&
#if OPENSSL_VERSION_NUMBER >= 0x10100000L
         X509_gmtime_adj(X509_getm_notBefore(certificate), 0) != NULL &&
         X509_gmtime_adj(X509_getm_notAfter(certificate), CERTIFICATE_LIFETIME_SECONDS) != NULL &&
#else
         X509_gmtime_adj(X509_get_notBefore(certificate), 0) != NULL &&
         X509_gmtime_adj(X509_get_notAfter(certificate), CERTIFICATE_LIFETIME_SECONDS) != NULL &&
#endif
         X509_set_pubkey(certificate, subject_key) == 1;
    if (ok) {
        step = "extensions";
        X509V3_set_ctx(&context, certificate, certificate, NULL, NULL, 0);
        X509V3_set_ctx_nodb(&context);
        if (kind == ROOT_CERTIFICATE) {
            ok = add_extension(certificate, &context, NID_basic_constraints, root_constraints) == 0;
        } else {
            ok = add_extension(certificate, &context, NID_basic_constraints, leaf_constraints) == 0 &&
                 (kind != DEVICE_CERTIFICATE ||
                  add_extension(certificate, &context, NID_subject_key_identifier,
                                key_identifier) == 0) &&
                 add_extension(certificate, &context, NID_key_usage, key_usage) == 0;
        }
    }
    if (ok) {
        step = "sign";
        ok = X509_sign(certificate, root_key, EVP_sha256()) > 0;
    }
    if (ok) {
        step = "verify";
        ok = X509_verify(certificate, root_key) == 1;
    }
    X509_NAME_free(empty);
    if (!ok) {
        snprintf(stage, sizeof(stage), "%s_%s", names[kind], step);
        fail(stage);
        X509_free(certificate);
        return NULL;
    }
    return certificate;
}

/* The DevicePublicKey value is a PKCS#1 "RSA PUBLIC KEY" PEM. */
static EVP_PKEY *device_public_key(const uint8_t *pem, size_t size)
{
    static const char begin[] = "-----BEGIN RSA PUBLIC KEY-----";
    static const char end[] = "-----END RSA PUBLIC KEY-----";
    uint8_t der[MAX_PUBLIC_KEY_DER];
    const unsigned char *cursor = der;
    const char *text = (const char *)pem, *body, *stop = NULL;
    size_t der_size = 0, i;
    EVP_PKEY *key;

    if (pem == NULL || size < sizeof(begin) + sizeof(end))
        return NULL;
    while (size > 0 && (text[size - 1] == '\n' || text[size - 1] == '\r' ||
                        text[size - 1] == ' ' || text[size - 1] == '\t' || text[size - 1] == '\0'))
        size--;
    if (size < sizeof(begin) - 1 + sizeof(end) - 1 || memcmp(text, begin, sizeof(begin) - 1) != 0 ||
        memcmp(text + size - (sizeof(end) - 1), end, sizeof(end) - 1) != 0)
        return NULL;
    body = text + sizeof(begin) - 1;
    stop = text + size - (sizeof(end) - 1);
    for (i = 0; body + i < stop; i++) {
        if (body[i] == '-')
            return NULL;
    }
    if (base64_decode(body, (size_t)(stop - body), der, sizeof(der), &der_size) != 0 ||
        der_size == 0)
        return NULL;
    key = d2i_PublicKey(EVP_PKEY_RSA, NULL, &cursor, (long)der_size);
    if (key != NULL && cursor != der + der_size) {
        EVP_PKEY_free(key);
        key = NULL;
    }
    return key;
}

static int valid_id(const char *value)
{
    size_t i, length;

    if (value == NULL)
        return 0;
    length = strlen(value);
    if (length == 0 || length >= SYNCPLAY_PAIR_ID_SIZE)
        return 0;
    for (i = 0; i < length; i++) {
        char c = value[i];

        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-'))
            return 0;
    }
    return 1;
}

static int valid_wifi_address(const char *value)
{
    size_t i, length;

    if (value == NULL)
        return 0;
    length = strlen(value);
    if (length == 0 || length >= 32)
        return 0;
    for (i = 0; i < length; i++) {
        char c = value[i];

        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == ':'))
            return 0;
    }
    return 1;
}

int syncplay_pair_record_build(const struct syncplay_pair_keys *keys,
                               const uint8_t *device_public_key_pem, size_t device_public_key_size,
                               const char *host_id, const char *system_buid,
                               const char *wifi_address, struct syncplay_pair_record *record)
{
    EVP_PKEY *device = NULL;
    X509 *root = NULL, *host = NULL, *device_certificate = NULL;
    int result = -1;

    if (record == NULL)
        return -1;
    memset(record, 0, sizeof(*record));
    crypto_init();
    if (keys == NULL || !valid_id(host_id) || !valid_id(system_buid)) {
        fail("inputs");
        return -1;
    }
    if (!valid_wifi_address(wifi_address)) {
        fail("wifi_address");
        return -1;
    }
    device = device_public_key(device_public_key_pem, device_public_key_size);
    if (device == NULL) {
        fail("device_public_key");
        return -1;
    }
    root = make_certificate(keys->root, keys->root, ROOT_CERTIFICATE);
    host = root != NULL ? make_certificate(keys->host, keys->root, HOST_CERTIFICATE) : NULL;
    device_certificate = host != NULL ? make_certificate(device, keys->root, DEVICE_CERTIFICATE) : NULL;
    if (device_certificate != NULL) {
        strcpy(record->host_id, host_id);
        strcpy(record->system_buid, system_buid);
        strcpy(record->wifi_address, wifi_address);
        record->root_certificate = certificate_pem(root);
        record->host_certificate = certificate_pem(host);
        record->device_certificate = certificate_pem(device_certificate);
        record->root_private_key = private_key_pem(keys->root);
        record->host_private_key = private_key_pem(keys->host);
        if (record->root_certificate != NULL && record->host_certificate != NULL &&
            record->device_certificate != NULL && record->root_private_key != NULL &&
            record->host_private_key != NULL)
            result = 0;
        else
            fail("pem_export");
    }
    X509_free(root);
    X509_free(host);
    X509_free(device_certificate);
    EVP_PKEY_free(device);
    if (result != 0)
        syncplay_pair_record_clear(record);
    return result;
}

static void wipe_string(char **value)
{
    if (*value != NULL) {
        OPENSSL_cleanse(*value, strlen(*value));
        free(*value);
        *value = NULL;
    }
}

void syncplay_pair_record_clear(struct syncplay_pair_record *record)
{
    if (record == NULL)
        return;
    wipe_string(&record->device_certificate);
    wipe_string(&record->host_certificate);
    wipe_string(&record->root_certificate);
    wipe_string(&record->host_private_key);
    wipe_string(&record->root_private_key);
    /* OPENSSL_cleanse in 0.9.8 fills memory with pseudo-random bytes rather
     * than zeros. The r13 APIM run then freed those bytes as pointers when
     * the record was cleared a second time (SIGSEGV in strlen). Zero it. */
    OPENSSL_cleanse(record, sizeof(*record));
    memset(record, 0, sizeof(*record));
}

/* ---- plist writing ---- */

struct writer {
    char *output;
    size_t capacity;
    size_t length;
    int failed;
};

static void put(struct writer *w, const char *text)
{
    size_t size = strlen(text);

    if (w->failed || size >= w->capacity - w->length) {
        w->failed = 1;
        return;
    }
    memcpy(w->output + w->length, text, size + 1);
    w->length += size;
}

static void put_string(struct writer *w, const char *key, const char *value)
{
    put(w, "\t<key>");
    put(w, key);
    put(w, "</key>\n\t<string>");
    put(w, value);
    put(w, "</string>\n");
}

static void put_data(struct writer *w, const char *key, const uint8_t *bytes, size_t size)
{
    size_t written;

    put(w, "\t<key>");
    put(w, key);
    put(w, "</key>\n\t<data>");
    if (!w->failed) {
        written = syncplay_base64_encode(bytes, size, w->output + w->length,
                                         w->capacity - w->length);
        if (written == 0 && size != 0)
            w->failed = 1;
        else
            w->length += written;
    }
    put(w, "</data>\n");
}

static void put_pem(struct writer *w, const char *key, const char *pem)
{
    put_data(w, key, (const uint8_t *)pem, strlen(pem));
}

/* Start a length-prefixed lockdown message. */
static int begin_message(struct writer *w, uint8_t *output, size_t capacity)
{
    if (output == NULL || capacity < 5)
        return -1;
    w->output = (char *)output + 4;
    w->capacity = capacity - 4;
    w->length = 0;
    w->failed = 0;
    w->output[0] = '\0';
    put(w, plist_head);
    return 0;
}

static size_t end_message(struct writer *w, uint8_t *output)
{
    put(w, plist_tail);
    if (w->failed || w->length > 0xffffffffu)
        return 0;
    output[0] = (uint8_t)(w->length >> 24);
    output[1] = (uint8_t)(w->length >> 16);
    output[2] = (uint8_t)(w->length >> 8);
    output[3] = (uint8_t)w->length;
    return w->length + 4;
}

static int plain_text(const char *value)
{
    size_t i;

    if (value == NULL || value[0] == '\0')
        return 0;
    for (i = 0; value[i] != '\0'; i++) {
        if (value[i] == '<' || value[i] == '>' || value[i] == '&' || (unsigned char)value[i] < 0x20)
            return 0;
    }
    return 1;
}

size_t syncplay_lockdown_set_value(const char *label, const char *key, const char *value,
                                   uint8_t *output, size_t capacity)
{
    struct writer w;

    if (!plain_text(label) || !plain_text(key) || !plain_text(value) ||
        begin_message(&w, output, capacity) != 0)
        return 0;
    put_string(&w, "Key", key);
    put_string(&w, "Label", label);
    put_string(&w, "Request", "SetValue");
    put_string(&w, "Value", value);
    return end_message(&w, output);
}

static int complete_record(const struct syncplay_pair_record *record)
{
    return record != NULL && valid_id(record->host_id) && valid_id(record->system_buid) &&
           record->device_certificate != NULL && record->host_certificate != NULL &&
           record->root_certificate != NULL;
}

size_t syncplay_lockdown_pair(const char *label, const struct syncplay_pair_record *record,
                              uint8_t *output, size_t capacity)
{
    struct writer w;

    if (!plain_text(label) || !complete_record(record) || begin_message(&w, output, capacity) != 0)
        return 0;
    put_string(&w, "Label", label);
    put(&w, "\t<key>PairRecord</key>\n\t<dict>\n");
    put_pem(&w, "DeviceCertificate", record->device_certificate);
    put_pem(&w, "HostCertificate", record->host_certificate);
    put_string(&w, "HostID", record->host_id);
    put_pem(&w, "RootCertificate", record->root_certificate);
    put_string(&w, "SystemBUID", record->system_buid);
    put(&w, "\t</dict>\n");
    put(&w, "\t<key>PairingOptions</key>\n\t<dict>\n"
            "\t<key>ExtendedPairingErrors</key>\n\t<true/>\n\t</dict>\n");
    put_string(&w, "ProtocolVersion", "2");
    put_string(&w, "Request", "Pair");
    return end_message(&w, output);
}

size_t syncplay_lockdown_start_session(const char *label, const char *host_id,
                                       const char *system_buid, uint8_t *output, size_t capacity)
{
    struct writer w;

    if (!plain_text(label) || !valid_id(host_id) || !valid_id(system_buid) ||
        begin_message(&w, output, capacity) != 0)
        return 0;
    put_string(&w, "HostID", host_id);
    put_string(&w, "Label", label);
    put_string(&w, "ProtocolVersion", "2");
    put_string(&w, "Request", "StartSession");
    put_string(&w, "SystemBUID", system_buid);
    return end_message(&w, output);
}

size_t syncplay_lockdown_start_service(const char *label, const char *service, uint8_t *output,
                                       size_t capacity)
{
    struct writer w;

    if (!plain_text(label) || !plain_text(service) || begin_message(&w, output, capacity) != 0)
        return 0;
    put_string(&w, "Label", label);
    put_string(&w, "Request", "StartService");
    put_string(&w, "Service", service);
    return end_message(&w, output);
}

size_t syncplay_pair_record_plist(const struct syncplay_pair_record *record,
                                  const uint8_t *escrow_bag, size_t escrow_bag_size,
                                  char *output, size_t capacity)
{
    struct writer w;

    if (!complete_record(record) || record->host_private_key == NULL ||
        record->root_private_key == NULL || !valid_wifi_address(record->wifi_address) ||
        output == NULL || capacity == 0 || (escrow_bag == NULL && escrow_bag_size != 0))
        return 0;
    w.output = output;
    w.capacity = capacity;
    w.length = 0;
    w.failed = 0;
    output[0] = '\0';
    put(&w, plist_head);
    put_pem(&w, "DeviceCertificate", record->device_certificate);
    if (escrow_bag != NULL && escrow_bag_size != 0)
        put_data(&w, "EscrowBag", escrow_bag, escrow_bag_size);
    put_pem(&w, "HostCertificate", record->host_certificate);
    put_string(&w, "HostID", record->host_id);
    put_pem(&w, "HostPrivateKey", record->host_private_key);
    put_pem(&w, "RootCertificate", record->root_certificate);
    put_pem(&w, "RootPrivateKey", record->root_private_key);
    put_string(&w, "SystemBUID", record->system_buid);
    put_string(&w, "WiFiMACAddress", record->wifi_address);
    put(&w, plist_tail);
    if (w.failed) {
        OPENSSL_cleanse(output, capacity);
        return 0;
    }
    return w.length;
}

/* ---- plist reading ---- */

static const char *find_text(const char *haystack, size_t size, const char *needle)
{
    size_t length = strlen(needle), i;

    if (length == 0 || length > size)
        return NULL;
    for (i = 0; i + length <= size; i++) {
        if (memcmp(haystack + i, needle, length) == 0)
            return haystack + i;
    }
    return NULL;
}

/* Point after <key>name</key> and any whitespace, or NULL. */
static const char *value_after_key(const char *xml, size_t size, const char *name)
{
    char key[96];
    const char *at, *end = xml + size;

    if (xml == NULL || name == NULL ||
        snprintf(key, sizeof(key), "<key>%s</key>", name) >= (int)sizeof(key))
        return NULL;
    at = find_text(xml, size, key);
    if (at == NULL)
        return NULL;
    at += strlen(key);
    while (at < end && (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r'))
        at++;
    return at;
}

static int starts_with(const char *at, const char *end, const char *prefix)
{
    size_t length = strlen(prefix);

    return (size_t)(end - at) >= length && memcmp(at, prefix, length) == 0;
}

int syncplay_plist_data(const char *xml, size_t xml_size, const char *name,
                        uint8_t *output, size_t capacity, size_t *size)
{
    const char *at = value_after_key(xml, xml_size, name), *end = xml + xml_size, *close;

    if (at == NULL || output == NULL || size == NULL)
        return -1;
    if (starts_with(at, end, "<data/>")) {
        *size = 0;
        return 0;
    }
    if (!starts_with(at, end, "<data>"))
        return -1;
    at += strlen("<data>");
    close = find_text(at, (size_t)(end - at), "</data>");
    if (close == NULL)
        return -1;
    return base64_decode(at, (size_t)(close - at), output, capacity, size);
}

int syncplay_plist_bool(const char *xml, size_t xml_size, const char *name)
{
    const char *at = value_after_key(xml, xml_size, name), *end = xml + xml_size;

    if (at == NULL)
        return -1;
    if (starts_with(at, end, "<true/>"))
        return 1;
    if (starts_with(at, end, "<false/>"))
        return 0;
    return -1;
}

int syncplay_plist_integer(const char *xml, size_t xml_size, const char *name, long *value)
{
    const char *at = value_after_key(xml, xml_size, name), *end = xml + xml_size;
    long result = 0;
    int digits = 0;

    if (at == NULL || value == NULL || !starts_with(at, end, "<integer>"))
        return -1;
    at += strlen("<integer>");
    while (at < end && *at >= '0' && *at <= '9' && digits < 9) {
        result = result * 10 + (*at - '0');
        at++;
        digits++;
    }
    if (digits == 0 || !starts_with(at, end, "</integer>"))
        return -1;
    *value = result;
    return 0;
}

static int copy_string_value(const char *xml, size_t size, const char *name,
                             char *output, size_t capacity)
{
    const char *at = value_after_key(xml, size, name), *end = xml + size, *close;
    size_t length;

    if (at == NULL || !starts_with(at, end, "<string>"))
        return -1;
    at += strlen("<string>");
    close = find_text(at, (size_t)(end - at), "</string>");
    if (close == NULL)
        return -1;
    length = (size_t)(close - at);
    if (length >= capacity)
        return -1;
    memcpy(output, at, length);
    output[length] = '\0';
    return 0;
}

int syncplay_lockdown_error(const char *xml, size_t xml_size, char *output, size_t capacity)
{
    if (xml == NULL || output == NULL || capacity == 0)
        return -1;
    output[0] = '\0';
    if (value_after_key(xml, xml_size, "Error") == NULL)
        return 0;
    if (copy_string_value(xml, xml_size, "Error", output, capacity) == 0 ||
        copy_string_value(xml, xml_size, "ErrorString", output, capacity) == 0)
        return 1;
    if (capacity > strlen("unreadable_error")) {
        strcpy(output, "unreadable_error");
        return 1;
    }
    return -1;
}
