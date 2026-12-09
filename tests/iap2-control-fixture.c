/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Synthetic checks for core/iap2-control.c: the IdentificationInformation
 * layout, parameter parsing and IdentificationRejected handling. */
#include "iap2-control.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(condition)                                                             \
    do {                                                                             \
        if (!(condition)) {                                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

static const struct syncplay_iap2_identity identity = {
    "SyncPlay", "SyncPlay APIM", "SyncPlay", "SYNCPLAY-TEST", "0.17", "1.0", "fr",
    "com.syncplay.apim", 3
};

static int find(const uint8_t *parameters, size_t size, uint16_t id,
                struct syncplay_iap2_parameter *found)
{
    struct syncplay_iap2_parameter parameter;
    size_t offset = 0;

    while (syncplay_iap2_parameter_next(parameters, size, &offset, &parameter) == 1) {
        if (parameter.id == id) {
            *found = parameter;
            return 1;
        }
    }
    return 0;
}

static int list_has(const struct syncplay_iap2_parameter *list, uint16_t id)
{
    size_t i;

    for (i = 0; i + 1 < list->size; i += 2) {
        if (((list->data[i] << 8) | list->data[i + 1]) == id)
            return 1;
    }
    return 0;
}

static void test_identification(void)
{
    static const uint16_t expected_order[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 13, 16, 30 };
    static const uint16_t omitted[] = { 0x4301, 0x4300 };
    uint8_t message[2048], retry[2048];
    struct syncplay_iap2_message parsed;
    struct syncplay_iap2_parameter parameter, inner;
    size_t size = syncplay_iap2_identification(&identity, NULL, 0, message, sizeof(message));
    size_t retry_size, offset = 0, index = 0;

    CHECK(size > 200);
    CHECK(message[0] == 0x40 && message[1] == 0x40);
    CHECK(((message[2] << 8) | message[3]) == (int)size);
    CHECK(message[4] == 0x1d && message[5] == 0x01);
    /* The first parameter is the name: length 13, id 0, "SyncPlay" and NUL. */
    CHECK(memcmp(message + 6, "\x00\x0d\x00\x00SyncPlay\x00", 13) == 0);
    CHECK(syncplay_iap2_message_parse(message, size, &parsed) == 0);
    CHECK(parsed.id == SYNCPLAY_IAP2_IDENTIFICATION_INFORMATION);
    while (syncplay_iap2_parameter_next(parsed.parameters, parsed.parameters_size, &offset,
                                        &parameter) == 1) {
        CHECK(index < sizeof(expected_order) / sizeof(expected_order[0]) &&
              parameter.id == expected_order[index]);
        index++;
    }
    CHECK(index == sizeof(expected_order) / sizeof(expected_order[0]));
    CHECK(offset == parsed.parameters_size);

    CHECK(find(parsed.parameters, parsed.parameters_size, 6, &parameter));
    CHECK(parameter.size == 28 && list_has(&parameter, 0xaa01) && list_has(&parameter, 0x4301));
    CHECK(find(parsed.parameters, parsed.parameters_size, 7, &parameter));
    CHECK(parameter.size == 28 && list_has(&parameter, 0xaa00) && list_has(&parameter, 0x4300));
    CHECK(find(parsed.parameters, parsed.parameters_size, 8, &parameter));
    CHECK(parameter.size == 1 && parameter.data[0] == 2);
    CHECK(find(parsed.parameters, parsed.parameters_size, 9, &parameter));
    CHECK(parameter.size == 2 && parameter.data[0] == 0 && parameter.data[1] == 20);
    CHECK(find(parsed.parameters, parsed.parameters_size, 12, &parameter));
    CHECK(parameter.size == 3 && memcmp(parameter.data, "fr", 3) == 0);
    CHECK(find(parsed.parameters, parsed.parameters_size, 10, &parameter));
    CHECK(find(parameter.data, parameter.size, 1, &inner) && inner.size == 18 &&
          memcmp(inner.data, "com.syncplay.apim", 18) == 0);
    CHECK(find(parsed.parameters, parsed.parameters_size, 16, &parameter));
    CHECK(find(parameter.data, parameter.size, 1, &inner) &&
          memcmp(inner.data, "USBHostTransport", 17) == 0);
    CHECK(find(parameter.data, parameter.size, 2, &inner) && inner.size == 0);
    CHECK(find(parameter.data, parameter.size, 3, &inner) && inner.size == 1 && inner.data[0] == 3);
    CHECK(find(parameter.data, parameter.size, 4, &inner) && inner.size == 0);
    CHECK(find(parsed.parameters, parsed.parameters_size, 30, &parameter));
    CHECK(find(parameter.data, parameter.size, 8, &inner) && inner.size == 2 && inner.data[1] == 8);

    retry_size = syncplay_iap2_identification(&identity, omitted, 2, retry, sizeof(retry));
    CHECK(retry_size == size - 4);
    CHECK(syncplay_iap2_message_parse(retry, retry_size, &parsed) == 0);
    CHECK(find(parsed.parameters, parsed.parameters_size, 6, &parameter) && parameter.size == 26 &&
          !list_has(&parameter, 0x4301));
    CHECK(find(parsed.parameters, parsed.parameters_size, 7, &parameter) && parameter.size == 26 &&
          !list_has(&parameter, 0x4300));

    {
        struct syncplay_iap2_identity bad = identity;

        bad.name = "";
        CHECK(syncplay_iap2_identification(&bad, NULL, 0, message, sizeof(message)) == 0);
        bad = identity;
        bad.serial = "a\nb";
        CHECK(syncplay_iap2_identification(&bad, NULL, 0, message, sizeof(message)) == 0);
    }
    CHECK(syncplay_iap2_identification(&identity, NULL, 0, message, 100) == 0);
}

static void test_parsing(void)
{
    static const uint8_t start[] = { 0x40, 0x40, 0x00, 0x06, 0x1d, 0x00 };
    static const uint8_t bad_length[] = { 0x40, 0x40, 0x00, 0x07, 0x1d, 0x00 };
    static const uint8_t bad_start[] = { 0x40, 0x41, 0x00, 0x06, 0x1d, 0x00 };
    static const uint8_t truncated_parameter[] = { 0x40, 0x40, 0x00, 0x0b, 0x1d, 0x03,
                                                   0x00, 0x08, 0x00, 0x06, 0x43 };
    struct syncplay_iap2_message message;
    struct syncplay_iap2_parameter parameter;
    struct syncplay_iap2_rejection rejection;
    size_t offset = 0;

    CHECK(syncplay_iap2_message_parse(start, sizeof(start), &message) == 0);
    CHECK(message.id == SYNCPLAY_IAP2_START_IDENTIFICATION && message.parameters_size == 0);
    CHECK(syncplay_iap2_parameter_next(message.parameters, 0, &offset, &parameter) == 0);
    CHECK(syncplay_iap2_message_parse(bad_length, sizeof(bad_length), &message) == -1);
    CHECK(syncplay_iap2_message_parse(bad_start, sizeof(bad_start), &message) == -1);
    CHECK(syncplay_iap2_message_parse(start, 5, &message) == -1);
    CHECK(syncplay_iap2_message_parse(truncated_parameter, sizeof(truncated_parameter), &message) == 0);
    offset = 0;
    CHECK(syncplay_iap2_parameter_next(message.parameters, message.parameters_size, &offset,
                                       &parameter) == -1);
    CHECK(syncplay_iap2_rejection_parse(&message, &rejection) == 0 && rejection.malformed);
    CHECK(!syncplay_iap2_rejection_omittable(&rejection));
}

static void test_rejections(void)
{
    /* Older iOS: only the CarPlay pair is unknown. */
    static const uint8_t carplay[] = { 0x40, 0x40, 0x00, 0x12, 0x1d, 0x03,
                                       0x00, 0x06, 0x00, 0x06, 0x43, 0x01,
                                       0x00, 0x06, 0x00, 0x07, 0x43, 0x00 };
    /* The name was refused: not fixable by omission. */
    static const uint8_t name[] = { 0x40, 0x40, 0x00, 0x0a, 0x1d, 0x03, 0x00, 0x04, 0x00, 0x00 };
    /* An authentication message was refused: not omittable. */
    static const uint8_t authentication[] = { 0x40, 0x40, 0x00, 0x0c, 0x1d, 0x03,
                                              0x00, 0x06, 0x00, 0x07, 0xaa, 0x00 };
    /* An odd-length list is malformed. */
    static const uint8_t odd[] = { 0x40, 0x40, 0x00, 0x0b, 0x1d, 0x03,
                                   0x00, 0x05, 0x00, 0x06, 0x43 };
    struct syncplay_iap2_message message;
    struct syncplay_iap2_rejection rejection;

    CHECK(syncplay_iap2_message_parse(carplay, sizeof(carplay), &message) == 0);
    CHECK(syncplay_iap2_rejection_parse(&message, &rejection) == 0);
    CHECK(rejection.parameter_count == 2 && rejection.parameter_ids[0] == 6 &&
          rejection.parameter_ids[1] == 7);
    CHECK(rejection.message_count == 2 && rejection.message_ids[0] == 0x4301 &&
          rejection.message_ids[1] == 0x4300 && !rejection.malformed);
    CHECK(syncplay_iap2_rejection_omittable(&rejection));

    CHECK(syncplay_iap2_message_parse(name, sizeof(name), &message) == 0);
    CHECK(syncplay_iap2_rejection_parse(&message, &rejection) == 0);
    CHECK(rejection.parameter_count == 1 && rejection.parameter_ids[0] == 0);
    CHECK(!syncplay_iap2_rejection_omittable(&rejection));

    CHECK(syncplay_iap2_message_parse(authentication, sizeof(authentication), &message) == 0);
    CHECK(syncplay_iap2_rejection_parse(&message, &rejection) == 0);
    CHECK(!syncplay_iap2_rejection_omittable(&rejection));

    CHECK(syncplay_iap2_message_parse(odd, sizeof(odd), &message) == 0);
    CHECK(syncplay_iap2_rejection_parse(&message, &rejection) == 0 && rejection.malformed);
    CHECK(!syncplay_iap2_rejection_omittable(&rejection));
}

static void test_single_parameter(void)
{
    static const uint8_t signature[64] = { 1, 2, 3 };
    static uint8_t big[70000], big_output[70100];
    uint8_t message[128];
    struct syncplay_iap2_message parsed;
    struct syncplay_iap2_parameter parameter;
    size_t size = syncplay_iap2_single_parameter(0xaa03, 0, signature, sizeof(signature), message,
                                                 sizeof(message));

    CHECK(size == 6 + 4 + 64);
    CHECK(memcmp(message, "\x40\x40\x00\x4a\xaa\x03\x00\x44\x00\x00\x01\x02\x03", 13) == 0);
    CHECK(syncplay_iap2_message_parse(message, size, &parsed) == 0 && parsed.id == 0xaa03);
    CHECK(syncplay_iap2_parameter_find(&parsed, 0, &parameter) == 1 && parameter.size == 64 &&
          memcmp(parameter.data, signature, 64) == 0);
    CHECK(syncplay_iap2_parameter_find(&parsed, 1, &parameter) == 0);
    CHECK(syncplay_iap2_single_parameter(0xaa03, 0, signature, sizeof(signature), message, 60) == 0);
    /* A certificate too large for the 16-bit message length. */
    CHECK(syncplay_iap2_single_parameter(0xaa01, 0, big, 65526, big_output, sizeof(big_output)) == 0);
    CHECK(syncplay_iap2_single_parameter(0xaa01, 0, big, 65525, big_output, sizeof(big_output)) ==
          65535);
}

static void test_bring_up(void)
{
    static const uint8_t power[] = { 0x40, 0x40, 0x00, 0x11, 0xae, 0x03, 0x00, 0x06, 0x00, 0x00,
                                     0x03, 0xe8, 0x00, 0x05, 0x00, 0x01, 0x01 };
    static const uint8_t start_power[] = { 0x40, 0x40, 0x00, 0x12, 0xae, 0x00, 0x00, 0x04, 0x00, 0x04,
                                           0x00, 0x04, 0x00, 0x05, 0x00, 0x04, 0x00, 0x06 };
    static const uint16_t ids[] = { 0x5000, 0x5200, 0xae00, 0x4157, 0x4154 };
    static const size_t sizes[] = { 46, 20, 18, 18, 30 };
    uint8_t message[128];
    struct syncplay_iap2_message parsed;
    unsigned i;

    CHECK(syncplay_iap2_power_source_update(1000, 1, message, sizeof(message)) == sizeof(power));
    CHECK(memcmp(message, power, sizeof(power)) == 0);
    CHECK(syncplay_iap2_power_source_update(70000, 1, message, sizeof(message)) == 0);
    CHECK(syncplay_iap2_power_source_update(1000, 1, message, 10) == 0);
    for (i = 0; i < SYNCPLAY_IAP2_SUBSCRIPTION_COUNT; i++) {
        size_t size = syncplay_iap2_subscription(i, message, sizeof(message));

        CHECK(size == sizes[i]);
        CHECK(syncplay_iap2_message_parse(message, size, &parsed) == 0 && parsed.id == ids[i]);
    }
    CHECK(syncplay_iap2_subscription(2, message, sizeof(message)) == sizeof(start_power));
    CHECK(memcmp(message, start_power, sizeof(start_power)) == 0);
    CHECK(syncplay_iap2_subscription(SYNCPLAY_IAP2_SUBSCRIPTION_COUNT, message, sizeof(message)) == 0);
}

static void test_availability(void)
{
    /* Wired group: available 1 and a four-byte USB identifier "ABC". */
    static const uint8_t wired[] = { 0x40, 0x40, 0x00, 0x17, 0x43, 0x00, 0x00, 0x11, 0x00, 0x00,
                                     0x00, 0x05, 0x00, 0x00, 0x01,
                                     0x00, 0x08, 0x00, 0x01, 'A', 'B', 'C', 0x00 };
    /* Wireless 0, theme assets 1, no wired group. */
    static const uint8_t other[] = { 0x40, 0x40, 0x00, 0x18, 0x43, 0x00,
                                     0x00, 0x09, 0x00, 0x01, 0x00, 0x05, 0x00, 0x00, 0x00,
                                     0x00, 0x09, 0x00, 0x02, 0x00, 0x05, 0x00, 0x00, 0x01 };
    /* Availability 2 is not a boolean. */
    static const uint8_t bad[] = { 0x40, 0x40, 0x00, 0x0f, 0x43, 0x00, 0x00, 0x09, 0x00, 0x00,
                                   0x00, 0x05, 0x00, 0x00, 0x02 };
    struct syncplay_iap2_message message;
    struct syncplay_iap2_carplay_availability availability;

    CHECK(syncplay_iap2_message_parse(wired, sizeof(wired), &message) == 0);
    CHECK(syncplay_iap2_carplay_availability_parse(&message, &availability) == 0);
    CHECK(availability.wired_present && availability.wired_available == 1 &&
          availability.usb_identifier_length == 4 && !availability.wireless_present &&
          availability.wireless_available == -1 && !availability.theme_present &&
          !availability.malformed);

    CHECK(syncplay_iap2_message_parse(other, sizeof(other), &message) == 0);
    CHECK(syncplay_iap2_carplay_availability_parse(&message, &availability) == 0);
    CHECK(!availability.wired_present && availability.wired_available == -1 &&
          availability.usb_identifier_length == -1 && availability.wireless_present &&
          availability.wireless_available == 0 && availability.theme_present &&
          availability.theme_available == 1 && !availability.malformed);

    CHECK(syncplay_iap2_message_parse(bad, sizeof(bad), &message) == 0);
    CHECK(syncplay_iap2_carplay_availability_parse(&message, &availability) == 0);
    CHECK(availability.malformed && availability.wired_available == -1);

    message.id = 0x4301;
    CHECK(syncplay_iap2_carplay_availability_parse(&message, &availability) == -1);
}

static void test_start_session(void)
{
    uint8_t message[256];
    struct syncplay_iap2_message parsed;
    struct syncplay_iap2_parameter parameter, inner;
    size_t offset = 0, size = syncplay_iap2_carplay_start_session(
        "fe80::2", 7000, "02:00:00:00:00:02",
        "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff", "950.7.1",
        message, sizeof(message));

    CHECK(size > 0 && syncplay_iap2_message_parse(message, size, &parsed) == 0);
    CHECK(parsed.id == 0x4301);
    CHECK(syncplay_iap2_parameter_find(&parsed, 0, &parameter) == 1);
    CHECK(syncplay_iap2_parameter_next(parameter.data, parameter.size, &offset, &inner) == 1 &&
          inner.id == 0 && inner.size == 8 && memcmp(inner.data, "fe80::2", 8) == 0);
    CHECK(syncplay_iap2_parameter_find(&parsed, 2, &parameter) == 1 && parameter.size == 4 &&
          memcmp(parameter.data, "\x00\x00\x1b\x58", 4) == 0);
    CHECK(syncplay_iap2_parameter_find(&parsed, 3, &parameter) == 1 && parameter.size == 18);
    CHECK(syncplay_iap2_parameter_find(&parsed, 4, &parameter) == 1 && parameter.size == 65);
    CHECK(syncplay_iap2_parameter_find(&parsed, 5, &parameter) == 1 &&
          memcmp(parameter.data, "950.7.1", 8) == 0);
    CHECK(syncplay_iap2_parameter_find(&parsed, 1, &parameter) == 0);
    CHECK(syncplay_iap2_carplay_start_session("10.0.0.1", 7000, "x", "y", "z", message,
                                              sizeof(message)) == 0);
    CHECK(syncplay_iap2_carplay_start_session("fe80::2", 70000, "x", "y", "z", message,
                                              sizeof(message)) == 0);
    CHECK(syncplay_iap2_carplay_start_session("fe80::2", 7000, "", "y", "z", message,
                                              sizeof(message)) == 0);
}

int main(void)
{
    test_start_session();
    test_bring_up();
    test_availability();
    test_single_parameter();
    test_identification();
    test_parsing();
    test_rejections();
    if (failures != 0) {
        fprintf(stderr, "iAP2 control fixture: %d failure(s)\n", failures);
        return 1;
    }
    printf("iAP2 control fixture passed identification layout, retry omission, parsing and rejections.\n");
    return 0;
}
