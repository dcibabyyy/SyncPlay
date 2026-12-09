#include "usbmux.h"

#include <stdio.h>
#include <string.h>

#define MUX_MAGIC 0xfeedfaceu
enum { VERSION_HEADER_BYTES = 8, TCP_WINDOW = 512 };

static void put16(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value >> 8);
    out[1] = (uint8_t)value;
}

static void put32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)value;
}

static uint16_t get16(const uint8_t *in)
{
    return (uint16_t)((in[0] << 8) | in[1]);
}

static uint32_t get32(const uint8_t *in)
{
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) | ((uint32_t)in[2] << 8) | in[3];
}

size_t syncplay_usbmux_version_request(uint8_t *output, size_t capacity)
{
    if (output == NULL || capacity < SYNCPLAY_USBMUX_VERSION_BYTES)
        return 0;
    memset(output, 0, SYNCPLAY_USBMUX_VERSION_BYTES);
    put32(output, SYNCPLAY_USBMUX_PROTOCOL_VERSION);
    put32(output + 4, SYNCPLAY_USBMUX_VERSION_BYTES);
    put32(output + 8, 2);
    return SYNCPLAY_USBMUX_VERSION_BYTES;
}

size_t syncplay_usbmux_encode_frame(uint32_t protocol, uint16_t sequence, uint16_t acknowledgement,
                                    const uint8_t *payload, size_t payload_size,
                                    uint8_t *output, size_t capacity)
{
    size_t size = SYNCPLAY_USBMUX_HEADER_BYTES + payload_size;

    if (output == NULL || (payload == NULL && payload_size != 0) || size > capacity ||
        size > 0xffffffffu)
        return 0;
    put32(output, protocol);
    put32(output + 4, (uint32_t)size);
    put32(output + 8, MUX_MAGIC);
    put16(output + 12, sequence);
    put16(output + 14, acknowledgement);
    if (payload_size != 0)
        memcpy(output + SYNCPLAY_USBMUX_HEADER_BYTES, payload, payload_size);
    return size;
}

int syncplay_usbmux_decode_frame(const uint8_t *bytes, size_t size, size_t limit,
                                 struct syncplay_usbmux_frame *frame, size_t *consumed)
{
    uint32_t protocol, length;
    size_t header;

    if (consumed != NULL)
        *consumed = 0;
    if (bytes == NULL || frame == NULL || consumed == NULL)
        return -1;
    if (size < VERSION_HEADER_BYTES)
        return 0;
    protocol = get32(bytes);
    length = get32(bytes + 4);
    header = protocol == SYNCPLAY_USBMUX_PROTOCOL_VERSION ? VERSION_HEADER_BYTES
                                                          : SYNCPLAY_USBMUX_HEADER_BYTES;
    if (length < header || length > limit)
        return -1;
    if (size < length)
        return 0;
    memset(frame, 0, sizeof(*frame));
    frame->protocol = protocol;
    frame->length = length;
    if (length >= 12)
        frame->word8 = get32(bytes + 8);
    if (header == SYNCPLAY_USBMUX_HEADER_BYTES)
        frame->sequence = get16(bytes + 12);
    frame->payload = bytes + header;
    frame->payload_size = length - header;
    *consumed = length;
    return 1;
}

size_t syncplay_tcp_encode(const struct syncplay_tcp_segment *segment,
                           uint8_t *output, size_t capacity)
{
    size_t size;

    if (segment == NULL || output == NULL ||
        (segment->data == NULL && segment->data_size != 0))
        return 0;
    size = SYNCPLAY_USBMUX_TCP_HEADER_BYTES + segment->data_size;
    if (size > capacity)
        return 0;
    memset(output, 0, SYNCPLAY_USBMUX_TCP_HEADER_BYTES);
    put16(output, segment->source_port);
    put16(output + 2, segment->destination_port);
    put32(output + 4, segment->sequence);
    put32(output + 8, segment->acknowledgement);
    output[12] = (SYNCPLAY_USBMUX_TCP_HEADER_BYTES / 4) << 4;
    output[13] = segment->flags;
    put16(output + 14, TCP_WINDOW);
    if (segment->data_size != 0)
        memcpy(output + SYNCPLAY_USBMUX_TCP_HEADER_BYTES, segment->data, segment->data_size);
    return size;
}

int syncplay_tcp_decode(const uint8_t *bytes, size_t size, struct syncplay_tcp_segment *segment)
{
    size_t header;

    if (bytes == NULL || segment == NULL || size < SYNCPLAY_USBMUX_TCP_HEADER_BYTES)
        return -1;
    header = (size_t)(bytes[12] >> 4) * 4;
    if (header < SYNCPLAY_USBMUX_TCP_HEADER_BYTES || header > size)
        return -1;
    segment->source_port = get16(bytes);
    segment->destination_port = get16(bytes + 2);
    segment->sequence = get32(bytes + 4);
    segment->acknowledgement = get32(bytes + 8);
    segment->flags = bytes[13];
    segment->data = bytes + header;
    segment->data_size = size - header;
    return 0;
}

size_t syncplay_lockdown_request(const char *label, const char *request, const char *key,
                                 uint8_t *output, size_t capacity)
{
    int written;

    if (label == NULL || request == NULL || output == NULL || capacity < 5)
        return 0;
    written = snprintf((char *)output + 4, capacity - 4,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n%s%s%s"
        "\t<key>Label</key>\n\t<string>%s</string>\n"
        "\t<key>Request</key>\n\t<string>%s</string>\n</dict>\n</plist>\n",
        key != NULL ? "\t<key>Key</key>\n\t<string>" : "", key != NULL ? key : "",
        key != NULL ? "</string>\n" : "", label, request);
    if (written < 0 || (size_t)written >= capacity - 4)
        return 0;
    put32(output, (uint32_t)written);
    return (size_t)written + 4;
}

long syncplay_lockdown_message_size(const uint8_t *bytes, size_t size, size_t limit)
{
    uint32_t body;

    if (bytes == NULL || size < 4)
        return 0;
    body = get32(bytes);
    if (body > limit)
        return -1;
    return size - 4 >= body ? (long)body : 0;
}

static const char *find(const char *haystack, size_t size, const char *needle)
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

int syncplay_plist_string(const char *xml, size_t size, const char *name,
                          char *output, size_t capacity)
{
    char key[96];
    const char *at, *end, *open, *close;
    size_t length;

    if (xml == NULL || name == NULL || output == NULL || capacity == 0 ||
        snprintf(key, sizeof(key), "<key>%s</key>", name) >= (int)sizeof(key))
        return -1;
    at = find(xml, size, key);
    if (at == NULL)
        return -1;
    at += strlen(key);
    end = xml + size;
    open = find(at, (size_t)(end - at), "<string>");
    if (open == NULL)
        return -1;
    /* Only whitespace may separate the key from its string. */
    for (; at < open; at++) {
        if (*at != ' ' && *at != '\t' && *at != '\n' && *at != '\r')
            return -1;
    }
    open += strlen("<string>");
    close = find(open, (size_t)(end - open), "</string>");
    if (close == NULL)
        return -1;
    length = (size_t)(close - open);
    if (length >= capacity)
        return -1;
    memcpy(output, open, length);
    output[length] = '\0';
    return 0;
}
