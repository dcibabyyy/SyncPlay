/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Synthetic checks for core/ncm.c: NTB16 framing, frame classification and
 * the neighbour advertisement (checksum verified independently). */
#include "ncm.h"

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

static const uint8_t host_mac[6] = { 0x02, 0, 0, 0, 0, 0x02 };
static const uint8_t phone_mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t host_ip[16] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2 };
static const uint8_t phone_ip[16] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
static const uint8_t solicited_node[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xff, 0, 0, 2 };

struct collected {
    int count;
    size_t sizes[4];
    const uint8_t *frames[4];
};

static void collect(void *context, const uint8_t *frame, size_t size)
{
    struct collected *c = context;

    if (c->count < 4) {
        c->frames[c->count] = frame;
        c->sizes[c->count] = size;
    }
    c->count++;
}

/* An Ethernet + IPv6 frame with the given next header and payload. */
static size_t ipv6_frame(const uint8_t *source_ip, const uint8_t *destination_ip, uint8_t next,
                         const uint8_t *payload, size_t payload_size, uint8_t *out)
{
    memset(out, 0, 54);
    memset(out, 0x33, 6);
    memcpy(out + 6, phone_mac, 6);
    out[12] = 0x86;
    out[13] = 0xdd;
    out[14] = 0x60;
    out[18] = (uint8_t)(payload_size >> 8);
    out[19] = (uint8_t)payload_size;
    out[20] = next;
    out[21] = 255;
    memcpy(out + 22, source_ip, 16);
    memcpy(out + 38, destination_ip, 16);
    memcpy(out + 54, payload, payload_size);
    return 54 + payload_size;
}

static size_t solicitation(const uint8_t *source_ip, const uint8_t *target, uint8_t *out)
{
    uint8_t icmp[24];

    memset(icmp, 0, sizeof(icmp));
    icmp[0] = 135;
    memcpy(icmp + 8, target, 16);
    return ipv6_frame(source_ip, solicited_node, 58, icmp, sizeof(icmp), out);
}

/* Independent ICMPv6 checksum check: the sum including it must be 0xffff. */
static int checksum_ok(const uint8_t *frame, size_t size)
{
    const uint8_t *ip = frame + 14;
    size_t length = (size_t)((ip[4] << 8) | ip[5]), i;
    unsigned long sum = 0;

    if (size < 54 + length)
        return 0;
    for (i = 8; i < 40; i += 2)
        sum += (unsigned long)((ip[i] << 8) | ip[i + 1]);
    sum += length;
    sum += ip[6]; /* the next header: 58 for ICMPv6, 6 for TCP */
    for (i = 0; i + 1 < length; i += 2)
        sum += (unsigned long)((ip[40 + i] << 8) | ip[40 + i + 1]);
    if (length % 2 != 0)
        sum += (unsigned long)(ip[40 + length - 1] << 8);
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return sum == 0xffff;
}

static void test_ntb16(void)
{
    static uint8_t frame[600], block[700];
    struct collected got;
    size_t size, i;

    for (i = 0; i < sizeof(frame); i++)
        frame[i] = (uint8_t)i;
    size = syncplay_ntb16_build(frame, 60, 7, 512, block, sizeof(block));
    CHECK(size == 88);
    CHECK(memcmp(block, "NCMH\x0c\x00\x07\x00\x58\x00\x0c\x00NCM0\x10\x00\x00\x00\x1c\x00\x3c\x00\x00\x00\x00\x00", 28) == 0);
    memset(&got, 0, sizeof(got));
    CHECK(syncplay_ntb16_parse(block, size, collect, &got) == 1);
    CHECK(got.count == 1 && got.sizes[0] == 60 && memcmp(got.frames[0], frame, 60) == 0);

    /* 28 + 484 = 512: padded by one byte so no zero-length packet is needed. */
    size = syncplay_ntb16_build(frame, 484, 8, 512, block, sizeof(block));
    CHECK(size == 513 && block[8] == 0x01 && block[9] == 0x02);
    memset(&got, 0, sizeof(got));
    CHECK(syncplay_ntb16_parse(block, size, collect, &got) == 1 && got.sizes[0] == 484);
    CHECK(syncplay_ntb16_build(frame, 484, 8, 0, block, sizeof(block)) == 512);
    CHECK(syncplay_ntb16_build(frame, 600, 8, 512, block, 100) == 0);

    /* Two datagrams in one NDP, as an iPhone may send: NTH16 at 0, NDP16 at
     * 12 with entries (32, 60) and (92, 40) and a terminator, datagrams at
     * 32 and 92, block length 132. */
    memset(block, 0, sizeof(block));
    memcpy(block, "NCMH\x0c\x00\x09\x00\x84\x00\x0c\x00", 12);
    memcpy(block + 12, "NCM0\x14\x00\x00\x00\x20\x00\x3c\x00\x5c\x00\x28\x00\x00\x00\x00\x00", 20);
    memcpy(block + 32, frame, 60);
    memcpy(block + 92, frame + 100, 40);
    memset(&got, 0, sizeof(got));
    CHECK(syncplay_ntb16_parse(block, 132, collect, &got) == 2);
    CHECK(got.sizes[0] == 60 && got.sizes[1] == 40 && memcmp(got.frames[0], frame, 60) == 0 &&
          memcmp(got.frames[1], frame + 100, 40) == 0);

    /* Malformed blocks. */
    size = syncplay_ntb16_build(frame, 60, 7, 0, block, sizeof(block));
    block[0] = 'X';
    CHECK(syncplay_ntb16_parse(block, size, NULL, NULL) == -1);
    size = syncplay_ntb16_build(frame, 60, 7, 0, block, sizeof(block));
    CHECK(syncplay_ntb16_parse(block, size - 1, NULL, NULL) == -1);
    block[22] = 0xff;                     /* datagram past the block */
    CHECK(syncplay_ntb16_parse(block, size, NULL, NULL) == -1);
    size = syncplay_ntb16_build(frame, 60, 7, 0, block, sizeof(block));
    block[10] = 0x0d;                     /* misaligned NDP */
    CHECK(syncplay_ntb16_parse(block, size, NULL, NULL) == -1);
    CHECK(syncplay_ntb16_parse(block, 5, NULL, NULL) == -1);
}

/* Revision 40: blocks split across reads, coalesced in one read, followed
 * by a pad byte, and after damaged bytes. */
static void test_ntb16_stream(void)
{
    static struct syncplay_ntb16_stream stream;
    uint8_t frame[600], a[700], b[700], all[2000];
    size_t na, nb, n, i;
    struct collected got;

    memset(frame, 0x5a, sizeof(frame));
    na = syncplay_ntb16_build(frame, 484, 1, 512, a, sizeof(a));
    nb = syncplay_ntb16_build(frame, 300, 2, 512, b, sizeof(b));
    CHECK(na > 484 && nb > 300);
    syncplay_ntb16_stream_reset(&stream);
    memset(&got, 0, sizeof(got));
    /* One block in three reads. */
    CHECK(syncplay_ntb16_stream_push(&stream, a, 5, collect, &got) == 0);
    CHECK(syncplay_ntb16_stream_push(&stream, a + 5, 100, collect, &got) == 0);
    CHECK(syncplay_ntb16_stream_push(&stream, a + 105, na - 105, collect, &got) == 1);
    CHECK(got.count == 1 && got.sizes[0] == 484 && stream.size == 0);
    /* Two blocks and a pad byte in one read. */
    memcpy(all, a, na);
    all[na] = 0;
    memcpy(all + na + 1, b, nb);
    n = na + 1 + nb;
    CHECK(syncplay_ntb16_stream_push(&stream, all, n, collect, &got) == 2);
    CHECK(got.count == 3 && got.sizes[1] == 484 && got.sizes[2] == 300 && stream.pads == 1);
    /* Garbage, then a block split byte by byte. */
    memcpy(all, "garbage!", 8);
    memcpy(all + 8, b, nb);
    for (i = 0; i < 8 + nb; i++)
        (void)syncplay_ntb16_stream_push(&stream, all + i, 1, collect, &got);
    CHECK(got.count == 4 && got.sizes[3] == 300 && stream.resyncs >= 1 && stream.size == 0);
    /* A block whose datagram table is damaged is counted and skipped. */
    memcpy(all, a, na);
    all[12] ^= 0xff; /* break the NDP16 signature */
    CHECK(syncplay_ntb16_stream_push(&stream, all, na, collect, &got) == 0);
    CHECK(stream.bad_blocks == 1 && stream.size == 0 && got.count == 4);
    CHECK(stream.blocks == 4);
    /* A header with an impossible length is dropped, the next block found. */
    memcpy(all, a, 12);
    all[8] = 4;
    all[9] = 0;
    memcpy(all + 12, b, nb);
    CHECK(syncplay_ntb16_stream_push(&stream, all, 12 + nb, collect, &got) == 1);
    CHECK(got.count == 5 && stream.size == 0);
}

static void test_classify_and_advertise(void)
{
    static const uint8_t unspecified[16];
    static const uint8_t other_ip[16] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9 };
    uint8_t frame[128], reply[128], tcp[20], udp[8];
    struct syncplay_frame_class kind;
    size_t size, reply_size;

    size = solicitation(phone_ip, host_ip, frame);
    syncplay_frame_classify(frame, size, host_ip, &kind);
    CHECK(kind.ipv6 && kind.next_header == 58 && kind.icmpv6_type == 135 && kind.solicits_address &&
          !kind.to_address);
    reply_size = syncplay_ndp_advertise(frame, size, host_ip, host_mac, reply, sizeof(reply));
    CHECK(reply_size == 14 + 40 + 32);
    CHECK(memcmp(reply, phone_mac, 6) == 0 && memcmp(reply + 6, host_mac, 6) == 0);
    CHECK(reply[14] == 0x60 && reply[19] == 32 && reply[20] == 58 && reply[21] == 255);
    CHECK(memcmp(reply + 22, host_ip, 16) == 0 && memcmp(reply + 38, phone_ip, 16) == 0);
    CHECK(reply[54] == 136 && reply[58] == 0x60 && memcmp(reply + 62, host_ip, 16) == 0);
    CHECK(reply[78] == 2 && reply[79] == 1 && memcmp(reply + 80, host_mac, 6) == 0);
    CHECK(checksum_ok(reply, reply_size));
    syncplay_frame_classify(reply, reply_size, phone_ip, &kind);
    CHECK(kind.icmpv6_type == 136 && kind.to_address);

    /* Duplicate address detection: answered to all nodes, not solicited. */
    size = solicitation(unspecified, host_ip, frame);
    reply_size = syncplay_ndp_advertise(frame, size, host_ip, host_mac, reply, sizeof(reply));
    CHECK(reply_size == 86 && reply[38] == 0xff && reply[39] == 0x02 && reply[53] == 1 &&
          reply[58] == 0x20 && checksum_ok(reply, reply_size));

    /* A solicitation for another address, or too little room, is ignored. */
    size = solicitation(phone_ip, other_ip, frame);
    CHECK(syncplay_ndp_advertise(frame, size, host_ip, host_mac, reply, sizeof(reply)) == 0);
    size = solicitation(phone_ip, host_ip, frame);
    CHECK(syncplay_ndp_advertise(frame, size, host_ip, host_mac, reply, 80) == 0);

    /* TCP SYN to port 7000, SYN+ACK, UDP 5353 and a non-IPv6 frame. */
    memset(tcp, 0, sizeof(tcp));
    tcp[0] = 0xc0;
    tcp[2] = 0x1b;
    tcp[3] = 0x58;
    tcp[12] = 0x50;
    tcp[13] = 0x02;
    size = ipv6_frame(phone_ip, host_ip, 6, tcp, sizeof(tcp), frame);
    syncplay_frame_classify(frame, size, host_ip, &kind);
    CHECK(kind.tcp_syn && kind.destination_port == 7000 && kind.to_address && kind.icmpv6_type == -1);
    tcp[13] = 0x12;
    size = ipv6_frame(phone_ip, host_ip, 6, tcp, sizeof(tcp), frame);
    syncplay_frame_classify(frame, size, host_ip, &kind);
    CHECK(!kind.tcp_syn);
    memset(udp, 0, sizeof(udp));
    udp[2] = 0x14;
    udp[3] = 0xe9;
    size = ipv6_frame(phone_ip, host_ip, 17, udp, sizeof(udp), frame);
    syncplay_frame_classify(frame, size, host_ip, &kind);
    CHECK(kind.destination_port == 5353 && !kind.tcp_syn);
    frame[12] = 0x08;
    frame[13] = 0x00;
    syncplay_frame_classify(frame, size, host_ip, &kind);
    CHECK(kind.ethertype == 0x0800 && !kind.ipv6);
    syncplay_frame_classify(frame, 10, host_ip, &kind);
    CHECK(kind.ethertype == 0 && !kind.ipv6);
}

static void test_announcements(void)
{
    static const uint8_t unspecified[16];
    uint8_t frame[128];
    struct syncplay_frame_class kind;
    size_t size;

    /* Duplicate address detection: from ::, to ff02::1:ff00:2. */
    size = syncplay_ncm_announcement(SYNCPLAY_NCM_DAD_SOLICITATION, host_ip, host_mac, frame,
                                     sizeof(frame));
    CHECK(size == 14 + 40 + 24);
    CHECK(memcmp(frame, "\x33\x33\xff\x00\x00\x02", 6) == 0 && memcmp(frame + 6, host_mac, 6) == 0);
    CHECK(memcmp(frame + 22, unspecified, 16) == 0 && memcmp(frame + 38, solicited_node, 16) == 0);
    CHECK(frame[54] == 135 && memcmp(frame + 62, host_ip, 16) == 0 && checksum_ok(frame, size));
    syncplay_frame_classify(frame, size, host_ip, &kind);
    CHECK(kind.icmpv6_type == 135 && kind.solicits_address);

    /* Unsolicited advertisement: to all nodes, Override, with the MAC. */
    size = syncplay_ncm_announcement(SYNCPLAY_NCM_UNSOLICITED_ADVERTISEMENT, host_ip, host_mac,
                                     frame, sizeof(frame));
    CHECK(size == 14 + 40 + 32);
    CHECK(memcmp(frame, "\x33\x33\x00\x00\x00\x01", 6) == 0 && frame[39] == 0x02 && frame[53] == 1);
    CHECK(memcmp(frame + 22, host_ip, 16) == 0 && frame[54] == 136 && frame[58] == 0x20);
    CHECK(frame[78] == 2 && memcmp(frame + 80, host_mac, 6) == 0 && checksum_ok(frame, size));

    /* Router solicitation: to all routers, with the source MAC option. */
    size = syncplay_ncm_announcement(SYNCPLAY_NCM_ROUTER_SOLICITATION, host_ip, host_mac, frame,
                                     sizeof(frame));
    CHECK(size == 14 + 40 + 16);
    CHECK(memcmp(frame, "\x33\x33\x00\x00\x00\x02", 6) == 0 && frame[53] == 2);
    CHECK(frame[54] == 133 && frame[62] == 1 && frame[63] == 1 && memcmp(frame + 64, host_mac, 6) == 0);
    CHECK(checksum_ok(frame, size));

    CHECK(syncplay_ncm_announcement(SYNCPLAY_NCM_ROUTER_SOLICITATION, host_ip, host_mac, frame, 60) == 0);
}

/* Revision 24: TCP segments over IPv6, built and parsed back, with the
 * checksum verified independently. */
static void test_tcp6(void)
{
    static const uint8_t request[] = "GET /info RTSP/1.0\r\n\r\n";
    struct syncplay_tcp6_segment segment, parsed;
    uint8_t frame[256];
    size_t size;

    memset(&segment, 0, sizeof(segment));
    memcpy(segment.source_mac, host_mac, 6);
    memcpy(segment.destination_mac, phone_mac, 6);
    memcpy(segment.source, host_ip, 16);
    memcpy(segment.destination, phone_ip, 16);
    segment.source_port = 7000;
    segment.destination_port = 49152;
    segment.sequence = 0x01020304u;
    segment.acknowledgement = 0xa0b0c0d1u;
    segment.flags = SYNCPLAY_TCP6_SYN | SYNCPLAY_TCP6_ACK;
    segment.window = 65535;

    /* SYN-ACK with the MSS option. */
    size = syncplay_tcp6_build(&segment, 1440, frame, sizeof(frame));
    CHECK(size == 14 + 40 + 24);
    CHECK(memcmp(frame, phone_mac, 6) == 0 && memcmp(frame + 6, host_mac, 6) == 0);
    CHECK(frame[12] == 0x86 && frame[13] == 0xdd && frame[18] == 0 && frame[19] == 24 &&
          frame[20] == 6 && frame[21] == 64);
    CHECK(frame[54] == 0x1b && frame[55] == 0x58 && frame[56] == 0xc0 && frame[57] == 0x00);
    CHECK(frame[58] == 1 && frame[61] == 4 && frame[62] == 0xa0 && frame[65] == 0xd1);
    CHECK(frame[66] == 0x60 && frame[67] == 0x12 && frame[68] == 0xff && frame[69] == 0xff);
    CHECK(frame[74] == 2 && frame[75] == 4 && frame[76] == 0x05 && frame[77] == 0xa0);
    CHECK(checksum_ok(frame, size));
    CHECK(syncplay_tcp6_parse(frame, size, &parsed) == 0);
    CHECK(parsed.source_port == 7000 && parsed.destination_port == 49152 &&
          parsed.sequence == 0x01020304u && parsed.acknowledgement == 0xa0b0c0d1u &&
          parsed.flags == 0x12 && parsed.window == 65535 && parsed.payload_size == 0);
    CHECK(memcmp(parsed.source, host_ip, 16) == 0 && memcmp(parsed.destination_mac, phone_mac, 6) == 0);

    /* Data with an odd length. */
    segment.flags = SYNCPLAY_TCP6_ACK | SYNCPLAY_TCP6_PSH;
    segment.payload = request;
    segment.payload_size = sizeof(request) - 2;
    size = syncplay_tcp6_build(&segment, 0, frame, sizeof(frame));
    CHECK(size == 14 + 40 + 20 + sizeof(request) - 2);
    CHECK(checksum_ok(frame, size));
    CHECK(syncplay_tcp6_parse(frame, size, &parsed) == 0);
    CHECK(parsed.payload_size == sizeof(request) - 2 &&
          memcmp(parsed.payload, request, sizeof(request) - 2) == 0);

    /* Rejected: a flipped payload byte, a truncated frame, UDP, too small. */
    frame[size - 1] ^= 0x01;
    CHECK(syncplay_tcp6_parse(frame, size, &parsed) == -1);
    frame[size - 1] ^= 0x01;
    CHECK(syncplay_tcp6_parse(frame, size - 1, &parsed) == -1);
    frame[20] = 17;
    CHECK(syncplay_tcp6_parse(frame, size, &parsed) == -1);
    CHECK(syncplay_tcp6_build(&segment, 0, frame, 60) == 0);
}

/* Revision 27: UDP datagrams over IPv6, built and parsed back, with the
 * checksum verified independently. */
static void test_udp6(void)
{
    static const uint8_t ntp[32] = { 0x80, 0xd2, 0x00, 0x07, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    struct syncplay_udp6_datagram datagram, parsed;
    uint8_t frame[256];
    size_t size;

    memset(&datagram, 0, sizeof(datagram));
    memcpy(datagram.source_mac, host_mac, 6);
    memcpy(datagram.destination_mac, phone_mac, 6);
    memcpy(datagram.source, host_ip, 16);
    memcpy(datagram.destination, phone_ip, 16);
    datagram.source_port = 7011;
    datagram.destination_port = 50123;
    datagram.payload = ntp;
    datagram.payload_size = sizeof(ntp);
    size = syncplay_udp6_build(&datagram, frame, sizeof(frame));
    CHECK(size == 14 + 40 + 8 + 32);
    CHECK(frame[20] == 17 && frame[21] == 64 && frame[18] == 0 && frame[19] == 40);
    CHECK(frame[54] == 0x1b && frame[55] == 0x63 && frame[56] == 0xc3 && frame[57] == 0xcb);
    CHECK(frame[58] == 0 && frame[59] == 40 && (frame[60] != 0 || frame[61] != 0));
    CHECK(checksum_ok(frame, size));
    CHECK(syncplay_udp6_parse(frame, size, &parsed) == 0);
    CHECK(parsed.source_port == 7011 && parsed.destination_port == 50123 &&
          parsed.payload_size == 32 && memcmp(parsed.payload, ntp, 32) == 0 &&
          memcmp(parsed.destination, phone_ip, 16) == 0 &&
          memcmp(parsed.source_mac, host_mac, 6) == 0);

    /* An odd length, then rejections: a flipped byte, a zero checksum,
     * TCP, a truncated frame, a length past the IPv6 payload. */
    datagram.payload_size = 31;
    size = syncplay_udp6_build(&datagram, frame, sizeof(frame));
    CHECK(size == 14 + 40 + 8 + 31 && checksum_ok(frame, size));
    CHECK(syncplay_udp6_parse(frame, size, &parsed) == 0 && parsed.payload_size == 31);
    frame[size - 1] ^= 0x01;
    CHECK(syncplay_udp6_parse(frame, size, &parsed) == -1);
    frame[size - 1] ^= 0x01;
    frame[60] = frame[61] = 0;
    CHECK(syncplay_udp6_parse(frame, size, &parsed) == -1);
    size = syncplay_udp6_build(&datagram, frame, sizeof(frame));
    frame[20] = 6;
    CHECK(syncplay_udp6_parse(frame, size, &parsed) == -1);
    frame[20] = 17;
    CHECK(syncplay_udp6_parse(frame, size - 1, &parsed) == -1);
    frame[59] = 200;
    CHECK(syncplay_udp6_parse(frame, size, &parsed) == -1);
    CHECK(syncplay_udp6_build(&datagram, frame, 60) == 0);
}

int main(void)
{
    test_tcp6();
    test_udp6();
    test_announcements();
    test_ntb16();
    test_ntb16_stream();
    test_classify_and_advertise();
    if (failures != 0) {
        fprintf(stderr, "NCM fixture: %d failure(s)\n", failures);
        return 1;
    }
    printf("NCM fixture passed NTB16 framing, padding, multi-datagram parsing, malformed blocks, "
           "reassembly across reads (split, coalesced, pad, resync), "
           "classification, neighbour advertisements, IPv6 TCP segments and UDP datagrams.\n");
    return 0;
}
