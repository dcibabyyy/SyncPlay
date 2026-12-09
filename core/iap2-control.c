/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Ported from DiPlay (https://github.com/shihabal3amri/DiPlay), commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/iap2/wire/Iap2WireCodec.kt
 *   shared/src/main/java/com/shilapi/xcertplay/iap2/wire/Iap2CsmFramer.kt
 *   shared/src/main/java/com/shilapi/xcertplay/transport/Iap2IdentificationClient.kt
 * Copyright (c) the DiPlay contributors. Rewritten in C by the SyncPlay
 * contributors, 2026. See iap2-control.h. */
#include "iap2-control.h"

#include <string.h>

/* DiPlay MESSAGES_SENT_BY_ACCESSORY (wired, location and vehicle status off). */
static const uint16_t sent_by_accessory[] = {
    0xaa01, /* AuthenticationCertificate */
    0xaa03, /* AuthenticationResponse */
    0x5000, /* StartNowPlayingUpdates */
    0x5002, /* StopNowPlayingUpdates */
    0x5200, /* StartRouteGuidanceUpdates */
    0x5203, /* StopRouteGuidanceUpdates */
    0xae00, /* StartPowerUpdates */
    0xae02, /* StopPowerUpdates */
    0x4157, /* StartCommunicationsUpdates */
    0x4159, /* StopCommunicationsUpdates */
    0x4154, /* StartCallStateUpdates */
    0x4156, /* StopCallStateUpdates */
    0xae03, /* PowerSourceUpdate */
    0x4301  /* CarPlayStartSession */
};

/* DiPlay MESSAGES_RECEIVED_FROM_PHONE. */
static const uint16_t received_from_phone[] = {
    0xaa00, /* RequestAuthenticationCertificate */
    0xaa02, /* RequestAuthenticationChallengeResponse */
    0xaa04, /* AuthenticationFailed */
    0xaa05, /* AuthenticationSucceeded */
    0xea00, /* StartExternalAccessoryProtocolSession */
    0xea01, /* StopExternalAccessoryProtocolSession */
    0x5001, /* NowPlayingUpdate */
    0x5201, /* RouteGuidanceUpdate */
    0x5202, /* RouteGuidanceManeuverUpdate */
    0x5204, /* LaneGuidanceInfoUpdate */
    0xae01, /* PowerUpdate */
    0x4158, /* CommunicationsUpdate */
    0x4155, /* CallStateUpdate */
    0x4300  /* CarPlayAvailability */
};

static uint16_t get16(const uint8_t *bytes)
{
    return (uint16_t)((bytes[0] << 8) | bytes[1]);
}

/* ---- writing ---- */

struct writer {
    uint8_t *output;
    size_t capacity;
    size_t length;
    int failed;
};

static void put_bytes(struct writer *w, const void *bytes, size_t size)
{
    if (w->failed || size > w->capacity - w->length) {
        w->failed = 1;
        return;
    }
    if (size != 0)
        memcpy(w->output + w->length, bytes, size);
    w->length += size;
}

static void put16(struct writer *w, unsigned value)
{
    uint8_t bytes[2];

    bytes[0] = (uint8_t)(value >> 8);
    bytes[1] = (uint8_t)value;
    put_bytes(w, bytes, sizeof(bytes));
}

static void set16(struct writer *w, size_t at, size_t value)
{
    if (w->failed || value > 0xffff) {
        w->failed = 1;
        return;
    }
    w->output[at] = (uint8_t)(value >> 8);
    w->output[at + 1] = (uint8_t)value;
}

/* A parameter: u16 length (header included), u16 id, data. begin returns
 * the position for end, which fills in the length. */
static size_t begin(struct writer *w, unsigned id)
{
    size_t at = w->length;

    put16(w, 0);
    put16(w, id);
    return at;
}

static void end(struct writer *w, size_t at)
{
    set16(w, at, w->length - at);
}

static void put_void(struct writer *w, unsigned id)
{
    end(w, begin(w, id));
}

static void put_u8(struct writer *w, unsigned id, unsigned value)
{
    size_t at = begin(w, id);
    uint8_t byte = (uint8_t)value;

    put_bytes(w, &byte, 1);
    end(w, at);
}

static void put_u16(struct writer *w, unsigned id, unsigned value)
{
    size_t at = begin(w, id);

    put16(w, value);
    end(w, at);
}

static void put_string(struct writer *w, unsigned id, const char *value)
{
    size_t at = begin(w, id);

    put_bytes(w, value, strlen(value) + 1);
    end(w, at);
}

static int omitted_contains(const uint16_t *omitted, size_t count, uint16_t id)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (omitted[i] == id)
            return 1;
    }
    return 0;
}

static void put_u16_list(struct writer *w, unsigned id, const uint16_t *values, size_t count,
                         const uint16_t *omitted, size_t omitted_count)
{
    size_t at = begin(w, id), i;

    for (i = 0; i < count; i++) {
        if (!omitted_contains(omitted, omitted_count, values[i]))
            put16(w, values[i]);
    }
    end(w, at);
}

static int plain(const char *value)
{
    size_t i;

    if (value == NULL || value[0] == '\0')
        return 0;
    for (i = 0; value[i] != '\0'; i++) {
        if ((unsigned char)value[i] < 0x20 || value[i] == '<' || value[i] == '>' || value[i] == '&')
            return 0;
    }
    return 1;
}

size_t syncplay_iap2_identification(const struct syncplay_iap2_identity *identity,
                                    const uint16_t *omitted, size_t omitted_count,
                                    uint8_t *output, size_t capacity)
{
    struct writer w;
    size_t group;

    if (identity == NULL || output == NULL || (omitted == NULL && omitted_count != 0) ||
        !plain(identity->name) || !plain(identity->model) || !plain(identity->manufacturer) ||
        !plain(identity->serial) || !plain(identity->firmware) || !plain(identity->hardware) ||
        !plain(identity->language) || !plain(identity->external_accessory_protocol))
        return 0;
    w.output = output;
    w.capacity = capacity;
    w.length = 0;
    w.failed = 0;
    put16(&w, 0x4040);
    put16(&w, 0);
    put16(&w, SYNCPLAY_IAP2_IDENTIFICATION_INFORMATION);
    put_string(&w, 0, identity->name);
    put_string(&w, 1, identity->model);
    put_string(&w, 2, identity->manufacturer);
    put_string(&w, 3, identity->serial);
    put_string(&w, 4, identity->firmware);
    put_string(&w, 5, identity->hardware);
    put_u16_list(&w, 6, sent_by_accessory, sizeof(sent_by_accessory) / sizeof(sent_by_accessory[0]),
                 omitted, omitted_count);
    put_u16_list(&w, 7, received_from_phone,
                 sizeof(received_from_phone) / sizeof(received_from_phone[0]), omitted,
                 omitted_count);
    put_u8(&w, 8, 2);   /* PowerProvidingCapability: advanced */
    put_u16(&w, 9, 20); /* MaximumCurrentDrawnFromDevice */
    group = begin(&w, 10); /* SupportedExternalAccessoryProtocol */
    put_u8(&w, 0, 1);
    put_string(&w, 1, identity->external_accessory_protocol);
    put_u8(&w, 2, 0);
    end(&w, group);
    put_string(&w, 12, identity->language); /* CurrentLanguage */
    group = begin(&w, 13);                  /* SupportedLanguage (one string) */
    put_bytes(&w, identity->language, strlen(identity->language) + 1);
    end(&w, group);
    group = begin(&w, 16); /* USBHostTransportComponent */
    put_u16(&w, 0, 0);
    put_string(&w, 1, "USBHostTransport");
    put_void(&w, 2);       /* TransportSupportsiAP2Connection */
    put_u8(&w, 3, identity->carplay_usb_interface);
    put_void(&w, 4);       /* TransportSupportsCarPlay */
    end(&w, group);
    group = begin(&w, 30); /* RouteGuidanceDisplayComponent */
    put_u16(&w, 0, 42);
    put_string(&w, 1, "RouteGuidance");
    put_u16(&w, 2, 64);
    put_u16(&w, 4, 64);
    put_u16(&w, 6, 8);
    put_u16(&w, 7, 64);
    put_u16(&w, 8, 8);
    end(&w, group);
    set16(&w, 2, w.length);
    return w.failed ? 0 : w.length;
}

/* ---- reading ---- */

int syncplay_iap2_message_parse(const uint8_t *bytes, size_t size,
                                struct syncplay_iap2_message *message)
{
    if (bytes == NULL || message == NULL || size < SYNCPLAY_IAP2_CSM_HEADER ||
        bytes[0] != 0x40 || bytes[1] != 0x40 || get16(bytes + 2) != size)
        return -1;
    message->id = get16(bytes + 4);
    message->parameters = bytes + SYNCPLAY_IAP2_CSM_HEADER;
    message->parameters_size = size - SYNCPLAY_IAP2_CSM_HEADER;
    return 0;
}

int syncplay_iap2_parameter_next(const uint8_t *parameters, size_t size, size_t *offset,
                                 struct syncplay_iap2_parameter *parameter)
{
    size_t length;

    if (offset == NULL || parameter == NULL || (parameters == NULL && size != 0) ||
        *offset > size)
        return -1;
    if (*offset == size)
        return 0;
    if (size - *offset < SYNCPLAY_IAP2_PARAMETER_HEADER)
        return -1;
    length = get16(parameters + *offset);
    if (length < SYNCPLAY_IAP2_PARAMETER_HEADER || length > size - *offset)
        return -1;
    parameter->id = get16(parameters + *offset + 2);
    parameter->data = parameters + *offset + SYNCPLAY_IAP2_PARAMETER_HEADER;
    parameter->size = length - SYNCPLAY_IAP2_PARAMETER_HEADER;
    *offset += length;
    return 1;
}

int syncplay_iap2_parameter_find(const struct syncplay_iap2_message *message, uint16_t id,
                                 struct syncplay_iap2_parameter *parameter)
{
    size_t offset = 0;
    int next;

    if (message == NULL || parameter == NULL)
        return -1;
    while ((next = syncplay_iap2_parameter_next(message->parameters, message->parameters_size,
                                                &offset, parameter)) == 1) {
        if (parameter->id == id)
            return 1;
    }
    return next;
}

size_t syncplay_iap2_single_parameter(uint16_t message_id, uint16_t parameter_id,
                                      const uint8_t *data, size_t size,
                                      uint8_t *output, size_t capacity)
{
    struct writer w;
    size_t at;

    if (output == NULL || (data == NULL && size != 0) ||
        size > 0xffff - SYNCPLAY_IAP2_CSM_HEADER - SYNCPLAY_IAP2_PARAMETER_HEADER)
        return 0;
    w.output = output;
    w.capacity = capacity;
    w.length = 0;
    w.failed = 0;
    put16(&w, 0x4040);
    put16(&w, 0);
    put16(&w, message_id);
    at = begin(&w, parameter_id);
    put_bytes(&w, data, size);
    end(&w, at);
    set16(&w, 2, w.length);
    return w.failed ? 0 : w.length;
}

/* ---- wired bring-up after authentication (DiPlay Iap2Messages.kt,
 * Iap2ControlMessages.powerSourceUpdate and subscriptions) ---- */

static void begin_message(struct writer *w, uint8_t *output, size_t capacity, unsigned id)
{
    w->output = output;
    w->capacity = capacity;
    w->length = 0;
    w->failed = output == NULL;
    put16(w, 0x4040);
    put16(w, 0);
    put16(w, id);
}

static size_t end_message(struct writer *w)
{
    set16(w, 2, w->length);
    return w->failed ? 0 : w->length;
}

static void put_voids(struct writer *w, const uint8_t *ids, size_t count)
{
    size_t i;

    for (i = 0; i < count; i++)
        put_void(w, ids[i]);
}

size_t syncplay_iap2_power_source_update(unsigned current_ma, int charging,
                                         uint8_t *output, size_t capacity)
{
    struct writer w;

    if (current_ma > 0xffff)
        return 0;
    begin_message(&w, output, capacity, 0xae03);
    put_u16(&w, 0, current_ma);
    put_u8(&w, 1, charging ? 1 : 0);
    return end_message(&w);
}

size_t syncplay_iap2_subscription(unsigned index, uint8_t *output, size_t capacity)
{
    static const uint8_t now_playing_media[] = { 1, 4, 6, 12, 26 };
    static const uint8_t now_playing_playback[] = { 0, 1, 7 };
    static const uint8_t power[] = { 4, 5, 6 };
    static const uint8_t communications[] = { 0, 4, 5 };
    static const uint8_t call_state[] = { 0, 1, 2, 3, 4, 11 };
    struct writer w;
    size_t group;

    switch (index) {
    case 0: /* StartNowPlayingUpdates */
        begin_message(&w, output, capacity, 0x5000);
        group = begin(&w, 0);
        put_voids(&w, now_playing_media, sizeof(now_playing_media));
        end(&w, group);
        group = begin(&w, 1);
        put_voids(&w, now_playing_playback, sizeof(now_playing_playback));
        end(&w, group);
        break;
    case 1: /* StartRouteGuidanceUpdates */
        begin_message(&w, output, capacity, 0x5200);
        put_u16(&w, 0, 42);
        put_void(&w, 1);
        put_void(&w, 2);
        break;
    case 2: /* StartPowerUpdates */
        begin_message(&w, output, capacity, 0xae00);
        put_voids(&w, power, sizeof(power));
        break;
    case 3: /* StartCommunicationsUpdates */
        begin_message(&w, output, capacity, 0x4157);
        put_voids(&w, communications, sizeof(communications));
        break;
    case 4: /* StartCallStateUpdates */
        begin_message(&w, output, capacity, 0x4154);
        put_voids(&w, call_state, sizeof(call_state));
        break;
    default:
        return 0;
    }
    return end_message(&w);
}

size_t syncplay_iap2_carplay_start_session(const char *ipv6_address, unsigned long airplay_port,
                                           const char *device_identifier, const char *public_key,
                                           const char *source_version,
                                           uint8_t *output, size_t capacity)
{
    struct writer w;
    size_t group, at;
    uint8_t port[4];

    if (!plain(ipv6_address) || strchr(ipv6_address, ':') == NULL || airplay_port == 0 ||
        airplay_port > 0xffff || !plain(device_identifier) || !plain(public_key) ||
        !plain(source_version))
        return 0;
    begin_message(&w, output, capacity, 0x4301);
    group = begin(&w, 0);
    put_string(&w, 0, ipv6_address);
    end(&w, group);
    port[0] = (uint8_t)(airplay_port >> 24);
    port[1] = (uint8_t)(airplay_port >> 16);
    port[2] = (uint8_t)(airplay_port >> 8);
    port[3] = (uint8_t)airplay_port;
    at = begin(&w, 2);
    put_bytes(&w, port, sizeof(port));
    end(&w, at);
    put_string(&w, 3, device_identifier);
    put_string(&w, 4, public_key);
    put_string(&w, 5, source_version);
    return end_message(&w);
}

/* One availability group: u8 0 (0 or 1) and, for wired, string 1. */
static void availability_group(const struct syncplay_iap2_parameter *group, int *present,
                               int *available, long *identifier_length, int *malformed)
{
    struct syncplay_iap2_parameter inner;
    size_t offset = 0;
    int next;

    *present = 1;
    while ((next = syncplay_iap2_parameter_next(group->data, group->size, &offset, &inner)) == 1) {
        if (inner.id == 0) {
            if (inner.size != 1 || inner.data[0] > 1)
                *malformed = 1;
            else
                *available = inner.data[0];
        } else if (inner.id == 1 && identifier_length != NULL) {
            *identifier_length = (long)inner.size;
        }
    }
    if (next < 0)
        *malformed = 1;
}

int syncplay_iap2_carplay_availability_parse(const struct syncplay_iap2_message *message,
                                             struct syncplay_iap2_carplay_availability *out)
{
    struct syncplay_iap2_parameter parameter;
    size_t offset = 0;
    int next;

    if (message == NULL || out == NULL)
        return -1;
    memset(out, 0, sizeof(*out));
    out->wired_available = out->wireless_available = out->theme_available = -1;
    out->usb_identifier_length = -1;
    if (message->id != 0x4300)
        return -1;
    while ((next = syncplay_iap2_parameter_next(message->parameters, message->parameters_size,
                                                &offset, &parameter)) == 1) {
        if (parameter.id == 0)
            availability_group(&parameter, &out->wired_present, &out->wired_available,
                               &out->usb_identifier_length, &out->malformed);
        else if (parameter.id == 1)
            availability_group(&parameter, &out->wireless_present, &out->wireless_available,
                               NULL, &out->malformed);
        else if (parameter.id == 2)
            availability_group(&parameter, &out->theme_present, &out->theme_available, NULL,
                               &out->malformed);
    }
    if (next < 0)
        out->malformed = 1;
    return 0;
}

int syncplay_iap2_rejection_parse(const struct syncplay_iap2_message *message,
                                  struct syncplay_iap2_rejection *rejection)
{
    struct syncplay_iap2_parameter parameter;
    size_t offset = 0, i;
    int next;

    if (message == NULL || rejection == NULL)
        return -1;
    memset(rejection, 0, sizeof(*rejection));
    while ((next = syncplay_iap2_parameter_next(message->parameters, message->parameters_size,
                                                &offset, &parameter)) == 1) {
        if (rejection->parameter_count < SYNCPLAY_IAP2_MAX_REJECTED_IDS)
            rejection->parameter_ids[rejection->parameter_count++] = parameter.id;
        else
            rejection->malformed = 1;
        if (parameter.id != 6 && parameter.id != 7)
            continue;
        /* These two hold big-endian message IDs. */
        if (parameter.size == 0 || parameter.size % 2 != 0) {
            rejection->malformed = 1;
            continue;
        }
        for (i = 0; i < parameter.size; i += 2) {
            if (rejection->message_count < SYNCPLAY_IAP2_MAX_REJECTED_IDS)
                rejection->message_ids[rejection->message_count++] = get16(parameter.data + i);
            else
                rejection->malformed = 1;
        }
    }
    if (next < 0)
        rejection->malformed = 1;
    return 0;
}

int syncplay_iap2_rejection_omittable(const struct syncplay_iap2_rejection *rejection)
{
    size_t i;

    if (rejection == NULL || rejection->malformed || rejection->parameter_count == 0 ||
        rejection->message_count == 0)
        return 0;
    for (i = 0; i < rejection->parameter_count; i++) {
        if (rejection->parameter_ids[i] != 6 && rejection->parameter_ids[i] != 7)
            return 0;
    }
    for (i = 0; i < rejection->message_count; i++) {
        if ((rejection->message_ids[i] & 0xff00) == 0xaa00 && (rejection->message_ids[i] & 0xff) <= 5)
            return 0;
    }
    return 1;
}
