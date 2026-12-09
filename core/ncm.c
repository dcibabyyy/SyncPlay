/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See ncm.h for provenance. */
#include "ncm.h"

#include <string.h>

enum {
    NTH16_SIZE = 12,
    NDP16_HEADER = 8,
    ETHERTYPE_IPV6 = 0x86dd,
    NEXT_ICMPV6 = 58,
    NEXT_TCP = 6,
    NEXT_UDP = 17,
    ICMPV6_NEIGHBOR_SOLICITATION = 135,
    ICMPV6_NEIGHBOR_ADVERTISEMENT = 136,
    NA_SIZE = 24 + 8 /* advertisement and target link-layer option */
};

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static void put_le16(uint8_t *p, size_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

int syncplay_ntb16_parse(const uint8_t *block, size_t size, syncplay_ncm_datagram callback,
                         void *context)
{
    size_t block_length, ndp, guard = 0;
    int count = 0;

    if (block == NULL || size < NTH16_SIZE || memcmp(block, "NCMH", 4) != 0 ||
        le16(block + 4) != NTH16_SIZE)
        return -1;
    block_length = le16(block + 8);
    if (block_length < NTH16_SIZE || block_length > size)
        return -1;
    ndp = le16(block + 10);
    /* Follow the NDP16 chain; each lists (index, length) pairs ended by 0,0. */
    while (ndp != 0) {
        size_t ndp_length, entry;

        if (++guard > 16 || ndp < NTH16_SIZE || ndp % 4 != 0 || ndp + NDP16_HEADER > block_length ||
            (memcmp(block + ndp, "NCM0", 4) != 0 && memcmp(block + ndp, "NCM1", 4) != 0))
            return -1;
        ndp_length = le16(block + ndp + 4);
        if (ndp_length < NDP16_HEADER + 8 || ndp_length % 4 != 0 || ndp + ndp_length > block_length)
            return -1;
        for (entry = ndp + NDP16_HEADER; entry + 4 <= ndp + ndp_length; entry += 4) {
            size_t index = le16(block + entry), length = le16(block + entry + 2);

            if (index == 0 || length == 0)
                break;
            if (index < NTH16_SIZE || length > block_length || index > block_length - length)
                return -1;
            if (callback != NULL)
                callback(context, block + index, length);
            count++;
        }
        ndp = le16(block + ndp + 6);
    }
    return count;
}

void syncplay_ntb16_stream_reset(struct syncplay_ntb16_stream *stream)
{
    stream->size = 0;
    stream->blocks = stream->bad_blocks = stream->resyncs = 0;
    stream->skipped_bytes = stream->pads = stream->overflows = 0;
}

static void stream_drop(struct syncplay_ntb16_stream *stream, size_t count)
{
    memmove(stream->data, stream->data + count, stream->size - count);
    stream->size -= count;
}

int syncplay_ntb16_stream_push(struct syncplay_ntb16_stream *stream, const uint8_t *bytes,
                               size_t size, syncplay_ncm_datagram callback, void *context)
{
    int completed = 0;

    if (stream == NULL || (bytes == NULL && size != 0))
        return 0;
    if (size > SYNCPLAY_NTB16_STREAM_CAPACITY) {
        stream->skipped_bytes += size;
        stream->overflows++;
        return 0;
    }
    if (stream->size + size > SYNCPLAY_NTB16_STREAM_CAPACITY) {
        stream->skipped_bytes += stream->size;
        stream->overflows++;
        stream->size = 0;
    }
    memcpy(stream->data + stream->size, bytes, size);
    stream->size += size;
    for (;;) {
        size_t block_length;

        if (stream->size >= 4 && memcmp(stream->data, "NCMH", 4) != 0) {
            size_t at;

            for (at = 1; at + 4 <= stream->size; at++)
                if (memcmp(stream->data + at, "NCMH", 4) == 0)
                    break;
            if (at + 4 > stream->size)
                at = stream->size - 3; /* keep what may begin the next header */
            if (at == 1 && stream->size >= 5 && memcmp(stream->data + 1, "NCMH", 4) == 0)
                stream->pads++; /* one byte, then a header: the pad */
            else
                stream->resyncs++;
            stream->skipped_bytes += at;
            stream_drop(stream, at);
            continue;
        }
        if (stream->size < NTH16_SIZE)
            break;
        block_length = le16(stream->data + 8);
        if (le16(stream->data + 4) != NTH16_SIZE || block_length < NTH16_SIZE) {
            stream->resyncs++;
            stream->skipped_bytes += 4;
            stream_drop(stream, 4);
            continue;
        }
        if (stream->size < block_length)
            break;
        if (syncplay_ntb16_parse(stream->data, block_length, callback, context) < 0) {
            stream->bad_blocks++;
        } else {
            stream->blocks++;
            completed++;
        }
        stream_drop(stream, block_length);
    }
    return completed;
}

size_t syncplay_ntb16_build(const uint8_t *frame, size_t frame_size, uint16_t sequence,
                            size_t packet_size, uint8_t *output, size_t capacity)
{
    size_t total = SYNCPLAY_NTB16_OVERHEAD + frame_size;

    if (frame == NULL || frame_size == 0)
        return 0;
    if (packet_size != 0 && total % packet_size == 0)
        total++;
    if (output == NULL || total > capacity || total > 0xffff)
        return 0;
    memset(output, 0, total);
    memcpy(output, "NCMH", 4);
    put_le16(output + 4, NTH16_SIZE);
    put_le16(output + 6, sequence);
    put_le16(output + 8, total);
    put_le16(output + 10, NTH16_SIZE);            /* NDP16 right after the header */
    memcpy(output + 12, "NCM0", 4);
    put_le16(output + 16, 16);                    /* header, one entry, terminator */
    put_le16(output + 18, 0);                     /* no next NDP */
    put_le16(output + 20, SYNCPLAY_NTB16_OVERHEAD);
    put_le16(output + 22, frame_size);
    memcpy(output + SYNCPLAY_NTB16_OVERHEAD, frame, frame_size);
    return total;
}

void syncplay_frame_classify(const uint8_t *frame, size_t size, const uint8_t address[16],
                             struct syncplay_frame_class *out)
{
    const uint8_t *ip, *payload;
    size_t payload_size;

    memset(out, 0, sizeof(*out));
    out->icmpv6_type = -1;
    out->destination_port = -1;
    if (frame == NULL || size < SYNCPLAY_ETHERNET_HEADER)
        return;
    out->ethertype = be16(frame + 12);
    if (out->ethertype != ETHERTYPE_IPV6 ||
        size < SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER)
        return;
    ip = frame + SYNCPLAY_ETHERNET_HEADER;
    if ((ip[0] >> 4) != 6)
        return;
    out->ipv6 = 1;
    out->next_header = ip[6];
    out->to_address = address != NULL && memcmp(ip + 24, address, 16) == 0;
    payload = ip + SYNCPLAY_IPV6_HEADER;
    payload_size = size - SYNCPLAY_ETHERNET_HEADER - SYNCPLAY_IPV6_HEADER;
    if ((size_t)be16(ip + 4) < payload_size)
        payload_size = be16(ip + 4);
    if (out->next_header == NEXT_ICMPV6 && payload_size >= 4) {
        out->icmpv6_type = payload[0];
        out->solicits_address = payload[0] == ICMPV6_NEIGHBOR_SOLICITATION && payload_size >= 24 &&
                                address != NULL && memcmp(payload + 8, address, 16) == 0;
    } else if (out->next_header == NEXT_TCP && payload_size >= 20) {
        out->destination_port = be16(payload + 2);
        out->tcp_syn = (payload[13] & 0x12) == 0x02;
    } else if (out->next_header == NEXT_UDP && payload_size >= 8) {
        out->destination_port = be16(payload + 2);
    }
}

/* One's-complement sum for the ICMPv6 checksum (pseudo-header included). */
static uint32_t sum16(uint32_t sum, const uint8_t *bytes, size_t size)
{
    size_t i;

    for (i = 0; i + 1 < size; i += 2)
        sum += (uint32_t)((bytes[i] << 8) | bytes[i + 1]);
    if (size % 2 != 0)
        sum += (uint32_t)(bytes[size - 1] << 8);
    return sum;
}

static uint16_t finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

/* Ethernet + IPv6 (hop limit 255) + ICMPv6 with its checksum. */
static size_t icmpv6_frame(const uint8_t ethernet_destination[6], const uint8_t mac[6],
                           const uint8_t source[16], const uint8_t destination[16],
                           const uint8_t *icmp, size_t icmp_size, uint8_t *output,
                           size_t capacity)
{
    size_t total = SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + icmp_size;
    uint8_t length_field[4], next[4] = { 0, 0, 0, NEXT_ICMPV6 }, *ip, *body;
    uint32_t sum;

    if (output == NULL || capacity < total || icmp_size > 0xffff)
        return 0;
    memset(output, 0, total);
    memcpy(output, ethernet_destination, 6);
    memcpy(output + 6, mac, 6);
    output[12] = 0x86;
    output[13] = 0xdd;
    ip = output + SYNCPLAY_ETHERNET_HEADER;
    ip[0] = 0x60;
    ip[4] = (uint8_t)(icmp_size >> 8);
    ip[5] = (uint8_t)icmp_size;
    ip[6] = NEXT_ICMPV6;
    ip[7] = 255;
    memcpy(ip + 8, source, 16);
    memcpy(ip + 24, destination, 16);
    body = ip + SYNCPLAY_IPV6_HEADER;
    memcpy(body, icmp, icmp_size);
    body[2] = body[3] = 0;
    length_field[0] = length_field[1] = 0;
    length_field[2] = (uint8_t)(icmp_size >> 8);
    length_field[3] = (uint8_t)icmp_size;
    sum = sum16(0, ip + 8, 32);
    sum = sum16(sum, length_field, 4);
    sum = sum16(sum, next, 4);
    sum = sum16(sum, body, icmp_size);
    sum = finish(sum);
    body[2] = (uint8_t)(sum >> 8);
    body[3] = (uint8_t)sum;
    return total;
}

size_t syncplay_ncm_announcement(enum syncplay_ncm_announcement kind, const uint8_t address[16],
                                 const uint8_t mac[6], uint8_t *output, size_t capacity)
{
    static const uint8_t unspecified[16];
    static const uint8_t all_nodes[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
    static const uint8_t all_routers[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2 };
    uint8_t icmp[32], solicited[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xff, 0, 0, 0 };
    uint8_t ethernet[6] = { 0x33, 0x33, 0, 0, 0, 0 };

    if (address == NULL || mac == NULL)
        return 0;
    memset(icmp, 0, sizeof(icmp));
    switch (kind) {
    case SYNCPLAY_NCM_DAD_SOLICITATION:
        /* To the solicited-node group of address, no source MAC option. */
        memcpy(solicited + 13, address + 13, 3);
        memcpy(ethernet + 2, solicited + 12, 4);
        icmp[0] = ICMPV6_NEIGHBOR_SOLICITATION;
        memcpy(icmp + 8, address, 16);
        return icmpv6_frame(ethernet, mac, unspecified, solicited, icmp, 24, output, capacity);
    case SYNCPLAY_NCM_UNSOLICITED_ADVERTISEMENT:
        ethernet[5] = 1;
        icmp[0] = ICMPV6_NEIGHBOR_ADVERTISEMENT;
        icmp[4] = 0x20; /* Override */
        memcpy(icmp + 8, address, 16);
        icmp[24] = 2;
        icmp[25] = 1;
        memcpy(icmp + 26, mac, 6);
        return icmpv6_frame(ethernet, mac, address, all_nodes, icmp, 32, output, capacity);
    case SYNCPLAY_NCM_ROUTER_SOLICITATION:
        ethernet[5] = 2;
        icmp[0] = 133;
        icmp[8] = 1;   /* source link-layer address */
        icmp[9] = 1;
        memcpy(icmp + 10, mac, 6);
        return icmpv6_frame(ethernet, mac, address, all_routers, icmp, 16, output, capacity);
    }
    return 0;
}

size_t syncplay_ndp_advertise(const uint8_t *frame, size_t size, const uint8_t address[16],
                              const uint8_t mac[6], uint8_t *output, size_t capacity)
{
    static const uint8_t all_nodes[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
    static const uint8_t unspecified[16];
    struct syncplay_frame_class kind;
    const uint8_t *request_ip;
    uint8_t *ip, *icmp, length_field[4] = { 0, 0, 0, NA_SIZE }, next[4] = { 0, 0, 0, NEXT_ICMPV6 };
    size_t total = SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + NA_SIZE;
    uint32_t sum;
    int duplicate_detection;

    if (address == NULL || mac == NULL || output == NULL || capacity < total)
        return 0;
    syncplay_frame_classify(frame, size, address, &kind);
    if (!kind.solicits_address)
        return 0;
    request_ip = frame + SYNCPLAY_ETHERNET_HEADER;
    /* RFC 4861 7.2.4: a solicitation from :: (duplicate address detection)
     * is answered to all nodes, unsolicited. */
    duplicate_detection = memcmp(request_ip + 8, unspecified, 16) == 0;
    memset(output, 0, total);
    memcpy(output, frame + 6, 6);                   /* to the solicitor's MAC */
    memcpy(output + 6, mac, 6);
    output[12] = 0x86;
    output[13] = 0xdd;
    ip = output + SYNCPLAY_ETHERNET_HEADER;
    ip[0] = 0x60;
    ip[5] = NA_SIZE;
    ip[6] = NEXT_ICMPV6;
    ip[7] = 255;
    memcpy(ip + 8, address, 16);
    memcpy(ip + 24, duplicate_detection ? all_nodes : request_ip + 8, 16);
    icmp = ip + SYNCPLAY_IPV6_HEADER;
    icmp[0] = ICMPV6_NEIGHBOR_ADVERTISEMENT;
    icmp[4] = duplicate_detection ? 0x20 : 0x60;    /* Solicited unless DAD; Override */
    memcpy(icmp + 8, address, 16);
    icmp[24] = 2;                                   /* target link-layer address */
    icmp[25] = 1;
    memcpy(icmp + 26, mac, 6);
    sum = sum16(0, ip + 8, 32);                     /* source and destination */
    sum = sum16(sum, length_field, 4);
    sum = sum16(sum, next, 4);
    sum = sum16(sum, icmp, NA_SIZE);
    sum = finish(sum);
    icmp[2] = (uint8_t)(sum >> 8);
    icmp[3] = (uint8_t)sum;
    return total;
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void put_be16(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static void put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

/* The TCP or UDP checksum over the IPv6 pseudo-header and the segment. */
static uint16_t upper_checksum(const uint8_t *ip, uint8_t next, const uint8_t *data, size_t size)
{
    uint8_t pseudo[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    uint32_t sum;

    pseudo[7] = next;
    put_be32(pseudo, (uint32_t)size);
    sum = sum16(0, ip + 8, 32);
    sum = sum16(sum, pseudo, 8);
    sum = sum16(sum, data, size);
    return finish(sum);
}

static uint16_t tcp6_checksum(const uint8_t *ip, const uint8_t *tcp, size_t tcp_size)
{
    return upper_checksum(ip, NEXT_TCP, tcp, tcp_size);
}

int syncplay_tcp6_parse(const uint8_t *frame, size_t size, struct syncplay_tcp6_segment *out)
{
    const uint8_t *ip, *tcp;
    size_t ip_payload, offset;

    if (frame == NULL || out == NULL ||
        size < SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + 20 ||
        be16(frame + 12) != ETHERTYPE_IPV6)
        return -1;
    ip = frame + SYNCPLAY_ETHERNET_HEADER;
    ip_payload = be16(ip + 4);
    if ((ip[0] >> 4) != 6 || ip[6] != NEXT_TCP || ip_payload < 20 ||
        ip_payload > size - SYNCPLAY_ETHERNET_HEADER - SYNCPLAY_IPV6_HEADER)
        return -1;
    tcp = ip + SYNCPLAY_IPV6_HEADER;
    offset = (size_t)(tcp[12] >> 4) * 4;
    if (offset < 20 || offset > ip_payload || tcp6_checksum(ip, tcp, ip_payload) != 0)
        return -1;
    memset(out, 0, sizeof(*out));
    memcpy(out->destination_mac, frame, 6);
    memcpy(out->source_mac, frame + 6, 6);
    memcpy(out->source, ip + 8, 16);
    memcpy(out->destination, ip + 24, 16);
    out->source_port = be16(tcp);
    out->destination_port = be16(tcp + 2);
    out->sequence = be32(tcp + 4);
    out->acknowledgement = be32(tcp + 8);
    out->flags = tcp[13];
    out->window = be16(tcp + 14);
    out->payload = tcp + offset;
    out->payload_size = ip_payload - offset;
    return 0;
}

size_t syncplay_tcp6_build(const struct syncplay_tcp6_segment *segment, uint16_t mss,
                           uint8_t *output, size_t capacity)
{
    size_t header = mss != 0 ? 24 : 20, tcp_size, total;
    uint8_t *ip, *tcp;
    uint16_t sum;

    if (segment == NULL || output == NULL || (segment->payload_size > 0 && segment->payload == NULL))
        return 0;
    tcp_size = header + segment->payload_size;
    total = SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + tcp_size;
    if (tcp_size > 0xffff || capacity < total)
        return 0;
    memset(output, 0, SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + header);
    memcpy(output, segment->destination_mac, 6);
    memcpy(output + 6, segment->source_mac, 6);
    output[12] = 0x86;
    output[13] = 0xdd;
    ip = output + SYNCPLAY_ETHERNET_HEADER;
    ip[0] = 0x60;
    put_be16(ip + 4, (uint32_t)tcp_size);
    ip[6] = NEXT_TCP;
    ip[7] = 64;
    memcpy(ip + 8, segment->source, 16);
    memcpy(ip + 24, segment->destination, 16);
    tcp = ip + SYNCPLAY_IPV6_HEADER;
    put_be16(tcp, segment->source_port);
    put_be16(tcp + 2, segment->destination_port);
    put_be32(tcp + 4, segment->sequence);
    put_be32(tcp + 8, segment->acknowledgement);
    tcp[12] = (uint8_t)((header / 4) << 4);
    tcp[13] = segment->flags;
    put_be16(tcp + 14, segment->window);
    if (mss != 0) {
        tcp[20] = 2;
        tcp[21] = 4;
        put_be16(tcp + 22, mss);
    }
    if (segment->payload_size > 0)
        memcpy(tcp + header, segment->payload, segment->payload_size);
    sum = tcp6_checksum(ip, tcp, tcp_size);
    put_be16(tcp + 16, sum);
    return total;
}

int syncplay_udp6_parse(const uint8_t *frame, size_t size, struct syncplay_udp6_datagram *out)
{
    const uint8_t *ip, *udp;
    size_t ip_payload, length;

    if (frame == NULL || out == NULL ||
        size < SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + 8 ||
        be16(frame + 12) != ETHERTYPE_IPV6)
        return -1;
    ip = frame + SYNCPLAY_ETHERNET_HEADER;
    ip_payload = be16(ip + 4);
    if ((ip[0] >> 4) != 6 || ip[6] != NEXT_UDP || ip_payload < 8 ||
        ip_payload > size - SYNCPLAY_ETHERNET_HEADER - SYNCPLAY_IPV6_HEADER)
        return -1;
    udp = ip + SYNCPLAY_IPV6_HEADER;
    length = be16(udp + 4);
    if (length < 8 || length > ip_payload || be16(udp + 6) == 0 ||
        upper_checksum(ip, NEXT_UDP, udp, length) != 0)
        return -1;
    memset(out, 0, sizeof(*out));
    memcpy(out->destination_mac, frame, 6);
    memcpy(out->source_mac, frame + 6, 6);
    memcpy(out->source, ip + 8, 16);
    memcpy(out->destination, ip + 24, 16);
    out->source_port = be16(udp);
    out->destination_port = be16(udp + 2);
    out->payload = udp + 8;
    out->payload_size = length - 8;
    return 0;
}

size_t syncplay_udp6_build(const struct syncplay_udp6_datagram *datagram, uint8_t *output,
                           size_t capacity)
{
    size_t udp_size, total;
    uint8_t *ip, *udp;
    uint16_t sum;

    if (datagram == NULL || output == NULL ||
        (datagram->payload_size > 0 && datagram->payload == NULL))
        return 0;
    udp_size = 8 + datagram->payload_size;
    total = SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + udp_size;
    if (udp_size > 0xffff || capacity < total)
        return 0;
    memset(output, 0, SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + 8);
    memcpy(output, datagram->destination_mac, 6);
    memcpy(output + 6, datagram->source_mac, 6);
    output[12] = 0x86;
    output[13] = 0xdd;
    ip = output + SYNCPLAY_ETHERNET_HEADER;
    ip[0] = 0x60;
    put_be16(ip + 4, (uint32_t)udp_size);
    ip[6] = NEXT_UDP;
    ip[7] = 64;
    memcpy(ip + 8, datagram->source, 16);
    memcpy(ip + 24, datagram->destination, 16);
    udp = ip + SYNCPLAY_IPV6_HEADER;
    put_be16(udp, datagram->source_port);
    put_be16(udp + 2, datagram->destination_port);
    put_be16(udp + 4, (uint32_t)udp_size);
    if (datagram->payload_size > 0)
        memcpy(udp + 8, datagram->payload, datagram->payload_size);
    sum = upper_checksum(ip, NEXT_UDP, udp, udp_size);
    if (sum == 0)
        sum = 0xffff; /* RFC 768: a computed zero goes out as all ones */
    put_be16(udp + 6, sum);
    return total;
}
