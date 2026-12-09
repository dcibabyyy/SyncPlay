/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See airplay-screen.h for the DiPlay files this follows (commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0, Copyright (c) the
 * DiPlay contributors). Written in C for SyncPlay, 2026. */
#include "airplay-screen.h"

#include <stdio.h>
#include <string.h>

#include "airplay-crypto.h"

int syncplay_screen_key(const uint8_t shared[32], uint64_t connection_id, uint8_t key[32])
{
    char salt[64];

    snprintf(salt, sizeof(salt), "DataStream-Salt%llu", (unsigned long long)connection_id);
    return syncplay_hkdf_sha512(key, 32, shared, 32, salt, "DataStream-Output-Encryption-Key");
}

void syncplay_screen_reader_init(struct syncplay_screen_reader *r, const uint8_t key[32],
                                 uint8_t *body, size_t body_capacity)
{
    memset(r, 0, sizeof(*r));
    memcpy(r->key, key, 32);
    r->body = body;
    r->body_capacity = body_capacity;
}

static uint64_t le64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;

    for (i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

/* A whole message is in header and body: decrypt a frame and hand it on. */
static int deliver(struct syncplay_screen_reader *r, syncplay_screen_callback callback,
                   void *context)
{
    struct syncplay_screen_message m;
    uint64_t raw = le64(r->header + 8);

    memset(&m, 0, sizeof(m));
    m.opcode = r->header[4];
    m.sender_ns = (raw >> 32) * 1000000000u + (((raw & 0xffffffffu) * 1000000000u) >> 32);
    m.payload = r->body;
    m.payload_size = r->body_size;
    r->messages++;
    if (m.opcode == SYNCPLAY_SCREEN_OP_FRAME) {
        uint8_t nonce[12];
        int i;

        /* As DiPlay: a frame shorter than its tag is skipped. */
        if (r->body_size < SYNCPLAY_SCREEN_TAG)
            return 0;
        memset(nonce, 0, sizeof(nonce));
        for (i = 0; i < 8; i++)
            nonce[4 + i] = (uint8_t)(r->counter >> (8 * i));
        m.payload_size = r->body_size - SYNCPLAY_SCREEN_TAG;
        if (syncplay_aead_open(r->key, nonce, r->header, SYNCPLAY_SCREEN_HEADER, r->body,
                               m.payload_size, r->body + m.payload_size, r->body) != 0) {
            r->failed = 2;
            return -1;
        }
        r->counter++;
        r->frames++;
    } else if (m.opcode == SYNCPLAY_SCREEN_OP_CONFIG) {
        r->configs++;
    } else {
        r->others++;
    }
    if (callback != NULL)
        callback(context, &m);
    return 0;
}

int syncplay_screen_feed(struct syncplay_screen_reader *r, const uint8_t *data, size_t size,
                         syncplay_screen_callback callback, void *context)
{
    while (!r->failed && size > 0) {
        size_t take;

        if (r->header_have < SYNCPLAY_SCREEN_HEADER) {
            take = SYNCPLAY_SCREEN_HEADER - r->header_have;
            if (take > size)
                take = size;
            memcpy(r->header + r->header_have, data, take);
            r->header_have += take;
            data += take;
            size -= take;
            if (r->header_have < SYNCPLAY_SCREEN_HEADER)
                break;
            r->body_size = (size_t)r->header[0] | ((size_t)r->header[1] << 8) |
                           ((size_t)r->header[2] << 16) | ((size_t)r->header[3] << 24);
            r->body_have = 0;
            if (r->body_size > r->body_capacity) {
                r->failed = 1;
                break;
            }
        } else {
            take = r->body_size - r->body_have;
            if (take > size)
                take = size;
            memcpy(r->body + r->body_have, data, take);
            r->body_have += take;
            data += take;
            size -= take;
        }
        if (r->header_have == SYNCPLAY_SCREEN_HEADER && r->body_have == r->body_size) {
            r->header_have = 0;
            if (deliver(r, callback, context) != 0)
                break;
        }
    }
    return r->failed ? -1 : 0;
}

/* ---- H.264 ---- */

struct bits {
    const uint8_t *data;
    size_t size, pos; /* in bits */
    int bad;
};

static unsigned bit(struct bits *b)
{
    unsigned v;

    if (b->pos >= b->size * 8) {
        b->bad = 1;
        return 0;
    }
    v = (b->data[b->pos / 8] >> (7 - b->pos % 8)) & 1u;
    b->pos++;
    return v;
}

static unsigned bits_read(struct bits *b, int n)
{
    unsigned v = 0;

    while (n-- > 0)
        v = (v << 1) | bit(b);
    return v;
}

static unsigned ue(struct bits *b)
{
    int zeros = 0;

    while (!b->bad && bit(b) == 0) {
        if (++zeros > 31) {
            b->bad = 1;
            return 0;
        }
    }
    return ((1u << zeros) - 1u) + bits_read(b, zeros);
}

static int se(struct bits *b)
{
    unsigned v = ue(b);

    return (v & 1) ? (int)((v + 1) / 2) : -(int)(v / 2);
}

static void skip_scaling_list(struct bits *b, int count)
{
    int last = 8, next = 8, j;

    for (j = 0; j < count && !b->bad; j++) {
        if (next != 0)
            next = (last + se(b) + 256) % 256;
        last = next == 0 ? last : next;
    }
}

int syncplay_h264_sps_size(const uint8_t *sps, size_t size, int *width, int *height,
                           int *chroma_format)
{
    uint8_t rbsp[256];
    size_t n = 0, i, zeros = 0;
    struct bits b;
    unsigned profile, chroma = 1, separate = 0, poc_type, mbs_w, map_h, frame_mbs_only;
    unsigned crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    long w, h;
    int unit_x, unit_y;

    if (sps == NULL || size < 4 || (sps[0] & 0x1f) != 7)
        return -1;
    /* RBSP: drop the emulation prevention bytes (00 00 03). */
    for (i = 1; i < size && n < sizeof(rbsp); i++) {
        if (zeros >= 2 && sps[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = sps[i] == 0 ? zeros + 1 : 0;
        rbsp[n++] = sps[i];
    }
    b.data = rbsp;
    b.size = n;
    b.pos = 0;
    b.bad = 0;
    profile = bits_read(&b, 8);
    bits_read(&b, 16); /* constraint flags, reserved, level */
    ue(&b);            /* seq_parameter_set_id */
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 ||
        profile == 83 || profile == 86 || profile == 118 || profile == 128 || profile == 138 ||
        profile == 139 || profile == 134 || profile == 135) {
        chroma = ue(&b);
        if (chroma == 3)
            separate = bit(&b);
        ue(&b); /* bit_depth_luma_minus8 */
        ue(&b); /* bit_depth_chroma_minus8 */
        bit(&b); /* qpprime_y_zero_transform_bypass_flag */
        if (bit(&b)) { /* seq_scaling_matrix_present_flag */
            int lists = chroma != 3 ? 8 : 12, k;

            for (k = 0; k < lists && !b.bad; k++)
                if (bit(&b))
                    skip_scaling_list(&b, k < 6 ? 16 : 64);
        }
    }
    ue(&b); /* log2_max_frame_num_minus4 */
    poc_type = ue(&b);
    if (poc_type == 0) {
        ue(&b);
    } else if (poc_type == 1) {
        unsigned cycle, k;

        bit(&b);
        se(&b);
        se(&b);
        cycle = ue(&b);
        for (k = 0; k < cycle && k < 256 && !b.bad; k++)
            se(&b);
    }
    ue(&b);  /* max_num_ref_frames */
    bit(&b); /* gaps_in_frame_num_value_allowed_flag */
    mbs_w = ue(&b) + 1;
    map_h = ue(&b) + 1;
    frame_mbs_only = bit(&b);
    if (!frame_mbs_only)
        bit(&b);
    bit(&b); /* direct_8x8_inference_flag */
    if (bit(&b)) {
        crop_l = ue(&b);
        crop_r = ue(&b);
        crop_t = ue(&b);
        crop_b = ue(&b);
    }
    if (b.bad || chroma > 3 || mbs_w > 1024 || map_h > 1024)
        return -1;
    if (chroma == 0 || separate) {
        unit_x = 1;
        unit_y = 2 - (int)frame_mbs_only;
    } else {
        unit_x = chroma == 3 ? 1 : 2;
        unit_y = (chroma == 1 ? 2 : 1) * (2 - (int)frame_mbs_only);
    }
    w = (long)mbs_w * 16 - (long)unit_x * (long)(crop_l + crop_r);
    h = (long)(2 - frame_mbs_only) * (long)map_h * 16 - (long)unit_y * (long)(crop_t + crop_b);
    if (w <= 0 || h <= 0)
        return -1;
    *width = (int)w;
    *height = (int)h;
    if (chroma_format != NULL)
        *chroma_format = (int)chroma;
    return 0;
}

static int looks_like_avcc(const uint8_t *p, size_t size)
{
    size_t sps;

    if (size < 9 || (p[5] & 0x1f) < 1)
        return 0;
    sps = ((size_t)p[6] << 8) | p[7];
    return 8 + sps <= size && (p[8] & 0x1f) == 7;
}

int syncplay_h264_config_parse(const uint8_t *body, size_t size,
                               struct syncplay_h264_config *c)
{
    const uint8_t *a = NULL;
    size_t n = 0, i, pos, len;

    memset(c, 0, sizeof(*c));
    for (i = 4; i + 4 <= size; i++) {
        if (memcmp(body + i, "hvcC", 4) == 0)
            return -1;
        if (memcmp(body + i, "avcC", 4) == 0) {
            a = body + i + 4;
            n = size - i - 4;
            break;
        }
    }
    if (a == NULL) {
        if (!looks_like_avcc(body, size))
            return -1;
        a = body;
        n = size;
    }
    if (n < 7 || a[0] != 1 || (a[5] & 0x1f) < 1)
        return -1;
    c->avcc = a;
    c->avcc_size = n;
    c->profile = a[1];
    c->compatibility = a[2];
    c->level = a[3];
    c->length_size = (a[4] & 3) + 1;
    len = ((size_t)a[6] << 8) | a[7];
    if (8 + len > n)
        return -1;
    c->sps = a + 8;
    c->sps_size = len;
    pos = 6; /* the SPS list: a 16-bit length before each */
    for (i = 0; i < (size_t)(a[5] & 0x1f); i++) {
        if (pos + 2 > n)
            return -1;
        len = ((size_t)a[pos] << 8) | a[pos + 1];
        if (pos + 2 + len > n)
            return -1;
        pos += 2 + len;
    }
    if (pos + 3 <= n && a[pos] >= 1) {
        len = ((size_t)a[pos + 1] << 8) | a[pos + 2];
        if (pos + 3 + len <= n) {
            c->pps = a + pos + 3;
            c->pps_size = len;
        }
    }
    return syncplay_h264_sps_size(c->sps, c->sps_size, &c->width, &c->height, &c->chroma_format);
}

int syncplay_h264_frame_scan(const uint8_t *frame, size_t size, int length_size, int *idr)
{
    size_t pos = 0;
    int count = 0;

    *idr = 0;
    if (length_size < 1 || length_size > 4)
        return -1;
    while (pos < size) {
        size_t len = 0;
        int k;

        if (size - pos < (size_t)length_size)
            return -1;
        for (k = 0; k < length_size; k++)
            len = (len << 8) | frame[pos + (size_t)k];
        pos += (size_t)length_size;
        if (len == 0 || len > size - pos)
            return -1;
        if ((frame[pos] & 0x1f) == 5)
            *idr = 1;
        pos += len;
        count++;
    }
    return count;
}
