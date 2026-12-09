/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * core/airplay-pairing.c (the accessory) against tests/airplay-controller.c
 * (an independent controller on OpenSSL 3): TLV8 fragments, the identity
 * file, pair-setup, pair-verify, the control channel, and rejections. */
#include "airplay-controller.h"
#include "airplay-pairing.h"

#include <stdio.h>
#include <string.h>

#include <openssl/rand.h>

static int failures;

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);          \
            failures++;                                                                        \
        }                                                                                      \
    } while (0)

static int test_random(uint8_t *out, size_t size)
{
    return RAND_bytes(out, (int)size) == 1 ? 0 : -1;
}

static void test_tlv(void)
{
    uint8_t value[600], out[700], back[600];
    size_t used, i;

    for (i = 0; i < sizeof(value); i++)
        value[i] = (uint8_t)i;
    used = syncplay_tlv8_put(out, 0, sizeof(out), 3, value, sizeof(value));
    CHECK(used == 600 + 3 * 2);
    used = syncplay_tlv8_put(out, used, sizeof(out), 6, (const uint8_t *)"\x02", 1);
    CHECK(syncplay_tlv8_get(out, used, 3, back, sizeof(back)) == 600);
    CHECK(memcmp(back, value, 600) == 0);
    CHECK(syncplay_tlv8_get(out, used, 3, back, 599) == -1);
    CHECK(syncplay_tlv8_get(out, used, 9, back, sizeof(back)) == -1);
    CHECK(syncplay_tlv8_put(out, 0, 100, 3, value, 200) == 0);
}

static void test_identity(struct syncplay_airplay_identity *identity)
{
    struct syncplay_airplay_identity loaded;
    uint8_t data[1024];
    size_t size;

    CHECK(syncplay_airplay_identity_generate(identity, test_random) == 0);
    CHECK(strlen(identity->pairing_id) == 36 && identity->pairing_id[14] == '4');
    size = syncplay_airplay_identity_save(identity, data, sizeof(data));
    CHECK(size == 5 + 32 + 36 + 1);
    CHECK(syncplay_airplay_identity_load(&loaded, data, size) == 0);
    CHECK(memcmp(loaded.public_key, identity->public_key, 32) == 0);
    CHECK(strcmp(loaded.pairing_id, identity->pairing_id) == 0);
    data[0] ^= 1;
    CHECK(syncplay_airplay_identity_load(&loaded, data, size) != 0);
    data[0] ^= 1;
    CHECK(syncplay_airplay_identity_load(&loaded, data, size - 1) != 0);
}

/* Full pair-setup; returns 0 when every step went as expected. */
static int setup(struct syncplay_pairing *p, struct airplay_controller *c)
{
    uint8_t request[1200], response[1200];
    size_t request_size, response_size;

    request_size = controller_setup_m1(c, request, sizeof(request));
    if (syncplay_pair_setup(p, request, request_size, response, sizeof(response),
                            &response_size) != SYNCPLAY_PAIRING_SETUP_M2_SENT)
        return -1;
    request_size = controller_setup_m3(c, response, response_size, request, sizeof(request));
    if (request_size == 0)
        return -2;
    if (syncplay_pair_setup(p, request, request_size, response, sizeof(response),
                            &response_size) != SYNCPLAY_PAIRING_SETUP_M4_SENT)
        return -3;
    request_size = controller_setup_m5(c, response, response_size, request, sizeof(request));
    if (request_size == 0)
        return -4;
    if (syncplay_pair_setup(p, request, request_size, response, sizeof(response),
                            &response_size) != SYNCPLAY_PAIRING_SETUP_M6_SENT)
        return -5;
    return controller_setup_m6(c, response, response_size) == 0 ? 0 : -6;
}

static int verify(struct syncplay_pairing *p, struct airplay_controller *c)
{
    uint8_t request[600], response[600];
    size_t request_size, response_size;
    enum syncplay_pairing_event event;

    request_size = controller_verify_m1(c, request, sizeof(request));
    if (syncplay_pair_verify(p, request, request_size, response, sizeof(response),
                             &response_size) != SYNCPLAY_PAIRING_VERIFY_M2_SENT)
        return -1;
    request_size = controller_verify_m3(c, response, response_size, request, sizeof(request));
    if (request_size == 0)
        return -2;
    event = syncplay_pair_verify(p, request, request_size, response, sizeof(response),
                                 &response_size);
    if (event == SYNCPLAY_PAIRING_VERIFY_UNKNOWN_CONTROLLER)
        return -10;
    if (event != SYNCPLAY_PAIRING_VERIFY_M4_SENT)
        return -3;
    return controller_verify_m4(c, response, response_size) == 0 ? 0 : -4;
}

static void test_pairing(struct syncplay_airplay_identity *identity)
{
    struct syncplay_pairing p;
    struct airplay_controller c, stranger, wrong;
    struct syncplay_control_cipher cipher;
    struct syncplay_airplay_identity reloaded;
    uint8_t buffer[4096], plain[4096], data[1024], m1[64], response[1200], m3[1200];
    const char *request = "GET /info RTSP/1.0\r\nCSeq: 3\r\n\r\n";
    size_t size, plain_size, m1_size, response_size, m3_size;
    long used;
    int i;

    controller_init(&c, 0x31, "3939");
    syncplay_pairing_init(&p, identity, test_random);
    CHECK(setup(&p, &c) == 0);
    CHECK(p.m1_method == 0 && p.m1_flags == -1);
    CHECK(identity->controller_count == 1 && p.identity_changed);
    CHECK(strcmp(identity->controllers[0].id, c.id) == 0);
    CHECK(memcmp(identity->controllers[0].public_key, c.ltpk, 32) == 0);
    CHECK(memcmp(c.accessory_ltpk, identity->public_key, 32) == 0);
    CHECK(strcmp(c.accessory_id, identity->pairing_id) == 0);
    CHECK(verify(&p, &c) == 0);
    CHECK(p.verified);

    /* The control channel both ways, with several frames. */
    syncplay_control_cipher_init(&cipher, p.read_key, p.write_key);
    size = 0;
    for (i = 0; i < 3; i++)
        size += controller_encrypt(&c, (const uint8_t *)request, strlen(request), buffer + size,
                                   sizeof(buffer) - size);
    used = syncplay_control_decrypt(&cipher, buffer, size - 5, plain, sizeof(plain), &plain_size);
    CHECK(used == (long)(size / 3 * 2) && plain_size == 2 * strlen(request));
    used = syncplay_control_decrypt(&cipher, buffer + used, size - (size_t)used, plain,
                                    sizeof(plain), &plain_size);
    CHECK(used == (long)(size / 3) && plain_size == strlen(request));
    CHECK(memcmp(plain, request, strlen(request)) == 0);
    memset(data, 'x', sizeof(data));
    size = syncplay_control_encrypt(&cipher, data, sizeof(data), buffer, sizeof(buffer));
    CHECK(size == sizeof(data) + 18);
    size += syncplay_control_encrypt(&cipher, data, 476, buffer + size, sizeof(buffer) - size);
    CHECK(controller_decrypt(&c, buffer, size, plain, sizeof(plain), &plain_size) == (long)size);
    buffer[5] ^= 1;
    CHECK(syncplay_control_decrypt(&cipher, buffer, size, plain, sizeof(plain), &plain_size) ==
          -1);

    /* The event channel (revision 27) both ways, with its own keys. */
    {
        struct syncplay_control_cipher events;
        uint8_t event_read[32], event_write[32];

        CHECK(syncplay_pairing_event_keys(&p, event_read, event_write) == 0);
        CHECK(memcmp(event_read, p.read_key, 32) != 0 && memcmp(event_write, p.write_key, 32) != 0);
        syncplay_control_cipher_init(&events, event_read, event_write);
        controller_event_keys(&c);
        size = controller_event_encrypt(&c, (const uint8_t *)request, strlen(request), buffer,
                                        sizeof(buffer));
        CHECK(syncplay_control_decrypt(&events, buffer, size, plain, sizeof(plain), &plain_size) ==
                  (long)size &&
              plain_size == strlen(request) && memcmp(plain, request, plain_size) == 0);
        size = syncplay_control_encrypt(&events, data, 100, buffer, sizeof(buffer));
        CHECK(controller_event_decrypt(&c, buffer, size, plain, sizeof(plain), &plain_size) ==
                  (long)size &&
              plain_size == 100);
        /* The control keys do not open event frames. */
        size = controller_event_encrypt(&c, (const uint8_t *)request, strlen(request), buffer,
                                        sizeof(buffer));
        syncplay_control_cipher_init(&cipher, p.read_key, p.write_key);
        CHECK(syncplay_control_decrypt(&cipher, buffer, size, plain, sizeof(plain), &plain_size) ==
              -1);
        syncplay_pairing_init(&p, identity, test_random);
        CHECK(syncplay_pairing_event_keys(&p, event_read, event_write) == -1);
        CHECK(verify(&p, &c) == 0);
    }

    /* Saved and reloaded: the same controller verifies on a new session. */
    size = syncplay_airplay_identity_save(identity, data, sizeof(data));
    CHECK(size > 0 && syncplay_airplay_identity_load(&reloaded, data, size) == 0);
    CHECK(reloaded.controller_count == 1);
    syncplay_pairing_init(&p, &reloaded, test_random);
    CHECK(verify(&p, &c) == 0);

    /* A controller the accessory never paired with. */
    controller_init(&stranger, 0x52, "3939");
    stranger.accessory_known = 1;
    memcpy(stranger.accessory_ltpk, identity->public_key, 32);
    syncplay_pairing_init(&p, &reloaded, test_random);
    CHECK(verify(&p, &stranger) == -10);

    /* The wrong setup code: the proof is refused with error 2. */
    controller_init(&wrong, 0x33, "1234");
    syncplay_pairing_init(&p, identity, test_random);
    m1_size = controller_setup_m1(&wrong, m1, sizeof(m1));
    CHECK(syncplay_pair_setup(&p, m1, m1_size, response, sizeof(response), &response_size) ==
          SYNCPLAY_PAIRING_SETUP_M2_SENT);
    m3_size = controller_setup_m3(&wrong, response, response_size, m3, sizeof(m3));
    CHECK(syncplay_pair_setup(&p, m3, m3_size, response, sizeof(response), &response_size) ==
          SYNCPLAY_PAIRING_SETUP_PROOF_REJECTED);
    CHECK(controller_error(response, response_size) == 2);

    /* M3 out of order, and a tampered M5. */
    syncplay_pairing_init(&p, identity, test_random);
    CHECK(syncplay_pair_setup(&p, m3, m3_size, response, sizeof(response), &response_size) ==
          SYNCPLAY_PAIRING_UNEXPECTED);
    controller_init(&wrong, 0x34, "3939");
    m1_size = controller_setup_m1(&wrong, m1, sizeof(m1));
    syncplay_pair_setup(&p, m1, m1_size, response, sizeof(response), &response_size);
    m3_size = controller_setup_m3(&wrong, response, response_size, m3, sizeof(m3));
    CHECK(syncplay_pair_setup(&p, m3, m3_size, response, sizeof(response), &response_size) ==
          SYNCPLAY_PAIRING_SETUP_M4_SENT);
    m3_size = controller_setup_m5(&wrong, response, response_size, m3, sizeof(m3));
    m3[m3_size - 3] ^= 1;
    CHECK(syncplay_pair_setup(&p, m3, m3_size, response, sizeof(response), &response_size) ==
          SYNCPLAY_PAIRING_SETUP_M5_REJECTED);
}

int main(void)
{
    struct syncplay_airplay_identity identity;

    test_tlv();
    test_identity(&identity);
    test_pairing(&identity);
    if (failures != 0) {
        fprintf(stderr, "%d AirPlay pairing checks failed\n", failures);
        return 1;
    }
    printf("AirPlay pairing fixture passed TLV8 fragments, the identity file, pair-setup, "
           "pair-verify, reload, the control channel and rejections against an independent "
           "controller.\n");
    return 0;
}
