/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host checks for core/bplist.c and core/airplay-receiver.c (OpenSSL 3):
 * AES-128-CTR against NIST SP 800-38A F.5.1 and OpenSSL's own CTR (counter
 * carry included), the binary plist writer and reader on each other and on
 * edge sizes, the /info plist, the device identifier, and /auth-setup with
 * a synthetic P-256 identity checked by the independent test controller.
 * With two file arguments it also writes a sample plist and the /info plist
 * for tests/airplay-fixtures.sh to read with Python's plistlib. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/evp.h>
#include <openssl/pkcs7.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include "airplay-controller.h"
#include "airplay-receiver.h"
#include "airplay-crypto.h"
#include "bplist.h"
#include "local-identity-provider.h"

static int failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static size_t unhex(uint8_t *out, const char *text)
{
    size_t n = 0;

    for (; text[0] != '\0' && text[1] != '\0'; text += 2) {
        unsigned v;

        sscanf(text, "%2x", &v);
        out[n++] = (uint8_t)v;
    }
    return n;
}

static void test_aes_ctr(void)
{
    uint8_t key[16], iv[16], plain[64], expected[64], out[300], in[300], ref[300];
    int round;

    unhex(key, "2b7e151628aed2a6abf7158809cf4f3c");
    unhex(iv, "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    unhex(plain, "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
                 "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
    unhex(expected, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"
                    "5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee");
    CHECK(syncplay_aes128_ctr(key, iv, plain, 64, out) == 0);
    CHECK(memcmp(out, expected, 64) == 0);
    /* In place, and a length that is not a whole block. */
    memcpy(out, plain, 64);
    CHECK(syncplay_aes128_ctr(key, iv, out, 37, out) == 0);
    CHECK(memcmp(out, expected, 37) == 0 && memcmp(out + 37, plain + 37, 27) == 0);

    for (round = 0; round < 100; round++) {
        size_t size = (size_t)(round * 3 % 300);
        EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
        int len = 0;

        RAND_bytes(key, 16);
        RAND_bytes(iv, 16);
        RAND_bytes(in, sizeof(in));
        if (round % 4 == 0) /* the carry runs through the whole IV */
            memset(iv, 0xff, 16), iv[15] = (uint8_t)(0xfe - round % 3);
        EVP_EncryptInit_ex(ctx, EVP_aes_128_ctr(), NULL, key, iv);
        EVP_EncryptUpdate(ctx, ref, &len, in, (int)size);
        EVP_CIPHER_CTX_free(ctx);
        CHECK(syncplay_aes128_ctr(key, iv, in, size, out) == 0);
        CHECK(memcmp(out, ref, size) == 0);
    }
}

static struct syncplay_bplist plist;
static uint8_t buffer[16384];

/* A plist with every type, extended counts and 2-byte references. */
static size_t sample_plist(uint8_t *out, size_t capacity)
{
    static const uint8_t blob[20] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17 };
    int root, list, i, d;

    syncplay_bplist_init(&plist);
    root = syncplay_bplist_dict(&plist, -1, NULL);
    syncplay_bplist_string(&plist, root, "short", "abc");
    syncplay_bplist_string(&plist, root, "long", "a string longer than fifteen");
    syncplay_bplist_string(&plist, root, "empty", "");
    syncplay_bplist_data(&plist, root, "blob", blob, sizeof(blob));
    syncplay_bplist_int(&plist, root, "zero", 0);
    syncplay_bplist_int(&plist, root, "byte", 255);
    syncplay_bplist_int(&plist, root, "short_int", 256);
    syncplay_bplist_int(&plist, root, "word", 0x10000);
    syncplay_bplist_int(&plist, root, "big", 0x615203a4e2LL);
    syncplay_bplist_int(&plist, root, "negative", -1);
    syncplay_bplist_bool(&plist, root, "yes", 1);
    syncplay_bplist_bool(&plist, root, "no", 0);
    d = syncplay_bplist_dict(&plist, root, "nested");
    syncplay_bplist_dict(&plist, d, "inner");
    list = syncplay_bplist_array(&plist, root, "many");
    for (i = 0; i < 300; i++)
        syncplay_bplist_int(&plist, list, NULL, i);
    syncplay_bplist_array(&plist, root, "none");
    return syncplay_bplist_write(&plist, root, out, capacity);
}

static int get_key(const struct syncplay_bplist_reader *r, const struct syncplay_bplist_value *dict,
                   const char *key, struct syncplay_bplist_value *v)
{
    uint64_t index;

    return syncplay_bplist_lookup(r, dict, key, &index) == 0 ? syncplay_bplist_get(r, index, v) : -1;
}

static void test_plist(const char *path)
{
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v, e;
    uint64_t index;
    size_t size = sample_plist(buffer, sizeof(buffer)), cut;
    double minus_one;
    uint64_t bits = 0;
    int i;

    CHECK(size > 0);
    CHECK(syncplay_bplist_open(&r, buffer, size) == 0);
    CHECK(r.ref_size == 2);
    CHECK(syncplay_bplist_get(&r, r.top, &root) == 0 && root.type == 'd' && root.count == 15);
    CHECK(get_key(&r, &root, "short", &v) == 0 && v.type == 's' && v.count == 3 &&
          memcmp(v.payload, "abc", 3) == 0);
    CHECK(get_key(&r, &root, "long", &v) == 0 && v.type == 's' && v.count == 28);
    CHECK(get_key(&r, &root, "empty", &v) == 0 && v.type == 's' && v.count == 0);
    CHECK(get_key(&r, &root, "blob", &v) == 0 && v.type == 'D' && v.count == 20 &&
          v.payload[16] == 17);
    CHECK(get_key(&r, &root, "zero", &v) == 0 && v.type == 'i' && v.integer == 0);
    CHECK(get_key(&r, &root, "byte", &v) == 0 && v.integer == 255);
    CHECK(get_key(&r, &root, "short_int", &v) == 0 && v.integer == 256);
    CHECK(get_key(&r, &root, "word", &v) == 0 && v.integer == 0x10000);
    CHECK(get_key(&r, &root, "big", &v) == 0 && v.integer == 0x615203a4e2LL);
    CHECK(get_key(&r, &root, "negative", &v) == 0 && v.type == 'r');
    for (i = 0; i < 8; i++)
        bits = (bits << 8) | v.payload[i];
    memcpy(&minus_one, &bits, 8);
    CHECK(minus_one == -1.0);
    CHECK(get_key(&r, &root, "yes", &v) == 0 && v.type == 'b' && v.integer == 1);
    CHECK(get_key(&r, &root, "no", &v) == 0 && v.type == 'b' && v.integer == 0);
    CHECK(get_key(&r, &root, "nested", &v) == 0 && v.type == 'd' && v.count == 1);
    CHECK(get_key(&r, &v, "inner", &e) == 0 && e.type == 'd' && e.count == 0);
    CHECK(get_key(&r, &root, "many", &v) == 0 && v.type == 'a' && v.count == 300);
    CHECK(syncplay_bplist_child(&r, &v, 299, &index) == 0 && syncplay_bplist_get(&r, index, &e) == 0 &&
          e.integer == 299);
    CHECK(syncplay_bplist_child(&r, &v, 300, &index) != 0);
    CHECK(get_key(&r, &root, "none", &v) == 0 && v.type == 'a' && v.count == 0);
    CHECK(get_key(&r, &root, "missing", &v) != 0);
    if (path != NULL) {
        FILE *f = fopen(path, "wb");

        CHECK(f != NULL && fwrite(buffer, 1, size, f) == size);
        if (f != NULL)
            fclose(f);
    }

    /* Too small a buffer, a failed builder, a key missing under a dict. */
    CHECK(sample_plist(buffer, 100) == 0);
    syncplay_bplist_init(&plist);
    i = syncplay_bplist_dict(&plist, -1, NULL);
    syncplay_bplist_int(&plist, i, NULL, 1);
    CHECK(plist.failed && syncplay_bplist_write(&plist, i, buffer, sizeof(buffer)) == 0);
    syncplay_bplist_init(&plist);
    for (i = 0; i < SYNCPLAY_BPLIST_MAX_NODES + 1; i++)
        syncplay_bplist_int(&plist, -1, NULL, i);
    CHECK(plist.failed);

    /* Truncations and corruptions never read out of bounds. */
    size = sample_plist(buffer, sizeof(buffer));
    for (cut = 0; cut < size; cut += 7) {
        uint8_t *copy = malloc(cut > 0 ? cut : 1);

        memcpy(copy, buffer, cut);
        if (syncplay_bplist_open(&r, copy, cut) == 0 && syncplay_bplist_get(&r, r.top, &root) == 0)
            (void)get_key(&r, &root, "many", &v);
        free(copy);
    }
    for (i = 0; i < 2000; i++) {
        uint8_t *copy = malloc(size);
        size_t at;

        memcpy(copy, buffer, size);
        at = (size_t)rand() % size;
        copy[at] = (uint8_t)rand();
        if (syncplay_bplist_open(&r, copy, size) == 0 && syncplay_bplist_get(&r, r.top, &root) == 0 &&
            get_key(&r, &root, "many", &v) == 0) {
            uint64_t k;

            for (k = 0; k < v.count && k < 400; k++)
                if (syncplay_bplist_child(&r, &v, k, &index) == 0)
                    (void)syncplay_bplist_get(&r, index, &e);
        }
        free(copy);
    }
}

static void test_info(const char *path)
{
    struct syncplay_airplay_info info;
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v, d, e;
    uint64_t index;
    uint8_t key[32];
    char id[18];
    size_t size;

    memset(key, 7, sizeof(key));
    CHECK(syncplay_airplay_device_id(key, id) == 0);
    CHECK(strlen(id) == 17 && id[2] == ':' && id[14] == ':');
    {
        unsigned first = 0;

        sscanf(id, "%2X", &first);
        CHECK((first & 3) == 2);
    }
    CHECK(syncplay_airplay_info_features() == 0x615203a4e2LL);
    info.name = "SyncPlay";
    info.model = "SyncPlay APIM";
    info.manufacturer = "SyncPlay";
    info.device_id = id;
    info.source_version = "950.7.1";
    info.display_uuid = "e5f7a68d-7b0f-4305-984b-974f677a150b";
    info.width = 800;
    info.height = 480;
    info.width_mm = 175;
    info.height_mm = 105;
    info.fps = 30;
    /* Revision 64: with audio, the features gain the audio bits and
     * /info lists audioLatencies and audioFormats (48 kHz PCM only). */
    info.audio = 1;
    size = syncplay_airplay_info_plist(&info, buffer, sizeof(buffer));
    CHECK(size > 0);
    CHECK(syncplay_bplist_open(&r, buffer, size) == 0);
    CHECK(syncplay_bplist_get(&r, r.top, &root) == 0 && root.type == 'd' && root.count == 17);
    CHECK(get_key(&r, &root, "features", &v) == 0 && v.integer == 0x615653aee2LL);
    CHECK(get_key(&r, &root, "audioLatencies", &v) == 0 && v.type == 'a' && v.count == 6);
    CHECK(get_key(&r, &root, "audioFormats", &v) == 0 && v.type == 'a' && v.count == 6);
    CHECK(syncplay_bplist_child(&r, &v, 4, &index) == 0 && syncplay_bplist_get(&r, index, &d) == 0);
    CHECK(get_key(&r, &d, "type", &e) == 0 && e.integer == 100);
    CHECK(get_key(&r, &d, "audioType", &e) == 0 && e.count == 5 && memcmp(e.payload, "media", 5) == 0);
    CHECK(get_key(&r, &d, "audioOutputFormats", &e) == 0 && e.integer == 0xc000);
    {
        struct syncplay_airplay_audio_answer a = { 100, 7030, 7031, 1234567890123LL };
        int rate = 0, channels = 0;

        CHECK(syncplay_airplay_pcm_format(0x8000, &rate, &channels) == 1 && rate == 48000 &&
              channels == 2);
        CHECK(syncplay_airplay_pcm_format(0x400000, &rate, &channels) == 0);
        size = syncplay_airplay_setup_audio_plist(&a, 1, buffer, sizeof(buffer));
        CHECK(size > 0 && syncplay_bplist_open(&r, buffer, size) == 0);
        CHECK(syncplay_bplist_get(&r, r.top, &root) == 0 && root.type == 'd');
        CHECK(get_key(&r, &root, "streams", &v) == 0 && v.type == 'a' && v.count == 1);
        CHECK(syncplay_bplist_child(&r, &v, 0, &index) == 0 && syncplay_bplist_get(&r, index, &d) == 0);
        CHECK(get_key(&r, &d, "dataPort", &e) == 0 && e.integer == 7030);
        CHECK(get_key(&r, &d, "controlPort", &e) == 0 && e.integer == 7031);
        CHECK(get_key(&r, &d, "streamConnectionID", &e) == 0 && e.integer == 1234567890123LL);
        a.control_port = 0;
        CHECK(syncplay_airplay_setup_audio_plist(&a, 1, buffer, sizeof(buffer)) == 0);
    }
    info.audio = 0;
    size = syncplay_airplay_info_plist(&info, buffer, sizeof(buffer));
    CHECK(size > 0);
    CHECK(syncplay_bplist_open(&r, buffer, size) == 0);
    CHECK(syncplay_bplist_get(&r, r.top, &root) == 0 && root.type == 'd' && root.count == 15);
    CHECK(get_key(&r, &root, "features", &v) == 0 && v.integer == 0x615203a4e2LL);
    CHECK(get_key(&r, &root, "deviceID", &v) == 0 && v.count == 17 &&
          memcmp(v.payload, id, 17) == 0);
    CHECK(get_key(&r, &root, "displays", &v) == 0 && v.type == 'a' && v.count == 1);
    CHECK(syncplay_bplist_child(&r, &v, 0, &index) == 0 && syncplay_bplist_get(&r, index, &d) == 0);
    CHECK(get_key(&r, &d, "widthPixels", &e) == 0 && e.integer == 800);
    CHECK(get_key(&r, &d, "heightPixels", &e) == 0 && e.integer == 480);
    CHECK(get_key(&r, &d, "type", &e) == 0 && e.integer == 110);
    CHECK(get_key(&r, &d, "features", &e) == 0 && e.integer == 10);
    CHECK(get_key(&r, &root, "hidDevices", &v) == 0 && v.count == 4);
    CHECK(syncplay_bplist_child(&r, &v, 0, &index) == 0 && syncplay_bplist_get(&r, index, &d) == 0);
    CHECK(get_key(&r, &d, "hidDescriptor", &e) == 0 && e.type == 'D' && e.count == 109 &&
          e.payload[0] == 0x05 && e.payload[108] == 0xc0);
    /* x_max 800 = 0x0320 in the first finger collection. */
    CHECK(e.payload[6 + 33] == 0x20 && e.payload[6 + 34] == 0x03);
    CHECK(get_key(&r, &root, "audioFormats", &v) != 0);
    CHECK(syncplay_airplay_info_plist(&info, buffer, 500) == 0);
    if (path != NULL) {
        FILE *f = fopen(path, "wb");

        size = syncplay_airplay_info_plist(&info, buffer, sizeof(buffer));
        CHECK(f != NULL && fwrite(buffer, 1, size, f) == size);
        if (f != NULL)
            fclose(f);
    }
}

/* A synthetic accessory identity: P-256 key (PKCS#8) and a self-signed
 * certificate in a PKCS#7 SignedData, as the owner's identity files are. */
static void synthetic_identity(uint8_t *key, size_t *key_size, uint8_t *p7b, size_t *p7b_size)
{
    EVP_PKEY *pkey = EVP_EC_gen("P-256");
    X509 *cert = X509_new();
    PKCS7 *container = PKCS7_new();
    PKCS8_PRIV_KEY_INFO *info = EVP_PKEY2PKCS8(pkey);
    unsigned char *cursor;

    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert), 0);
    X509_gmtime_adj(X509_getm_notAfter(cert), 86400);
    X509_set_pubkey(cert, pkey);
    X509_NAME_add_entry_by_txt(X509_get_subject_name(cert), "CN", MBSTRING_ASC,
                               (const unsigned char *)"Synthetic accessory", -1, -1, 0);
    X509_set_issuer_name(cert, X509_get_subject_name(cert));
    X509_sign(cert, pkey, EVP_sha256());
    PKCS7_set_type(container, NID_pkcs7_signed);
    PKCS7_content_new(container, NID_pkcs7_data);
    PKCS7_add_certificate(container, cert);
    cursor = p7b;
    *p7b_size = (size_t)i2d_PKCS7(container, &cursor);
    cursor = key;
    *key_size = (size_t)i2d_PKCS8_PRIV_KEY_INFO(info, &cursor);
    PKCS8_PRIV_KEY_INFO_free(info);
    PKCS7_free(container);
    X509_free(cert);
    EVP_PKEY_free(pkey);
}

static void test_auth_setup(void)
{
    static uint8_t key[512], p7b[2048], out[4096];
    struct syncplay_auth_provider provider;
    struct airplay_controller c;
    uint8_t request[33], secret[32];
    const uint8_t *certificate = NULL;
    size_t key_size, p7b_size, written, certificate_size = 0;
    int round;

    synthetic_identity(key, &key_size, p7b, &p7b_size);
    memset(&provider, 0, sizeof(provider));
    CHECK(syncplay_local_identity_provider_init(&provider, key, key_size, p7b, p7b_size) == 0);
    controller_init(&c, 3, "3939");
    for (round = 0; round < 20; round++) {
        RAND_bytes(secret, 32);
        controller_auth_setup_m1(&c, request);
        CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 3, out, sizeof(out),
                                          &written) == SYNCPLAY_AUTH_SETUP_OK);
        CHECK(written == 40 + p7b_size + 64);
        CHECK(controller_auth_setup_check(&c, out, written, &certificate, &certificate_size) == 0);
        CHECK(certificate_size == p7b_size && memcmp(certificate, p7b, p7b_size) == 0);
        /* Any flipped bit in the encrypted signature breaks it. */
        out[written - 1 - (size_t)round] ^= 0x01;
        CHECK(controller_auth_setup_check(&c, out, written, &certificate, &certificate_size) != 0);
    }
    /* The answer belongs to this request's key only. */
    RAND_bytes(secret, 32);
    controller_auth_setup_m1(&c, request);
    CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 3, out, sizeof(out),
                                      &written) == SYNCPLAY_AUTH_SETUP_OK);
    controller_auth_setup_m1(&c, request);
    CHECK(controller_auth_setup_check(&c, out, written, &certificate, &certificate_size) != 0);

    CHECK(syncplay_airplay_auth_setup(request, 32, secret, &provider, 3, out, sizeof(out),
                                      &written) == SYNCPLAY_AUTH_SETUP_MALFORMED);
    request[0] = 2;
    CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 3, out, sizeof(out),
                                      &written) == SYNCPLAY_AUTH_SETUP_MALFORMED);
    memset(request, 0, sizeof(request));
    request[0] = 1;
    CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 3, out, sizeof(out),
                                      &written) == SYNCPLAY_AUTH_SETUP_WEAK_KEY && written == 0);
    controller_auth_setup_m1(&c, request);
    CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 3, out, 300, &written) ==
              SYNCPLAY_AUTH_SETUP_NO_CERTIFICATE && written == 0);
    CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 3, out, 39, &written) ==
              SYNCPLAY_AUTH_SETUP_TOO_LARGE && written == 0);
    /* Room for the certificate but not the signature. */
    CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 3, out,
                                      40 + p7b_size + 10, &written) ==
              SYNCPLAY_AUTH_SETUP_TOO_LARGE && written == 0);
    /* The local provider signs 32-byte digests only (MFi 3). */
    CHECK(syncplay_airplay_auth_setup(request, 33, secret, &provider, 2, out, sizeof(out),
                                      &written) == SYNCPLAY_AUTH_SETUP_SIGN_FAILED);
    CHECK(strcmp(syncplay_auth_setup_result_name(SYNCPLAY_AUTH_SETUP_OK), "ok") == 0);
    syncplay_local_identity_provider_destroy(&provider);
}

/* Revision 27: the session SETUP answer and the timing packets. */
static void test_setup_and_timing(const char *path)
{
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v, e;
    uint64_t index, t1, t2, t3;
    uint8_t request[32], answer[32];
    int64_t rtt, offset;
    size_t size = syncplay_airplay_setup_session_plist(7011, 7010, 0, buffer, sizeof(buffer));

    CHECK(size > 0 && syncplay_bplist_open(&r, buffer, size) == 0);
    CHECK(syncplay_bplist_get(&r, r.top, &root) == 0 && root.count == 3);
    CHECK(get_key(&r, &root, "timingPort", &v) == 0 && v.integer == 7011);
    CHECK(get_key(&r, &root, "eventPort", &v) == 0 && v.integer == 7010);
    CHECK(get_key(&r, &root, "keepAlivePort", &v) != 0);
    CHECK(get_key(&r, &root, "enabledFeatures", &v) == 0 && v.type == 'a' && v.count == 2);
    CHECK(syncplay_bplist_child(&r, &v, 1, &index) == 0 && syncplay_bplist_get(&r, index, &e) == 0 &&
          e.count == 9 && memcmp(e.payload, "viewAreas", 9) == 0);
    if (path != NULL) {
        FILE *f = fopen(path, "wb");

        CHECK(f != NULL && fwrite(buffer, 1, size, f) == size);
        if (f != NULL)
            fclose(f);
    }
    size = syncplay_airplay_setup_session_plist(7011, 7010, 7012, buffer, sizeof(buffer));
    CHECK(size > 0 && syncplay_bplist_open(&r, buffer, size) == 0 &&
          syncplay_bplist_get(&r, r.top, &root) == 0 && root.count == 4 &&
          get_key(&r, &root, "keepAlivePort", &v) == 0 && v.integer == 7012);
    CHECK(syncplay_airplay_setup_session_plist(0, 7010, 0, buffer, sizeof(buffer)) == 0);
    {
        static const int types[1] = { 110 }, ports[1] = { 7020 }, bad[1] = { 0 };

        size = syncplay_airplay_setup_streams_plist(types, ports, 1, buffer, sizeof(buffer));
        CHECK(size > 0 && syncplay_bplist_open(&r, buffer, size) == 0 &&
              syncplay_bplist_get(&r, r.top, &root) == 0 && root.count == 1 &&
              get_key(&r, &root, "streams", &v) == 0 && v.type == 'a' && v.count == 1 &&
              syncplay_bplist_child(&r, &v, 0, &index) == 0 &&
              syncplay_bplist_get(&r, index, &e) == 0 && get_key(&r, &e, "dataPort", &v) == 0 &&
              v.integer == 7020);
        if (path != NULL) {
            char streams_path[512];
            FILE *f;

            snprintf(streams_path, sizeof(streams_path), "%s.streams", path);
            f = fopen(streams_path, "wb");
            CHECK(f != NULL && fwrite(buffer, 1, size, f) == size);
            if (f != NULL)
                fclose(f);
        }
        CHECK(syncplay_airplay_setup_streams_plist(types, bad, 1, buffer, sizeof(buffer)) == 0);
    }
    CHECK(syncplay_airplay_setup_session_plist(7011, 70000, 0, buffer, sizeof(buffer)) == 0);

    /* A request, its answer, and the measurement: 1.5 s offset, 4 ms of
     * network and 1 ms in the peer. */
    t1 = (uint64_t)3900000000u << 32;
    syncplay_timing_request(request, t1);
    CHECK(request[0] == 0x80 && request[1] == 210 && request[2] == 0 && request[3] == 7);
    CHECK(request[24] == 0xe8 && request[28] == 0 && request[8] == 0 && request[16] == 0);
    t2 = t1 + ((uint64_t)1 << 32) + ((uint64_t)1 << 31) + (((uint64_t)1 << 32) / 500);
    t3 = t2 + ((uint64_t)1 << 32) / 1000;
    CHECK(syncplay_timing_answer(request, 32, t2, t3, answer) == 0);
    CHECK(answer[1] == 211 && memcmp(answer + 8, request + 24, 8) == 0);
    CHECK(syncplay_timing_answer(answer, 32, t2, t3, request) == -1);
    CHECK(syncplay_timing_answer(request, 31, t2, t3, answer) == -1);
    {
        uint64_t o, rx, tx, t4 = t1 + ((uint64_t)1 << 32) / 200;

        CHECK(syncplay_timing_read_response(answer, 32, &o, &rx, &tx) == 0 && o == t1 &&
              rx == t2 && tx == t3);
        syncplay_timing_measure(o, rx, tx, t4, &rtt, &offset);
        CHECK(rtt >= 3999 && rtt <= 4001);
        CHECK(offset >= 1500000 - 2 && offset <= 1500000 + 2);
        /* The peer behind us: a negative offset. */
        syncplay_timing_measure(t1, t1 - ((uint64_t)1 << 32), t1 - ((uint64_t)1 << 32), t1, &rtt,
                                &offset);
        CHECK(rtt == 0 && offset >= -1000001 && offset <= -999999);
        CHECK(syncplay_timing_read_response(request, 32, &o, &rx, &tx) == -1);
    }
}

/* Revision 30: the touch report (DiPlay AirPlayHid.touchReport) and the
 * event channel commands. */
static int plist_string_is(const struct syncplay_bplist_reader *r,
                           const struct syncplay_bplist_value *dict, const char *key,
                           const char *expected)
{
    struct syncplay_bplist_value v;
    uint64_t index;

    return syncplay_bplist_lookup(r, dict, key, &index) == 0 &&
           syncplay_bplist_get(r, index, &v) == 0 && v.type == 's' &&
           v.count == strlen(expected) && memcmp(v.payload, expected, v.count) == 0;
}

static void test_touch_and_commands(void)
{
    static const uint8_t one[12] = { 0, 1, 0x90, 0x01, 0xf0, 0x00, 1, 0, 0, 0, 0, 0 };
    static const uint8_t two[12] = { 0, 0, 0x1f, 0x03, 0xdf, 0x01, 1, 1, 0, 0, 0, 0 };
    struct syncplay_touch_contact contacts[3] = { { 0, 1, 400, 240 }, { 5, 1, 1, 1 },
                                                  { 1, 1, -3, -9 } };
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v;
    uint8_t report[12], out[256];
    uint64_t index;
    size_t size;

    syncplay_airplay_touch_report(contacts, 2, 800, 480, report);
    CHECK(memcmp(report, one, 12) == 0);
    contacts[0].down = 0;
    contacts[0].x = 900;
    contacts[0].y = 700;
    syncplay_airplay_touch_report(contacts, 3, 800, 480, report);
    CHECK(memcmp(report, two, 12) == 0);
    syncplay_airplay_touch_report(NULL, 0, 800, 480, report);
    CHECK(report[0] == 0 && report[6] == 1 && report[1] == 0 && report[7] == 0);

    size = syncplay_airplay_hid_command("2a2a2a2a", one, 12, out, sizeof(out));
    CHECK(size > 0 && syncplay_bplist_open(&r, out, size) == 0 &&
          syncplay_bplist_get(&r, r.top, &root) == 0 && root.type == 'd' && root.count == 3);
    CHECK(plist_string_is(&r, &root, "type", "hidSendReport"));
    CHECK(plist_string_is(&r, &root, "uuid", "2a2a2a2a"));
    CHECK(syncplay_bplist_lookup(&r, &root, "hidReport", &index) == 0 &&
          syncplay_bplist_get(&r, index, &v) == 0 && v.type == 'D' && v.count == 12 &&
          memcmp(v.payload, one, 12) == 0);
    CHECK(syncplay_airplay_hid_command("2a2a2a2a", one, 12, out, 20) == 0);

    size = syncplay_airplay_keyframe_command("e5f7a68d-7b0f-4305-984b-974f677a150b", out,
                                             sizeof(out));
    CHECK(size > 0 && syncplay_bplist_open(&r, out, size) == 0 &&
          syncplay_bplist_get(&r, r.top, &root) == 0 && root.count == 2);
    CHECK(plist_string_is(&r, &root, "type", "forceKeyFrame"));
    CHECK(syncplay_bplist_lookup(&r, &root, "params", &index) == 0 &&
          syncplay_bplist_get(&r, index, &v) == 0 && v.type == 'd' && v.count == 1 &&
          plist_string_is(&r, &v, "uuid", "e5f7a68d-7b0f-4305-984b-974f677a150b"));
}

int main(int argc, char **argv)
{
    test_aes_ctr();
    test_plist(argc > 2 ? argv[1] : NULL);
    test_info(argc > 2 ? argv[2] : NULL);
    test_setup_and_timing(argc > 3 ? argv[3] : NULL);
    test_auth_setup();
    test_touch_and_commands();
    if (failures != 0) {
        fprintf(stderr, "airplay receiver fixture: %d failures\n", failures);
        return 1;
    }
    printf("airplay receiver fixture passed\n");
    return 0;
}
