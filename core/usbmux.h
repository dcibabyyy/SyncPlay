#ifndef SYNCPLAY_USBMUX_H
#define SYNCPLAY_USBMUX_H

/* Host-side USBMUX framing for an iPhone's Apple Mobile Device interface,
 * with the minimal TCP segments USBMUX carries and lockdown's
 * length-prefixed XML plist messages. Transport-neutral and
 * allocation-free: callers move the bytes over the bulk endpoints.
 *
 * Wire behavior follows public USBMUX descriptions and was checked against
 * the pinned DiPlay host for interoperability. No code was copied. */

#include <stddef.h>
#include <stdint.h>

enum {
    SYNCPLAY_USBMUX_PROTOCOL_VERSION = 0,
    SYNCPLAY_USBMUX_PROTOCOL_SETUP = 2,
    SYNCPLAY_USBMUX_PROTOCOL_TCP = 6,
    SYNCPLAY_USBMUX_VERSION_BYTES = 20,
    SYNCPLAY_USBMUX_HEADER_BYTES = 16,
    SYNCPLAY_USBMUX_TCP_HEADER_BYTES = 20,
    SYNCPLAY_USBMUX_LOCKDOWN_PORT = 62078,
    SYNCPLAY_TCP_FIN = 0x01,
    SYNCPLAY_TCP_SYN = 0x02,
    SYNCPLAY_TCP_RST = 0x04,
    SYNCPLAY_TCP_PSH = 0x08,
    SYNCPLAY_TCP_ACK = 0x10
};

struct syncplay_usbmux_frame {
    uint32_t protocol;
    uint32_t length;
    uint32_t word8;          /* the version number in a version frame */
    uint16_t sequence;       /* the sender's frame sequence (v2 frames) */
    const uint8_t *payload;
    size_t payload_size;
};

struct syncplay_tcp_segment {
    uint16_t source_port;
    uint16_t destination_port;
    uint32_t sequence;
    uint32_t acknowledgement;
    uint8_t flags;
    const uint8_t *data;
    size_t data_size;
};

/* The 20-byte version request (protocol 0, version 2). */
size_t syncplay_usbmux_version_request(uint8_t *output, size_t capacity);

/* Encode a version-2 frame: protocol, total length, 0xfeedface, our frame
 * sequence and the last sequence received. Returns the size or zero. */
size_t syncplay_usbmux_encode_frame(uint32_t protocol, uint16_t sequence, uint16_t acknowledgement,
                                    const uint8_t *payload, size_t payload_size,
                                    uint8_t *output, size_t capacity);

/* Decode the first frame in bytes. Version frames use an 8-byte header and
 * other protocols a 16-byte header. Returns 1 with *consumed set, 0 when more
 * bytes are needed, or -1 for an impossible length. */
int syncplay_usbmux_decode_frame(const uint8_t *bytes, size_t size, size_t limit,
                                 struct syncplay_usbmux_frame *frame, size_t *consumed);

/* Build a TCP segment (20-byte header, window 512, no checksum) followed by
 * data, ready to be a USBMUX TCP frame payload. Returns the size or zero. */
size_t syncplay_tcp_encode(const struct syncplay_tcp_segment *segment,
                           uint8_t *output, size_t capacity);

int syncplay_tcp_decode(const uint8_t *bytes, size_t size, struct syncplay_tcp_segment *segment);

/* Build a lockdown request: 32-bit big-endian length and an XML plist with
 * Label and Request, plus Key when key is not NULL. Returns the size or
 * zero. The strings must not need XML escaping. */
size_t syncplay_lockdown_request(const char *label, const char *request, const char *key,
                                 uint8_t *output, size_t capacity);

/* Returns the body size of a complete length-prefixed lockdown message at
 * the start of bytes, 0 if incomplete, -1 if longer than limit. */
long syncplay_lockdown_message_size(const uint8_t *bytes, size_t size, size_t limit);

/* Copy the <string> that follows <key>name</key> in an XML plist body.
 * Returns 0 on success, -1 when absent, malformed or too long. */
int syncplay_plist_string(const char *xml, size_t size, const char *name,
                          char *output, size_t capacity);

#endif
