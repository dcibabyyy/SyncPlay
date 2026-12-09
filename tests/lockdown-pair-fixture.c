/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Synthetic checks for core/lockdown-pair.c: a throwaway RSA key stands in
 * for the iPhone's DevicePublicKey. Every key is generated here and
 * discarded; nothing is printed except test names. */
#define _POSIX_C_SOURCE 200809L

#include "lockdown-pair.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

static int failures;

#define CHECK(condition)                                                             \
    do {                                                                             \
        if (!(condition)) {                                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

static EVP_PKEY *make_device_key(void)
{
    EVP_PKEY_CTX *context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
    EVP_PKEY *key = NULL;

    if (context != NULL && EVP_PKEY_keygen_init(context) == 1 &&
        EVP_PKEY_CTX_set_rsa_keygen_bits(context, 2048) == 1)
        (void)EVP_PKEY_keygen(context, &key);
    EVP_PKEY_CTX_free(context);
    return key;
}

/* The iPhone's DevicePublicKey: a PKCS#1 PEM with 64-column lines. */
static size_t pkcs1_pem(EVP_PKEY *key, char *output, size_t capacity)
{
    unsigned char *der = NULL;
    int der_size = i2d_PublicKey(key, &der);
    char base64[1024];
    size_t encoded, i, length;
    int written;

    if (der_size <= 0)
        return 0;
    encoded = syncplay_base64_encode(der, (size_t)der_size, base64, sizeof(base64));
    OPENSSL_free(der);
    if (encoded == 0)
        return 0;
    written = snprintf(output, capacity, "-----BEGIN RSA PUBLIC KEY-----\n");
    length = (size_t)written;
    for (i = 0; i < encoded; i += 64) {
        size_t line = encoded - i < 64 ? encoded - i : 64;

        if (length + line + 2 >= capacity)
            return 0;
        memcpy(output + length, base64 + i, line);
        length += line;
        output[length++] = '\n';
    }
    written = snprintf(output + length, capacity - length, "-----END RSA PUBLIC KEY-----\n");
    return length + (size_t)written;
}

static X509 *parse_certificate(const char *pem)
{
    BIO *bio = BIO_new_mem_buf(pem, -1);
    X509 *certificate = bio != NULL ? PEM_read_bio_X509(bio, NULL, NULL, NULL) : NULL;

    BIO_free(bio);
    return certificate;
}

static EVP_PKEY *parse_private_key(const char *pem)
{
    BIO *bio = BIO_new_mem_buf(pem, -1);
    EVP_PKEY *key = bio != NULL ? PEM_read_bio_PrivateKey(bio, NULL, NULL, NULL) : NULL;

    BIO_free(bio);
    return key;
}

static int empty_name(const X509_NAME *name)
{
    return X509_NAME_entry_count(name) == 0;
}

static void check_profile(X509 *certificate, int is_root, int has_key_identifier)
{
    const ASN1_INTEGER *serial = X509_get0_serialNumber(certificate);
    int days = 0, seconds = 0;
    ASN1_BIT_STRING *usage;

    CHECK(X509_get_version(certificate) == 2);
    CHECK(serial != NULL && ASN1_INTEGER_get(serial) == 0);
    CHECK(empty_name(X509_get_subject_name(certificate)));
    CHECK(empty_name(X509_get_issuer_name(certificate)));
    CHECK(X509_get_signature_nid(certificate) == NID_sha256WithRSAEncryption);
    CHECK(ASN1_TIME_diff(&days, &seconds, X509_get0_notBefore(certificate),
                         X509_get0_notAfter(certificate)) == 1);
    CHECK(days == 3650 && seconds == 0);
    CHECK(X509_check_ca(certificate) == (is_root ? 1 : 0));
    CHECK(X509_get_ext_by_NID(certificate, NID_basic_constraints, -1) >= 0);
    CHECK(X509_EXTENSION_get_critical(
              X509_get_ext(certificate, X509_get_ext_by_NID(certificate, NID_basic_constraints, -1))) == 1);
    CHECK((X509_get_ext_by_NID(certificate, NID_subject_key_identifier, -1) >= 0) == has_key_identifier);
    usage = X509_get_ext_d2i(certificate, NID_key_usage, NULL, NULL);
    if (is_root) {
        CHECK(usage == NULL);
    } else {
        /* digitalSignature and keyEncipherment: 0xa0 with five unused bits. */
        CHECK(usage != NULL && usage->length == 1 && usage->data[0] == 0xa0);
    }
    ASN1_BIT_STRING_free(usage);
}

static void test_base64(void)
{
    static const struct { const char *plain, *encoded; } vectors[] = {
        { "", "" }, { "f", "Zg==" }, { "fo", "Zm8=" }, { "foo", "Zm9v" },
        { "foob", "Zm9vYg==" }, { "fooba", "Zm9vYmE=" }, { "foobar", "Zm9vYmFy" }
    };
    char encoded[32], xml[128];
    uint8_t decoded[32];
    size_t i, size;

    for (i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        size_t length = strlen(vectors[i].plain);

        CHECK(syncplay_base64_encode((const uint8_t *)vectors[i].plain, length, encoded,
                                     sizeof(encoded)) == strlen(vectors[i].encoded));
        CHECK(strcmp(encoded, vectors[i].encoded) == 0);
        snprintf(xml, sizeof(xml), "<key>V</key>\n\t<data>\n\t%s\n\t</data>", vectors[i].encoded);
        CHECK(syncplay_plist_data(xml, strlen(xml), "V", decoded, sizeof(decoded), &size) == 0);
        CHECK(size == length && memcmp(decoded, vectors[i].plain, length) == 0);
    }
    CHECK(syncplay_base64_encode((const uint8_t *)"foo", 3, encoded, 4) == 0);
    strcpy(xml, "<key>V</key><data>Zm9v!</data>");
    CHECK(syncplay_plist_data(xml, strlen(xml), "V", decoded, sizeof(decoded), &size) == -1);
    strcpy(xml, "<key>V</key><data>Zg==Zg</data>");
    CHECK(syncplay_plist_data(xml, strlen(xml), "V", decoded, sizeof(decoded), &size) == -1);
    strcpy(xml, "<key>V</key><data>Z</data>");
    CHECK(syncplay_plist_data(xml, strlen(xml), "V", decoded, sizeof(decoded), &size) == -1);
    strcpy(xml, "<key>V</key><data>Zm9vYmFy</data>");
    CHECK(syncplay_plist_data(xml, strlen(xml), "V", decoded, 5, &size) == -1);
    strcpy(xml, "<key>V</key><data/>");
    CHECK(syncplay_plist_data(xml, strlen(xml), "V", decoded, sizeof(decoded), &size) == 0 && size == 0);
    strcpy(xml, "<key>V</key><string>Zm9v</string>");
    CHECK(syncplay_plist_data(xml, strlen(xml), "V", decoded, sizeof(decoded), &size) == -1);
    CHECK(syncplay_plist_data(xml, strlen(xml), "W", decoded, sizeof(decoded), &size) == -1);
}

static void test_reply_parsing(void)
{
    char error[64];
    const char *pending = "<dict><key>Error</key>\n<string>PairingDialogResponsePending</string>"
                          "<key>Request</key><string>Pair</string></dict>";
    const char *numeric = "<dict><key>Error</key><integer>14</integer>"
                          "<key>ErrorString</key><string>UserDeniedPairing</string></dict>";
    const char *bare = "<dict><key>Error</key><integer>3</integer></dict>";
    const char *ok = "<dict><key>EnableSessionSSL</key>\n\t<true/>"
                     "<key>Other</key><false/><key>SessionID</key><string>X</string></dict>";

    CHECK(syncplay_lockdown_error(pending, strlen(pending), error, sizeof(error)) == 1);
    CHECK(strcmp(error, "PairingDialogResponsePending") == 0);
    CHECK(syncplay_lockdown_error(numeric, strlen(numeric), error, sizeof(error)) == 1);
    CHECK(strcmp(error, "UserDeniedPairing") == 0);
    CHECK(syncplay_lockdown_error(bare, strlen(bare), error, sizeof(error)) == 1);
    CHECK(strcmp(error, "unreadable_error") == 0);
    CHECK(syncplay_lockdown_error(ok, strlen(ok), error, sizeof(error)) == 0);
    CHECK(syncplay_plist_bool(ok, strlen(ok), "EnableSessionSSL") == 1);
    CHECK(syncplay_plist_bool(ok, strlen(ok), "Other") == 0);
    CHECK(syncplay_plist_bool(ok, strlen(ok), "SessionID") == -1);
    CHECK(syncplay_plist_bool(ok, strlen(ok), "Missing") == -1);
    {
        const char *service = "<key>EnableServiceSSL</key><true/><key>Port</key>\n\t<integer>49321</integer>"
                              "<key>Big</key><integer>1234567890</integer><key>Neg</key><integer>-1</integer>";
        long port = 0;

        CHECK(syncplay_plist_integer(service, strlen(service), "Port", &port) == 0 && port == 49321);
        CHECK(syncplay_plist_integer(service, strlen(service), "Big", &port) == -1);
        CHECK(syncplay_plist_integer(service, strlen(service), "Neg", &port) == -1);
        CHECK(syncplay_plist_integer(service, strlen(service), "EnableServiceSSL", &port) == -1);
    }
}

static size_t message_body(const uint8_t *message, size_t size)
{
    size_t body;

    if (size < 4)
        return 0;
    body = ((size_t)message[0] << 24) | ((size_t)message[1] << 16) |
           ((size_t)message[2] << 8) | message[3];
    return body + 4 == size ? body : 0;
}

static int contains(const uint8_t *message, size_t size, const char *text)
{
    size_t length = strlen(text), i;

    for (i = 0; i + length <= size; i++) {
        if (memcmp(message + i, text, length) == 0)
            return 1;
    }
    return 0;
}

static void test_messages(const struct syncplay_pair_record *record)
{
    static uint8_t message[16384];
    static uint8_t decoded[8192];
    static char file[32768];
    size_t size, body, decoded_size;
    const uint8_t escrow[] = { 1, 2, 3, 4, 5, 0, 0xff };

    size = syncplay_lockdown_set_value("SyncPlay", "UntrustedHostBUID", record->system_buid,
                                       message, sizeof(message));
    body = message_body(message, size);
    CHECK(body > 0);
    CHECK(contains(message, size, "<key>Request</key>\n\t<string>SetValue</string>"));
    CHECK(contains(message, size, "<key>Key</key>\n\t<string>UntrustedHostBUID</string>"));
    CHECK(contains(message, size, record->system_buid));
    CHECK(syncplay_lockdown_set_value("SyncPlay", "K", "<x>", message, sizeof(message)) == 0);
    CHECK(syncplay_lockdown_set_value("SyncPlay", "K", "V", message, 40) == 0);

    size = syncplay_lockdown_pair("SyncPlay", record, message, sizeof(message));
    body = message_body(message, size);
    CHECK(body > 3000);
    CHECK(contains(message, size, "<key>Request</key>\n\t<string>Pair</string>"));
    CHECK(contains(message, size, "<key>ProtocolVersion</key>\n\t<string>2</string>"));
    CHECK(contains(message, size, "<key>ExtendedPairingErrors</key>\n\t<true/>"));
    CHECK(contains(message, size, record->host_id));
    CHECK(syncplay_plist_data((const char *)message + 4, body, "DeviceCertificate", decoded,
                              sizeof(decoded), &decoded_size) == 0);
    CHECK(decoded_size == strlen(record->device_certificate) &&
          memcmp(decoded, record->device_certificate, decoded_size) == 0);
    CHECK(syncplay_plist_data((const char *)message + 4, body, "RootCertificate", decoded,
                              sizeof(decoded), &decoded_size) == 0);
    CHECK(decoded_size == strlen(record->root_certificate));
    /* The private keys never leave the host. */
    CHECK(!contains(message, size, "PrivateKey"));
    CHECK(syncplay_lockdown_pair("SyncPlay", record, message, 2000) == 0);

    size = syncplay_lockdown_start_session("SyncPlay", record->host_id, record->system_buid,
                                           message, sizeof(message));
    CHECK(message_body(message, size) > 0);
    CHECK(contains(message, size, "<key>Request</key>\n\t<string>StartSession</string>"));
    CHECK(contains(message, size, "<key>SystemBUID</key>"));
    CHECK(syncplay_lockdown_start_session("SyncPlay", "bad id", record->system_buid, message,
                                          sizeof(message)) == 0);
    size = syncplay_lockdown_start_service("SyncPlay", "com.apple.carkit.service", message,
                                           sizeof(message));
    CHECK(message_body(message, size) > 0);
    CHECK(contains(message, size, "<key>Request</key>\n\t<string>StartService</string>"));
    CHECK(contains(message, size, "<key>Service</key>\n\t<string>com.apple.carkit.service</string>"));

    size = syncplay_pair_record_plist(record, escrow, sizeof(escrow), file, sizeof(file));
    CHECK(size > 0 && size == strlen(file));
    CHECK(syncplay_plist_data(file, size, "HostPrivateKey", decoded, sizeof(decoded),
                              &decoded_size) == 0);
    CHECK(decoded_size == strlen(record->host_private_key) &&
          memcmp(decoded, record->host_private_key, decoded_size) == 0);
    CHECK(syncplay_plist_data(file, size, "EscrowBag", decoded, sizeof(decoded), &decoded_size) == 0);
    CHECK(decoded_size == sizeof(escrow) && memcmp(decoded, escrow, sizeof(escrow)) == 0);
    CHECK(strstr(file, "<key>WiFiMACAddress</key>\n\t<string>02:00:00:00:00:01</string>") != NULL);
    CHECK(strstr(file, "<key>RootPrivateKey</key>") != NULL);
    CHECK(syncplay_pair_record_plist(record, NULL, 0, file, sizeof(file)) > 0);
    CHECK(strstr(file, "EscrowBag") == NULL);
    CHECK(syncplay_pair_record_plist(record, NULL, 0, file, 3000) == 0);
}

int main(void)
{
    const char *source = NULL;
    struct syncplay_pair_keys *keys;
    struct syncplay_pair_record record;
    char host_id[SYNCPLAY_PAIR_ID_SIZE], buid[SYNCPLAY_PAIR_ID_SIZE], pem[2048];
    EVP_PKEY *device, *host_private, *root_private;
    X509 *root, *host, *device_certificate;
    size_t pem_size;

    test_base64();
    test_reply_parsing();

    CHECK(syncplay_pair_random_ready(&source) == 0);
    CHECK(source != NULL && strcmp(source, "none") != 0);
    CHECK(syncplay_pair_uuid(host_id) == 0 && syncplay_pair_uuid(buid) == 0);
    CHECK(strlen(host_id) == 36 && host_id[8] == '-' && host_id[14] == '4' &&
          strchr("89AB", host_id[19]) != NULL && strcmp(host_id, buid) != 0);

    keys = syncplay_pair_keys_generate();
    device = make_device_key();
    CHECK(keys != NULL && device != NULL);
    if (keys == NULL || device == NULL)
        return 1;
    pem_size = pkcs1_pem(device, pem, sizeof(pem));
    CHECK(pem_size > 0);

    /* Rejected inputs leave a cleared record. */
    CHECK(syncplay_pair_record_build(keys, (const uint8_t *)"garbage", 7, host_id, buid,
                                     "02:00:00:00:00:01", &record) == -1);
    CHECK(record.device_certificate == NULL);
    CHECK(strcmp(syncplay_pair_failure(NULL), "device_public_key") == 0);
    CHECK(syncplay_pair_record_build(keys, (const uint8_t *)pem, pem_size, host_id, buid,
                                     "02:00<00", &record) == -1);
    CHECK(strcmp(syncplay_pair_failure(NULL), "wifi_address") == 0);
    CHECK(syncplay_pair_record_build(keys, (const uint8_t *)pem, pem_size, "<id>", buid,
                                     "02:00:00:00:00:01", &record) == -1);
    CHECK(strcmp(syncplay_pair_failure(NULL), "inputs") == 0);
    /* The r13 APIM run cleared a failed record twice. */
    syncplay_pair_record_clear(&record);
    syncplay_pair_record_clear(&record);
    CHECK(record.root_private_key == NULL && record.device_certificate == NULL);
    pem[40] = '!';
    CHECK(syncplay_pair_record_build(keys, (const uint8_t *)pem, pem_size, host_id, buid,
                                     "02:00:00:00:00:01", &record) == -1);
    pem_size = pkcs1_pem(device, pem, sizeof(pem));

    CHECK(syncplay_pair_record_build(keys, (const uint8_t *)pem, pem_size, host_id, buid,
                                     "02:00:00:00:00:01", &record) == 0);
    if (record.device_certificate == NULL)
        return 1;
    root = parse_certificate(record.root_certificate);
    host = parse_certificate(record.host_certificate);
    device_certificate = parse_certificate(record.device_certificate);
    host_private = parse_private_key(record.host_private_key);
    root_private = parse_private_key(record.root_private_key);
    CHECK(root != NULL && host != NULL && device_certificate != NULL);
    CHECK(host_private != NULL && root_private != NULL);
    CHECK(strncmp(record.root_private_key, "-----BEGIN PRIVATE KEY-----", 27) == 0);
    if (root != NULL && host != NULL && device_certificate != NULL && root_private != NULL &&
        host_private != NULL) {
        EVP_PKEY *root_public = X509_get0_pubkey(root);

        CHECK(X509_verify(root, root_public) == 1);
        CHECK(X509_verify(host, root_public) == 1);
        CHECK(X509_verify(device_certificate, root_public) == 1);
        CHECK(X509_verify(device_certificate, X509_get0_pubkey(host)) != 1);
        CHECK(EVP_PKEY_eq(X509_get0_pubkey(device_certificate), device) == 1);
        CHECK(EVP_PKEY_eq(X509_get0_pubkey(host), host_private) == 1);
        CHECK(EVP_PKEY_eq(root_public, root_private) == 1);
        CHECK(EVP_PKEY_get_bits(root_public) == 2048 && EVP_PKEY_get_bits(host_private) == 2048);
        check_profile(root, 1, 0);
        check_profile(host, 0, 0);
        check_profile(device_certificate, 0, 1);
    }
    test_messages(&record);

    X509_free(root);
    X509_free(host);
    X509_free(device_certificate);
    EVP_PKEY_free(host_private);
    EVP_PKEY_free(root_private);
    EVP_PKEY_free(device);
    syncplay_pair_record_clear(&record);
    CHECK(record.root_private_key == NULL && record.host_id[0] == '\0');
    syncplay_pair_record_clear(&record);
    syncplay_pair_keys_free(keys);
    if (failures != 0) {
        fprintf(stderr, "lockdown pair fixture: %d failure(s)\n", failures);
        return 1;
    }
    printf("lockdown pair fixture passed\n");
    return 0;
}
