/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See airplay-receiver.h for the DiPlay files this follows (commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0, Copyright (c) the
 * DiPlay contributors). Written in C for SyncPlay, 2026. */
#include "airplay-receiver.h"

#include <stdio.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#if OPENSSL_VERSION_NUMBER < 0x10100000L || defined(SYNCPLAY_OPENSSL_LEGACY_AES)
#include <openssl/aes.h>
#define SYNCPLAY_AES_LEGACY 1
#endif

#include "airplay-crypto.h"
#include "bplist.h"

/* ---- Hashes and AES ---- */

static int digest(const EVP_MD *md, uint8_t *out, unsigned expected, const void *a, size_t a_size,
                  const void *b, size_t b_size)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_create();
    unsigned length = 0;
    int ok;

    if (ctx == NULL)
        return -1;
    ok = EVP_DigestInit_ex(ctx, md, NULL) == 1 && EVP_DigestUpdate(ctx, a, a_size) == 1 &&
         EVP_DigestUpdate(ctx, b, b_size) == 1 && EVP_DigestFinal_ex(ctx, out, &length) == 1 &&
         length == expected;
    EVP_MD_CTX_destroy(ctx);
    return ok ? 0 : -1;
}

/* Encrypt n whole blocks with AES-128 (ECB). */
static int aes_blocks(const uint8_t key[16], const uint8_t *in, uint8_t *out, size_t n)
{
#ifdef SYNCPLAY_AES_LEGACY
    AES_KEY k;
    size_t i;

    if (AES_set_encrypt_key(key, 128, &k) != 0)
        return -1;
    for (i = 0; i < n; i++)
        AES_encrypt(in + 16 * i, out + 16 * i, &k);
    OPENSSL_cleanse(&k, sizeof(k));
    return 0;
#else
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int length = 0, ok;

    if (ctx == NULL)
        return -1;
    ok = EVP_EncryptInit_ex(ctx, EVP_aes_128_ecb(), NULL, key, NULL) == 1 &&
         EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
         EVP_EncryptUpdate(ctx, out, &length, in, (int)(16 * n)) == 1 &&
         (size_t)length == 16 * n;
    EVP_CIPHER_CTX_free(ctx);
    return ok ? 0 : -1;
#endif
}

int syncplay_aes128_ctr(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in,
                        size_t size, uint8_t *out)
{
    uint8_t counter[16], blocks[16 * 16], stream[16 * 16];
    size_t done = 0, i;
    int failed = 0;

    memcpy(counter, iv, 16);
    while (done < size && !failed) {
        size_t n = (size - done + 15) / 16, b;

        if (n > 16)
            n = 16;
        for (b = 0; b < n; b++) {
            int k;

            memcpy(blocks + 16 * b, counter, 16);
            for (k = 15; k >= 0; k--)
                if (++counter[k] != 0)
                    break;
        }
        if (aes_blocks(key, blocks, stream, n) != 0) {
            failed = 1;
            break;
        }
        for (i = 0; i < 16 * n && done < size; i++, done++)
            out[done] = (uint8_t)(in[done] ^ stream[i]);
    }
    OPENSSL_cleanse(stream, sizeof(stream));
    return failed ? -1 : 0;
}

/* ---- /auth-setup ---- */

static void put_u32(uint8_t *p, size_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

enum syncplay_auth_setup_result syncplay_airplay_auth_setup(
    const uint8_t *body, size_t size, const uint8_t secret[32],
    const struct syncplay_auth_provider *mfi, int mfi_major, uint8_t *out, size_t capacity,
    size_t *written)
{
    uint8_t ours[32], shared[32], hash[32], key[20], iv[20], signature[128];
    size_t certificate_size = 0, signature_size = 0, digest_size;
    enum syncplay_auth_setup_result result = SYNCPLAY_AUTH_SETUP_CRYPTO_FAILED;

    *written = 0;
    if (body == NULL || size != 33 || body[0] != 1)
        return SYNCPLAY_AUTH_SETUP_MALFORMED;
    if (capacity < 40)
        return SYNCPLAY_AUTH_SETUP_TOO_LARGE;
    if (syncplay_x25519(ours, secret, NULL) != 0)
        return SYNCPLAY_AUTH_SETUP_CRYPTO_FAILED;
    if (syncplay_x25519(shared, secret, body + 1) != 0)
        return SYNCPLAY_AUTH_SETUP_WEAK_KEY;
    digest_size = mfi_major == 2 ? 20 : 32;
    if (digest(EVP_sha1(), key, 20, "AES-KEY", 7, shared, 32) != 0 ||
        digest(EVP_sha1(), iv, 20, "AES-IV", 6, shared, 32) != 0 ||
        digest(mfi_major == 2 ? EVP_sha1() : EVP_sha256(), hash, (unsigned)digest_size, ours,
               32, body + 1, 32) != 0)
        goto done;
    /* A provider cannot tell a missing certificate from one larger than the
     * space left; both are no_certificate. */
    if (syncplay_auth_request(mfi, SYNCPLAY_AUTH_READ_CERTIFICATE, NULL, 0, out + 36,
                              capacity - 40, &certificate_size) != SYNCPLAY_AUTH_OK) {
        result = SYNCPLAY_AUTH_SETUP_NO_CERTIFICATE;
        goto done;
    }
    if (syncplay_auth_request(mfi, SYNCPLAY_AUTH_SIGN_CHALLENGE, hash, digest_size, signature,
                              sizeof(signature), &signature_size) != SYNCPLAY_AUTH_OK) {
        result = SYNCPLAY_AUTH_SETUP_SIGN_FAILED;
        goto done;
    }
    if (signature_size > capacity - 40 - certificate_size) {
        result = SYNCPLAY_AUTH_SETUP_TOO_LARGE;
        goto done;
    }
    memcpy(out, ours, 32);
    put_u32(out + 32, certificate_size);
    put_u32(out + 36 + certificate_size, signature_size);
    if (syncplay_aes128_ctr(key, iv, signature, signature_size, out + 40 + certificate_size) != 0)
        goto done;
    *written = 40 + certificate_size + signature_size;
    result = SYNCPLAY_AUTH_SETUP_OK;
done:
    OPENSSL_cleanse(shared, sizeof(shared));
    OPENSSL_cleanse(key, sizeof(key));
    OPENSSL_cleanse(iv, sizeof(iv));
    OPENSSL_cleanse(signature, sizeof(signature));
    if (result != SYNCPLAY_AUTH_SETUP_OK && capacity > 0)
        memset(out, 0, capacity < 40 + certificate_size ? capacity : 40 + certificate_size);
    return result;
}

const char *syncplay_auth_setup_result_name(enum syncplay_auth_setup_result result)
{
    switch (result) {
    case SYNCPLAY_AUTH_SETUP_OK:
        return "ok";
    case SYNCPLAY_AUTH_SETUP_MALFORMED:
        return "malformed";
    case SYNCPLAY_AUTH_SETUP_WEAK_KEY:
        return "weak_key";
    case SYNCPLAY_AUTH_SETUP_NO_CERTIFICATE:
        return "no_certificate";
    case SYNCPLAY_AUTH_SETUP_SIGN_FAILED:
        return "sign_failed";
    case SYNCPLAY_AUTH_SETUP_TOO_LARGE:
        return "too_large";
    default:
        return "crypto_failed";
    }
}

/* ---- /info ---- */

int syncplay_airplay_device_id(const uint8_t public_key[32], char out[18])
{
    uint8_t hash[32];

    if (digest(EVP_sha256(), hash, 32, public_key, 32, "", 0) != 0)
        return -1;
    hash[0] = (uint8_t)((hash[0] & 0xfc) | 0x02);
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", hash[0], hash[1], hash[2], hash[3],
             hash[4], hash[5]);
    return 0;
}

/* DiPlay's CARPLAY_FEATURES without CARPLAY_AUDIO_FEATURES: this receiver
 * declares no audio yet, so the iPhone keeps its audio (on the car's
 * Bluetooth when paired). */
int64_t syncplay_airplay_info_features(void)
{
    return (int64_t)(0x615653aee2ULL & ~0x10004540a00ULL);
}

int64_t syncplay_airplay_info_features_audio(void)
{
    return (int64_t)0x615653aee2ULL;
}

int syncplay_airplay_pcm_format(int64_t bits, int *rate, int *channels)
{
    static const struct { int64_t bit; int rate, channels; } pcm[] = {
        { 0x4, 8000, 1 },   { 0x8, 8000, 2 },   { 0x10, 16000, 1 },  { 0x20, 16000, 2 },
        { 0x40, 24000, 1 }, { 0x80, 24000, 2 }, { 0x100, 32000, 1 }, { 0x200, 32000, 2 },
        { 0x400, 44100, 1 }, { 0x800, 44100, 2 }, { 0x4000, 48000, 1 }, { 0x8000, 48000, 2 }
    };
    unsigned i;

    for (i = 0; i < sizeof(pcm) / sizeof(pcm[0]); i++) {
        if (bits == pcm[i].bit) {
            *rate = pcm[i].rate;
            *channels = pcm[i].channels;
            return 1;
        }
    }
    return 0;
}

static void audio_entry(struct syncplay_bplist *p, int list, int type, const char *audio_type,
                        int latencies)
{
    int d = syncplay_bplist_dict(p, list, NULL);

    syncplay_bplist_int(p, d, "type", type);
    if (latencies) {
        syncplay_bplist_int(p, d, "inputLatencyMicros", 0);
        syncplay_bplist_int(p, d, "outputLatencyMicros", 0);
    }
    if (audio_type != NULL)
        syncplay_bplist_string(p, d, "audioType", audio_type);
    if (!latencies)
        syncplay_bplist_int(p, d, "audioOutputFormats", SYNCPLAY_AIRPLAY_AUDIO_FORMATS);
}

enum {
    STREAM_TYPE_MAIN_SCREEN = 110,
    DISPLAY_FEATURE_KNOBS = 0x02,
    DISPLAY_FEATURE_HIGH_FIDELITY_TOUCH = 0x08,
    TOUCH_CONTACTS = 2
};

static const uint8_t knob_descriptor[] = {
    0x05, 0x01, 0x09, 0x08, 0xa1, 0x01,
    0x05, 0x09, 0x09, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
    0x05, 0x0c, 0x0a, 0x23, 0x02, 0x0a, 0x24, 0x02, 0x95, 0x02, 0x81, 0x02,
    0x95, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02, 0xc0,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0
};

static const uint8_t media_descriptor[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01,
    0x15, 0x00, 0x25, 0x06, 0x05, 0x0c,
    0x0a, 0x00, 0x00, 0x0a, 0xb0, 0x00, 0x0a, 0xb1, 0x00, 0x0a, 0xcd, 0x00,
    0x0a, 0xb5, 0x00, 0x0a, 0xb6, 0x00, 0x0a, 0x9e, 0x02,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x00, 0xc0
};

static const uint8_t telephony_descriptor[] = {
    0x05, 0x0b, 0x09, 0x07, 0xa1, 0x01,
    0x15, 0x00, 0x25, 0x11, 0x05, 0x0b,
    0x09, 0x00, 0x09, 0x20, 0x09, 0x21, 0x09, 0x26, 0x09, 0x2f,
    0x09, 0xb0, 0x09, 0xb1, 0x09, 0xb2, 0x09, 0xb3, 0x09, 0xb4, 0x09, 0xb5,
    0x09, 0xb6, 0x09, 0xb7, 0x09, 0xb8, 0x09, 0xb9, 0x09, 0xba, 0x09, 0xbb,
    0x05, 0x07, 0x09, 0x2a,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x00, 0xc0
};

/* Multitouch: an application collection with one finger collection per
 * contact (identifier, tip switch, 16-bit X and Y up to the display size). */
static size_t touch_descriptor(uint8_t *out, int x_max, int y_max)
{
    static const uint8_t head[] = { 0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01 };
    size_t n = 0;
    int finger;

    memcpy(out, head, sizeof(head));
    n = sizeof(head);
    for (finger = 0; finger < TOUCH_CONTACTS; finger++) {
        const uint8_t collection[] = {
            0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02,
            0x09, 0x38, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
            0x15, 0x00, 0x25, 0x01, 0x09, 0x33, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
            0x95, 0x07, 0x81, 0x03,
            0x05, 0x01, 0x26, (uint8_t)(x_max & 0xff), (uint8_t)((x_max >> 8) & 0xff),
            0x09, 0x30, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
            0x26, (uint8_t)(y_max & 0xff), (uint8_t)((y_max >> 8) & 0xff),
            0x09, 0x31, 0x81, 0x02, 0xc0
        };

        memcpy(out + n, collection, sizeof(collection));
        n += sizeof(collection);
    }
    out[n++] = 0xc0;
    return n;
}

static void hid_device(struct syncplay_bplist *p, int list, const char *uid, const char *name,
                       const uint8_t *descriptor, size_t size, const char *display)
{
    int d = syncplay_bplist_dict(p, list, NULL);

    syncplay_bplist_int(p, d, "hidProductID", 1);
    syncplay_bplist_int(p, d, "hidVendorID", 2);
    syncplay_bplist_int(p, d, "hidCountryCode", 0);
    syncplay_bplist_string(p, d, "uuid", uid);
    syncplay_bplist_string(p, d, "name", name);
    syncplay_bplist_string(p, d, "displayUUID", display);
    syncplay_bplist_data(p, d, "hidDescriptor", descriptor, size);
}

static void resource(struct syncplay_bplist *p, int list, int id)
{
    int d = syncplay_bplist_dict(p, list, NULL);

    syncplay_bplist_int(p, d, "resourceID", id);
    syncplay_bplist_int(p, d, "transferType", 1);
    syncplay_bplist_int(p, d, "transferPriority", 100);
    syncplay_bplist_int(p, d, "takeConstraint", 100);
    syncplay_bplist_int(p, d, "borrowConstraint", 100);
    syncplay_bplist_int(p, d, "unborrowConstraint", 100);
}

static void area(struct syncplay_bplist *p, int d, int width, int height)
{
    syncplay_bplist_int(p, d, "widthPixels", width);
    syncplay_bplist_int(p, d, "heightPixels", height);
    syncplay_bplist_int(p, d, "originXPixels", 0);
    syncplay_bplist_int(p, d, "originYPixels", 0);
}

size_t syncplay_airplay_info_plist(const struct syncplay_airplay_info *info, uint8_t *out,
                                   size_t capacity)
{
    static struct syncplay_bplist p;
    static uint8_t touch[128];
    size_t touch_size;
    int root, list, d, view, safe, states;

    if (info->width <= 0 || info->width > 0xffff || info->height <= 0 || info->height > 0xffff)
        return 0;
    touch_size = touch_descriptor(touch, info->width, info->height);
    syncplay_bplist_init(&p);
    root = syncplay_bplist_dict(&p, -1, NULL);
    syncplay_bplist_string(&p, root, "sourceVersion", info->source_version);
    syncplay_bplist_int(&p, root, "features", info->audio ? syncplay_airplay_info_features_audio()
                                                          : syncplay_airplay_info_features());
    syncplay_bplist_int(&p, root, "statusFlags", 4);
    syncplay_bplist_string(&p, root, "model", info->model);
    syncplay_bplist_string(&p, root, "manufacturer", info->manufacturer);
    syncplay_bplist_string(&p, root, "deviceID", info->device_id);
    list = syncplay_bplist_array(&p, root, "bluetoothIDs");
    syncplay_bplist_string(&p, list, NULL, info->device_id);
    syncplay_bplist_string(&p, root, "name", info->name);
    syncplay_bplist_bool(&p, root, "rightHandDrive", 0);
    syncplay_bplist_bool(&p, root, "keepAliveLowPower", 0);
    syncplay_bplist_bool(&p, root, "keepAliveSendStatsAsBody", 0);

    d = syncplay_bplist_dict(&p, root, "modes");
    list = syncplay_bplist_array(&p, d, "resources");
    resource(&p, list, 1);
    resource(&p, list, 2);
    states = syncplay_bplist_array(&p, d, "appStates");
    d = syncplay_bplist_dict(&p, states, NULL);
    syncplay_bplist_int(&p, d, "appStateID", 2);
    syncplay_bplist_bool(&p, d, "state", 0);
    d = syncplay_bplist_dict(&p, states, NULL);
    syncplay_bplist_int(&p, d, "appStateID", 1);
    syncplay_bplist_int(&p, d, "speechMode", -1);
    d = syncplay_bplist_dict(&p, states, NULL);
    syncplay_bplist_int(&p, d, "appStateID", 3);
    syncplay_bplist_bool(&p, d, "state", 0);

    if (info->audio) {
        list = syncplay_bplist_array(&p, root, "audioLatencies");
        audio_entry(&p, list, 100, NULL, 1);
        audio_entry(&p, list, 100, "default", 1);
        audio_entry(&p, list, 100, "media", 1);
        audio_entry(&p, list, 100, "alert", 1);
        audio_entry(&p, list, 101, NULL, 1);
        audio_entry(&p, list, 101, "default", 1);
        list = syncplay_bplist_array(&p, root, "audioFormats");
        audio_entry(&p, list, 100, "compatibility", 0);
        audio_entry(&p, list, 101, "compatibility", 0);
        audio_entry(&p, list, 100, "default", 0);
        audio_entry(&p, list, 100, "alert", 0);
        audio_entry(&p, list, 100, "media", 0);
        audio_entry(&p, list, 101, "default", 0);
    }
    list = syncplay_bplist_array(&p, root, "extendedFeatures");
    syncplay_bplist_string(&p, list, NULL, "vocoderInfo");
    syncplay_bplist_string(&p, list, NULL, "enhancedRequestCarUI");

    list = syncplay_bplist_array(&p, root, "displays");
    d = syncplay_bplist_dict(&p, list, NULL);
    syncplay_bplist_string(&p, d, "uuid", info->display_uuid);
    syncplay_bplist_int(&p, d, "type", STREAM_TYPE_MAIN_SCREEN);
    syncplay_bplist_int(&p, d, "maxFPS", info->fps);
    syncplay_bplist_int(&p, d, "widthPixels", info->width);
    syncplay_bplist_int(&p, d, "heightPixels", info->height);
    syncplay_bplist_int(&p, d, "widthPhysical", info->width_mm);
    syncplay_bplist_int(&p, d, "heightPhysical", info->height_mm);
    syncplay_bplist_int(&p, d, "features",
                       DISPLAY_FEATURE_HIGH_FIDELITY_TOUCH | DISPLAY_FEATURE_KNOBS);
    syncplay_bplist_int(&p, d, "primaryInputDevice", 1);
    syncplay_bplist_int(&p, d, "uiAppearanceMode", 0);
    syncplay_bplist_int(&p, d, "uiAppearanceSetting", 0);
    syncplay_bplist_int(&p, d, "mapAppearanceMode", 0);
    syncplay_bplist_int(&p, d, "mapAppearanceSetting", 0);
    view = syncplay_bplist_array(&p, d, "viewAreas");
    view = syncplay_bplist_dict(&p, view, NULL);
    area(&p, view, info->width, info->height);
    safe = syncplay_bplist_dict(&p, view, "safeArea");
    area(&p, safe, info->width, info->height);
    syncplay_bplist_bool(&p, safe, "drawUIOutsideSafeArea", 1);
    syncplay_bplist_int(&p, d, "initialViewArea", 0);

    list = syncplay_bplist_array(&p, root, "hidDevices");
    hid_device(&p, list, "2a2a2a2a", "SyncPlay Touchscreen", touch, touch_size,
               info->display_uuid);
    hid_device(&p, list, "2a2a2a2b", "SyncPlay Knob", knob_descriptor, sizeof(knob_descriptor),
               info->display_uuid);
    hid_device(&p, list, "2a2a2a2c", "SyncPlay Media", media_descriptor,
               sizeof(media_descriptor), info->display_uuid);
    hid_device(&p, list, "2a2a2a2d", "SyncPlay Telephony", telephony_descriptor,
               sizeof(telephony_descriptor), info->display_uuid);
    return syncplay_bplist_write(&p, root, out, capacity);
}

/* ---- session SETUP ---- */

size_t syncplay_airplay_setup_session_plist(int timing_port, int event_port,
                                            int keep_alive_port, uint8_t *out,
                                            size_t capacity)
{
    static struct syncplay_bplist p;
    int root, list;

    if (timing_port <= 0 || timing_port > 0xffff || event_port <= 0 || event_port > 0xffff ||
        keep_alive_port > 0xffff)
        return 0;
    syncplay_bplist_init(&p);
    root = syncplay_bplist_dict(&p, -1, NULL);
    syncplay_bplist_int(&p, root, "timingPort", timing_port);
    syncplay_bplist_int(&p, root, "eventPort", event_port);
    if (keep_alive_port > 0)
        syncplay_bplist_int(&p, root, "keepAlivePort", keep_alive_port);
    list = syncplay_bplist_array(&p, root, "enabledFeatures");
    syncplay_bplist_string(&p, list, NULL, "iAPChannel");
    syncplay_bplist_string(&p, list, NULL, "viewAreas");
    return syncplay_bplist_write(&p, root, out, capacity);
}

/* ---- timing ---- */

static void put_u64(uint8_t *p, uint64_t value)
{
    int i;

    for (i = 0; i < 8; i++)
        p[i] = (uint8_t)(value >> (56 - 8 * i));
}

static uint64_t get_u64(const uint8_t *p)
{
    uint64_t value = 0;
    int i;

    for (i = 0; i < 8; i++)
        value = (value << 8) | p[i];
    return value;
}

static void timing_head(uint8_t out[32], unsigned type)
{
    memset(out, 0, 32);
    out[0] = 0x80;
    out[1] = (uint8_t)type;
    out[3] = 0x07;
}

void syncplay_timing_request(uint8_t out[32], uint64_t transmit)
{
    timing_head(out, SYNCPLAY_TIMING_REQUEST);
    put_u64(out + 24, transmit);
}

int syncplay_timing_answer(const uint8_t *packet, size_t size, uint64_t receive, uint64_t transmit,
                           uint8_t out[32])
{
    if (packet == NULL || size < SYNCPLAY_TIMING_PACKET || packet[1] != SYNCPLAY_TIMING_REQUEST)
        return -1;
    timing_head(out, SYNCPLAY_TIMING_RESPONSE);
    memcpy(out + 8, packet + 24, 8);
    put_u64(out + 16, receive);
    put_u64(out + 24, transmit);
    return 0;
}

int syncplay_timing_read_response(const uint8_t *packet, size_t size, uint64_t *originate,
                                  uint64_t *receive, uint64_t *transmit)
{
    if (packet == NULL || size < SYNCPLAY_TIMING_PACKET || packet[1] != SYNCPLAY_TIMING_RESPONSE)
        return -1;
    *originate = get_u64(packet + 8);
    *receive = get_u64(packet + 16);
    *transmit = get_u64(packet + 24);
    return 0;
}

/* An NTP64 difference (two's complement) in microseconds. */
static int64_t ntp_us(uint64_t difference)
{
    int64_t signed_difference = (int64_t)difference;
    int negative = signed_difference < 0;
    uint64_t magnitude = negative ? (uint64_t)0 - difference : difference;
    uint64_t us = (magnitude >> 32) * 1000000u + (((magnitude & 0xffffffffu) * 1000000u) >> 32);

    return negative ? -(int64_t)us : (int64_t)us;
}

void syncplay_timing_measure(uint64_t t1, uint64_t t2, uint64_t t3, uint64_t t4,
                             int64_t *rtt_us, int64_t *offset_us)
{
    *rtt_us = ntp_us((t4 - t1) - (t3 - t2));
    *offset_us = (ntp_us(t2 - t1) + ntp_us(t3 - t4)) / 2;
}

void syncplay_airplay_touch_report(const struct syncplay_touch_contact *contacts, unsigned count,
                                   int width, int height, uint8_t out[SYNCPLAY_TOUCH_REPORT])
{
    unsigned i;

    memset(out, 0, SYNCPLAY_TOUCH_REPORT);
    out[0] = 0;
    out[6] = 1;
    for (i = 0; i < count; i++) {
        const struct syncplay_touch_contact *c = &contacts[i];
        uint8_t *slot;
        int x, y;

        if (c->slot < 0 || c->slot >= SYNCPLAY_TOUCH_SLOTS)
            continue;
        x = c->x < 0 ? 0 : c->x >= width ? width - 1 : c->x;
        y = c->y < 0 ? 0 : c->y >= height ? height - 1 : c->y;
        slot = out + 6 * c->slot;
        slot[1] = c->down ? 1 : 0;
        slot[2] = (uint8_t)(x & 0xff);
        slot[3] = (uint8_t)((x >> 8) & 0xff);
        slot[4] = (uint8_t)(y & 0xff);
        slot[5] = (uint8_t)((y >> 8) & 0xff);
    }
}

size_t syncplay_airplay_hid_command(const char *uuid, const uint8_t *report, size_t size,
                                    uint8_t *out, size_t capacity)
{
    static struct syncplay_bplist p;
    int root;

    syncplay_bplist_init(&p);
    root = syncplay_bplist_dict(&p, -1, NULL);
    syncplay_bplist_string(&p, root, "type", "hidSendReport");
    syncplay_bplist_string(&p, root, "uuid", uuid);
    syncplay_bplist_data(&p, root, "hidReport", report, size);
    return syncplay_bplist_write(&p, root, out, capacity);
}

size_t syncplay_airplay_keyframe_command(const char *display_uuid, uint8_t *out, size_t capacity)
{
    static struct syncplay_bplist p;
    int root, params;

    syncplay_bplist_init(&p);
    root = syncplay_bplist_dict(&p, -1, NULL);
    syncplay_bplist_string(&p, root, "type", "forceKeyFrame");
    params = syncplay_bplist_dict(&p, root, "params");
    syncplay_bplist_string(&p, params, "uuid", display_uuid);
    return syncplay_bplist_write(&p, root, out, capacity);
}

size_t syncplay_airplay_setup_audio_plist(const struct syncplay_airplay_audio_answer *answers,
                                          unsigned count, uint8_t *out, size_t capacity)
{
    static struct syncplay_bplist p;
    int root, list, d;
    unsigned i;

    syncplay_bplist_init(&p);
    root = syncplay_bplist_dict(&p, -1, NULL);
    list = syncplay_bplist_array(&p, root, "streams");
    for (i = 0; i < count; i++) {
        if (answers[i].data_port <= 0 || answers[i].data_port > 0xffff ||
            answers[i].control_port <= 0 || answers[i].control_port > 0xffff)
            return 0;
        d = syncplay_bplist_dict(&p, list, NULL);
        syncplay_bplist_int(&p, d, "type", answers[i].type);
        syncplay_bplist_int(&p, d, "dataPort", answers[i].data_port);
        syncplay_bplist_int(&p, d, "controlPort", answers[i].control_port);
        syncplay_bplist_int(&p, d, "streamConnectionID", answers[i].connection_id);
    }
    return syncplay_bplist_write(&p, root, out, capacity);
}

size_t syncplay_airplay_setup_streams_plist(const int *types, const int *ports, unsigned count,
                                            uint8_t *out, size_t capacity)
{
    static struct syncplay_bplist p;
    int root, list, d;
    unsigned i;

    syncplay_bplist_init(&p);
    root = syncplay_bplist_dict(&p, -1, NULL);
    list = syncplay_bplist_array(&p, root, "streams");
    for (i = 0; i < count; i++) {
        if (ports[i] <= 0 || ports[i] > 0xffff)
            return 0;
        d = syncplay_bplist_dict(&p, list, NULL);
        syncplay_bplist_int(&p, d, "type", types[i]);
        syncplay_bplist_int(&p, d, "dataPort", ports[i]);
    }
    return syncplay_bplist_write(&p, root, out, capacity);
}
