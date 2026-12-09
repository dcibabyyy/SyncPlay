/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Revision 29: MPEG-2 transport stream writer for one H.264 stream
 * (ISO/IEC 13818-1 sections 2.4.3 and 2.4.4; ITU-T H.264 annex B and
 * 7.3.2.4 for the access unit delimiter). SyncPlay code.
 */
#include "mpegts.h"

#include <string.h>

enum { PES_HEADER = 14, AUD_SIZE = 6, START_CODE = 4 };

void syncplay_ts_init(struct syncplay_ts *ts)
{
    memset(ts, 0, sizeof(*ts));
}

uint32_t syncplay_ts_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xffffffffu;
    size_t i;
    int bit;

    for (i = 0; i < size; i++) {
        crc ^= (uint32_t)data[i] << 24;
        for (bit = 0; bit < 8; bit++)
            crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
    return crc;
}

static void header(uint8_t *p, int start, unsigned pid, unsigned control, unsigned cc)
{
    p[0] = 0x47;
    p[1] = (uint8_t)((start ? 0x40 : 0x00) | ((pid >> 8) & 0x1f));
    p[2] = (uint8_t)(pid & 0xff);
    p[3] = (uint8_t)((control << 4) | (cc & 0x0f));
}

/* A PSI section in one packet: pointer field, section, CRC, 0xFF fill. */
static void section(uint8_t *p, unsigned pid, unsigned *cc, const uint8_t *body, size_t size)
{
    uint32_t crc = syncplay_ts_crc32(body, size);

    header(p, 1, pid, 1, *cc);
    *cc = (*cc + 1) & 0x0f;
    p[4] = 0;
    memcpy(p + 5, body, size);
    p[5 + size] = (uint8_t)(crc >> 24);
    p[6 + size] = (uint8_t)(crc >> 16);
    p[7 + size] = (uint8_t)(crc >> 8);
    p[8 + size] = (uint8_t)crc;
    memset(p + 9 + size, 0xff, SYNCPLAY_TS_PACKET - 9 - size);
}

void syncplay_ts_tables(struct syncplay_ts *ts, uint8_t out[2 * SYNCPLAY_TS_PACKET])
{
    const uint8_t pat[] = {
        0x00, 0xb0, 0x0d, 0x00, 0x01, 0xc1, 0x00, 0x00,
        0x00, 0x01, (uint8_t)(0xe0 | (SYNCPLAY_TS_PMT_PID >> 8)), (uint8_t)(SYNCPLAY_TS_PMT_PID & 0xff)
    };
    const uint8_t pmt[] = {
        0x02, 0xb0, 0x12, 0x00, 0x01, 0xc1, 0x00, 0x00,
        (uint8_t)(0xe0 | (SYNCPLAY_TS_VIDEO_PID >> 8)), (uint8_t)(SYNCPLAY_TS_VIDEO_PID & 0xff),
        0xf0, 0x00,
        0x1b, (uint8_t)(0xe0 | (SYNCPLAY_TS_VIDEO_PID >> 8)), (uint8_t)(SYNCPLAY_TS_VIDEO_PID & 0xff),
        0xf0, 0x00
    };

    section(out, 0, &ts->cc_pat, pat, sizeof(pat));
    section(out + SYNCPLAY_TS_PACKET, SYNCPLAY_TS_PMT_PID, &ts->cc_pmt, pmt, sizeof(pmt));
}

static void put_pcr(uint8_t *p, uint64_t base)
{
    base &= 0x1ffffffffull;
    p[0] = (uint8_t)(base >> 25);
    p[1] = (uint8_t)(base >> 17);
    p[2] = (uint8_t)(base >> 9);
    p[3] = (uint8_t)(base >> 1);
    p[4] = (uint8_t)(((base & 1) << 7) | 0x7e); /* 6 reserved bits, extension bit 8 = 0 */
    p[5] = 0x00;
}

void syncplay_ts_pcr(struct syncplay_ts *ts, uint64_t pcr_90k, uint8_t out[SYNCPLAY_TS_PACKET])
{
    /* Adaptation only: the counter repeats the last payload packet's
     * (ISO/IEC 13818-1 2.4.3.3) and does not advance. */
    header(out, 0, SYNCPLAY_TS_VIDEO_PID, 2, (ts->cc_video + 15) & 0x0f);
    out[4] = 183;
    out[5] = 0x10;
    put_pcr(out + 6, pcr_90k);
    memset(out + 12, 0xff, SYNCPLAY_TS_PACKET - 12);
}

void syncplay_ts_null(uint8_t out[SYNCPLAY_TS_PACKET])
{
    header(out, 0, 0x1fff, 1, 0);
    memset(out + 4, 0xff, SYNCPLAY_TS_PACKET - 4);
}

size_t syncplay_annexb_bound(size_t frame_size, size_t sps_size, size_t pps_size)
{
    /* Each NAL unit's length field (at least one byte) becomes a 4-byte
     * start code: at most 3 more bytes per byte of picture. */
    return AUD_SIZE + 2 * START_CODE + sps_size + pps_size + 4 * frame_size;
}

int syncplay_annexb_unit(const uint8_t *sps, size_t sps_size, const uint8_t *pps,
                         size_t pps_size, int length_size, const uint8_t *frame, size_t size,
                         int idr, uint8_t *out, size_t capacity, size_t *written)
{
    static const uint8_t aud[AUD_SIZE] = { 0, 0, 0, 1, 0x09, 0xf0 };
    static const uint8_t start[START_CODE] = { 0, 0, 0, 1 };
    size_t at = 0, pos = 0;
    int i;

    *written = 0;
    if (length_size < 1 || length_size > 4 || capacity < AUD_SIZE)
        return -1;
    memcpy(out, aud, AUD_SIZE);
    at = AUD_SIZE;
    if (idr && sps != NULL && pps != NULL && sps_size > 0 && pps_size > 0) {
        if (capacity - at < 2 * START_CODE + sps_size + pps_size)
            return -1;
        memcpy(out + at, start, START_CODE);
        memcpy(out + at + START_CODE, sps, sps_size);
        at += START_CODE + sps_size;
        memcpy(out + at, start, START_CODE);
        memcpy(out + at + START_CODE, pps, pps_size);
        at += START_CODE + pps_size;
    }
    while (pos < size) {
        size_t nal = 0;

        if (size - pos < (size_t)length_size)
            return -1;
        for (i = 0; i < length_size; i++)
            nal = (nal << 8) | frame[pos + (size_t)i];
        pos += (size_t)length_size;
        if (nal == 0 || nal > size - pos || capacity - at < START_CODE + nal)
            return -1;
        memcpy(out + at, start, START_CODE);
        memcpy(out + at + START_CODE, frame + pos, nal);
        at += START_CODE + nal;
        pos += nal;
    }
    *written = at;
    return 0;
}

size_t syncplay_ts_pes_bound(size_t es_size)
{
    size_t pes = PES_HEADER + es_size;

    /* The first packet may lose 8 bytes to the PCR; every packet carries
     * at least 176 bytes of PES. */
    return (pes / 176 + 2) * SYNCPLAY_TS_PACKET;
}

static void put_pts(uint8_t *p, uint64_t pts)
{
    pts &= 0x1ffffffffull;
    p[0] = (uint8_t)(0x21 | ((pts >> 29) & 0x0e));
    p[1] = (uint8_t)(pts >> 22);
    p[2] = (uint8_t)(((pts >> 14) & 0xfe) | 1);
    p[3] = (uint8_t)(pts >> 7);
    p[4] = (uint8_t)(((pts << 1) & 0xfe) | 1);
}

int syncplay_ts_pes(struct syncplay_ts *ts, const uint8_t *es, size_t es_size, uint64_t pts_90k,
                    int pcr, uint64_t pcr_90k, int random_access, uint8_t *out,
                    size_t capacity, size_t *written)
{
    uint8_t pes[PES_HEADER];
    size_t total = PES_HEADER + es_size, sent = 0, at = 0;
    int first = 1;

    *written = 0;
    if (capacity < syncplay_ts_pes_bound(es_size))
        return -1;
    pes[0] = 0;
    pes[1] = 0;
    pes[2] = 1;
    pes[3] = 0xe0;
    pes[4] = 0; /* unbounded: allowed for video in a transport stream */
    pes[5] = 0;
    pes[6] = 0x80;
    pes[7] = 0x80; /* PTS only */
    pes[8] = 5;
    put_pts(pes + 9, pts_90k);
    while (sent < total) {
        uint8_t *p = out + at;
        size_t content = 0, base, take, af, i, fill;

        if (first && (pcr || random_access))
            content = 1 + (pcr ? 6 : 0);
        base = content > 0 ? 1 + content : 0;
        take = total - sent < SYNCPLAY_TS_PACKET - 4 - base ? total - sent
                                                            : SYNCPLAY_TS_PACKET - 4 - base;
        af = SYNCPLAY_TS_PACKET - 4 - take; /* adaptation bytes, length byte included */
        header(p, first, SYNCPLAY_TS_VIDEO_PID, af > 0 ? 3 : 1, ts->cc_video);
        ts->cc_video = (ts->cc_video + 1) & 0x0f;
        i = 4;
        if (af > 0) {
            p[i++] = (uint8_t)(af - 1);
            if (af > 1) {
                uint8_t flags = 0;

                if (content > 0 && random_access)
                    flags |= 0x40;
                if (content > 0 && pcr)
                    flags |= 0x10;
                p[i++] = flags;
                if (content > 0 && pcr) {
                    put_pcr(p + i, pcr_90k);
                    i += 6;
                }
                fill = 4 + af - i;
                memset(p + i, 0xff, fill);
                i += fill;
            }
        }
        for (; take > 0; take--, sent++)
            p[i++] = sent < PES_HEADER ? pes[sent] : es[sent - PES_HEADER];
        at += SYNCPLAY_TS_PACKET;
        first = 0;
    }
    *written = at;
    return 0;
}
