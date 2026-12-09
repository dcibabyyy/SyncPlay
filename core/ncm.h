/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The CarPlay USB network as seen from the head unit: CDC NCM 1.0 NTB16
 * blocks carrying Ethernet frames, IPv6 classification for diagnostics, and
 * the one reply the head unit must make itself, the neighbour advertisement
 * for its own link-local address.
 *
 * Behaviour follows DiPlay (https://github.com/shihabal3amri/DiPlay),
 * commit 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/transport/NcmUsbBridge.kt
 *     (NTB16 framing over the bulk endpoints; since revision 40 also its
 *     reassembly of NTB16 blocks that USB reads split or coalesce, the
 *     optional pad after a packet-aligned block, and resynchronising on
 *     the next NTB16 header after damaged bytes)
 *   shared/src/main/java/com/shilapi/xcertplay/network/Ipv6NcmBridge.kt and
 *   UsbNeighborDiscovery (answer neighbour solicitations for the host
 *     address directly on the USB link)
 *   shared/src/main/java/com/shilapi/xcertplay/orchestration/CarPlayRuntimeConfig.kt
 *     (default host MAC 02:00:00:00:00:02 and link-local fe80::2)
 * Copyright (c) the DiPlay contributors. Written in C for SyncPlay, 2026;
 * the NTB16 and ICMPv6 layouts are from the CDC NCM 1.0 specification and
 * RFC 4861. */
#ifndef SYNCPLAY_NCM_H
#define SYNCPLAY_NCM_H

#include <stddef.h>
#include <stdint.h>

enum {
    SYNCPLAY_ETHERNET_HEADER = 14,
    SYNCPLAY_IPV6_HEADER = 40,
    SYNCPLAY_NTB16_OVERHEAD = 28 /* NTH16 (12) + one-entry NDP16 (16) */
};

/* Call back once per datagram (an Ethernet frame) in an NTB16 block.
 * Returns the datagram count, or -1 when the block is malformed. */
typedef void (*syncplay_ncm_datagram)(void *context, const uint8_t *frame, size_t size);
int syncplay_ntb16_parse(const uint8_t *block, size_t size, syncplay_ncm_datagram callback,
                         void *context);

/* Revision 40: NTB16 blocks as a byte stream. USB reads may end inside a
 * block or carry several blocks, and a packet-aligned block may be followed
 * by a one-byte pad; r39 parsed each read as one whole block and lost 36
 * blocks in two minutes on the APIM. Bytes are buffered until a whole
 * block is in; anything that does not start with an NTB16 header is
 * skipped up to the next "NCMH". */
enum { SYNCPLAY_NTB16_STREAM_CAPACITY = 2 * 65536 };
struct syncplay_ntb16_stream {
    uint8_t data[SYNCPLAY_NTB16_STREAM_CAPACITY];
    size_t size;
    unsigned long blocks, bad_blocks, resyncs, skipped_bytes, pads, overflows;
};
void syncplay_ntb16_stream_reset(struct syncplay_ntb16_stream *stream);
/* Add bytes read from the bulk IN endpoint; whole blocks are parsed (their
 * datagrams go to the callback). Returns how many blocks were completed. */
int syncplay_ntb16_stream_push(struct syncplay_ntb16_stream *stream, const uint8_t *bytes,
                               size_t size, syncplay_ncm_datagram callback, void *context);

/* Wrap one Ethernet frame in an NTB16 block. When packet_size is not zero
 * the block is padded by one byte if it would otherwise fill whole packets
 * (no zero-length packet needed). Returns the size or zero. */
size_t syncplay_ntb16_build(const uint8_t *frame, size_t frame_size, uint16_t sequence,
                            size_t packet_size, uint8_t *output, size_t capacity);

/* What a frame is, for counting only. */
struct syncplay_frame_class {
    uint16_t ethertype;
    int ipv6;
    uint8_t next_header;      /* IPv6 next header (no extension headers parsed) */
    int icmpv6_type;          /* -1 unless ICMPv6 */
    int tcp_syn;              /* 1 for a SYN without ACK */
    int destination_port;     /* TCP or UDP, -1 otherwise */
    int to_address;           /* the IPv6 destination equals the given address */
    int solicits_address;     /* a neighbour solicitation for the given address */
};

void syncplay_frame_classify(const uint8_t *frame, size_t size, const uint8_t address[16],
                             struct syncplay_frame_class *out);

/* When frame is a neighbour solicitation for address, write the Ethernet
 * frame of the solicited neighbour advertisement (target link-layer option
 * with mac) and return its size; otherwise return zero. */
size_t syncplay_ndp_advertise(const uint8_t *frame, size_t size, const uint8_t address[16],
                              const uint8_t mac[6], uint8_t *output, size_t capacity);

/* The head unit's own first IPv6 traffic on the link (revision 21), as an
 * operating system sends when an interface comes up. DiPlay's iPhone keeps
 * the NCM data path NAKed until such a frame from the head unit is
 * accepted (NcmUsbBridge.kt, linkOpenedAtNanos). */
enum syncplay_ncm_announcement {
    SYNCPLAY_NCM_DAD_SOLICITATION,   /* NS for address from ::, RFC 4862 */
    SYNCPLAY_NCM_UNSOLICITED_ADVERTISEMENT, /* NA to ff02::1, Override set */
    SYNCPLAY_NCM_ROUTER_SOLICITATION /* RS to ff02::2 with the source MAC */
};

/* Write the Ethernet frame of one announcement. Returns the size or 0. */
size_t syncplay_ncm_announcement(enum syncplay_ncm_announcement kind, const uint8_t address[16],
                                 const uint8_t mac[6], uint8_t *output, size_t capacity);

/* One TCP segment in an Ethernet + IPv6 frame (revision 24: the head unit
 * answers the iPhone's AirPlay connection itself). RFC 9293 header with
 * the RFC 8200 pseudo-header checksum; no IPv6 extension headers. */
enum {
    SYNCPLAY_TCP6_FIN = 0x01,
    SYNCPLAY_TCP6_SYN = 0x02,
    SYNCPLAY_TCP6_RST = 0x04,
    SYNCPLAY_TCP6_PSH = 0x08,
    SYNCPLAY_TCP6_ACK = 0x10
};

struct syncplay_tcp6_segment {
    uint8_t source_mac[6], destination_mac[6];
    uint8_t source[16], destination[16];
    uint16_t source_port, destination_port;
    uint32_t sequence, acknowledgement;
    uint8_t flags;
    uint16_t window;
    const uint8_t *payload;
    size_t payload_size;
};

/* Parse a frame holding IPv6/TCP and verify the TCP checksum. Returns 0,
 * or -1 for anything else or a bad checksum. payload points into frame. */
int syncplay_tcp6_parse(const uint8_t *frame, size_t size, struct syncplay_tcp6_segment *out);

/* Build the frame for a segment (hop limit 64). A nonzero mss adds the MSS
 * option, for SYN segments. Returns the size or 0. */
size_t syncplay_tcp6_build(const struct syncplay_tcp6_segment *segment, uint16_t mss,
                           uint8_t *output, size_t capacity);

/* One UDP datagram in an Ethernet + IPv6 frame (revision 27: the AirPlay
 * timing exchange). RFC 768 header, RFC 8200 checksum, which IPv6 makes
 * mandatory: a zero checksum is rejected. */
struct syncplay_udp6_datagram {
    uint8_t source_mac[6], destination_mac[6];
    uint8_t source[16], destination[16];
    uint16_t source_port, destination_port;
    const uint8_t *payload;
    size_t payload_size;
};

/* Parse and verify. Returns 0, or -1. payload points into frame. */
int syncplay_udp6_parse(const uint8_t *frame, size_t size, struct syncplay_udp6_datagram *out);
/* Build the frame (hop limit 64). Returns the size or 0. */
size_t syncplay_udp6_build(const struct syncplay_udp6_datagram *datagram, uint8_t *output,
                           size_t capacity);

#endif
