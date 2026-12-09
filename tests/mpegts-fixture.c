/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Revision 29: checks core/mpegts.c. The CRC check value, the PSI section
 * CRCs, PES packets of every size cut into packets (continuity, adaptation
 * fields, the PCR and PTS read back, the payload put back together), the
 * Annex-B conversion, and a transport stream of the committed clip with
 * PCR and null packets between the pictures, written to argv[2] for
 * tests/airplay-fixtures.sh to decode with FFmpeg.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "airplay-screen.h"
#include "h264-sample.h"
#include "mpegts.h"

static int failures;
#define CHECK(x)                                                                 \
    do {                                                                         \
        if (!(x)) {                                                              \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static unsigned pid_of(const uint8_t *p)
{
    return ((unsigned)(p[1] & 0x1f) << 8) | p[2];
}

static uint64_t read_pts(const uint8_t *p)
{
    return ((uint64_t)(p[0] & 0x0e) << 29) | ((uint64_t)p[1] << 22) |
           ((uint64_t)(p[2] & 0xfe) << 14) | ((uint64_t)p[3] << 7) | (uint64_t)(p[4] >> 1);
}

static uint64_t read_pcr(const uint8_t *p)
{
    return ((uint64_t)p[0] << 25) | ((uint64_t)p[1] << 17) | ((uint64_t)p[2] << 9) |
           ((uint64_t)p[3] << 1) | (uint64_t)(p[4] >> 7);
}

static void test_crc_and_tables(void)
{
    struct syncplay_ts ts;
    uint8_t tables[2 * SYNCPLAY_TS_PACKET], null_packet[SYNCPLAY_TS_PACKET];
    int i;

    CHECK(syncplay_ts_crc32((const uint8_t *)"123456789", 9) == 0x0376e6e7u);
    syncplay_ts_init(&ts);
    syncplay_ts_tables(&ts, tables);
    for (i = 0; i < 2; i++) {
        const uint8_t *p = tables + i * SYNCPLAY_TS_PACKET;
        size_t length = ((size_t)(p[6] & 0x0f) << 8) | p[7];

        CHECK(p[0] == 0x47 && (p[1] & 0x40) && p[4] == 0);
        CHECK(pid_of(p) == (i == 0 ? 0u : (unsigned)SYNCPLAY_TS_PMT_PID));
        /* The CRC over a section and its CRC is zero. */
        CHECK(syncplay_ts_crc32(p + 5, 3 + length) == 0);
        CHECK(p[5] == (i == 0 ? 0x00 : 0x02));
    }
    syncplay_ts_tables(&ts, tables);
    CHECK((tables[3] & 0x0f) == 1 && (tables[SYNCPLAY_TS_PACKET + 3] & 0x0f) == 1);
    /* PMT: stream type 0x1B on the video PID, which also carries the PCR. */
    CHECK(tables[SYNCPLAY_TS_PACKET + 17] == 0x1b);
    CHECK((((unsigned)(tables[SYNCPLAY_TS_PACKET + 13] & 0x1f) << 8) |
           tables[SYNCPLAY_TS_PACKET + 14]) == SYNCPLAY_TS_VIDEO_PID);
    syncplay_ts_null(null_packet);
    CHECK(null_packet[0] == 0x47 && pid_of(null_packet) == 0x1fff);
}

/* Cut PES packets of many sizes and read them back. */
static void test_pes(void)
{
    static uint8_t es[2000], out[4096], back[2100];
    struct syncplay_ts ts;
    size_t size, written;
    int pcr;

    for (size = 0; size < sizeof(es); size++)
        es[size] = (uint8_t)(size * 7 + 3);
    syncplay_ts_init(&ts);
    for (pcr = 0; pcr < 2; pcr++) {
        for (size = 1; size <= sizeof(es); size += (size < 400 ? 1 : 97)) {
            uint64_t pts = 0x1abcdef12ull + size;
            unsigned expect_cc = ts.cc_video;
            size_t at, have = 0;

            CHECK(syncplay_ts_pes(&ts, es, size, pts, pcr, pts - 9000, pcr, out, sizeof(out),
                                  &written) == 0);
            CHECK(written % SYNCPLAY_TS_PACKET == 0 && written <= syncplay_ts_pes_bound(size));
            for (at = 0; at < written; at += SYNCPLAY_TS_PACKET) {
                const uint8_t *p = out + at;
                size_t start = 4;

                CHECK(p[0] == 0x47 && pid_of(p) == SYNCPLAY_TS_VIDEO_PID);
                CHECK(((p[1] & 0x40) != 0) == (at == 0));
                CHECK((p[3] & 0x0f) == expect_cc);
                expect_cc = (expect_cc + 1) & 0x0f;
                if ((p[3] & 0x30) == 0x30) {
                    size_t af = p[4];

                    CHECK(af <= 182);
                    if (at == 0 && pcr) {
                        CHECK(af >= 7 && (p[5] & 0x50) == 0x50);
                        CHECK(read_pcr(p + 6) == ((pts - 9000) & 0x1ffffffffull));
                    } else if (af > 0) {
                        CHECK((p[5] & 0x50) == 0);
                    }
                    start = 5 + af;
                } else {
                    CHECK((p[3] & 0x30) == 0x10);
                }
                CHECK(have + (SYNCPLAY_TS_PACKET - start) <= sizeof(back));
                memcpy(back + have, p + start, SYNCPLAY_TS_PACKET - start);
                have += SYNCPLAY_TS_PACKET - start;
            }
            CHECK(have == 14 + size);
            CHECK(back[0] == 0 && back[1] == 0 && back[2] == 1 && back[3] == 0xe0);
            CHECK(back[7] == 0x80 && back[8] == 5);
            CHECK(read_pts(back + 9) == (pts & 0x1ffffffffull));
            CHECK(memcmp(back + 14, es, size) == 0);
        }
    }
    CHECK(syncplay_ts_pes(&ts, es, 1000, 0, 0, 0, 0, out, 188, &written) == -1);
    /* A PCR packet does not advance the counter. */
    {
        unsigned cc = ts.cc_video;
        uint8_t p[SYNCPLAY_TS_PACKET];

        syncplay_ts_pcr(&ts, 123456789u, p);
        CHECK(ts.cc_video == cc && (p[3] & 0x30) == 0x20 && p[4] == 183 && p[5] == 0x10);
        CHECK((p[3] & 0x0f) == ((cc + 15) & 0x0f));
        CHECK(read_pcr(p + 6) == 123456789u);
    }
}

static void test_annexb(void)
{
    static const uint8_t sps[] = { 0x67, 1, 2 }, pps[] = { 0x68, 3 };
    static const uint8_t frame[] = { 0, 0, 0, 2, 0x65, 9, 0, 0, 0, 1, 0x06 };
    static const uint8_t expect[] = { 0, 0, 0, 1, 0x09, 0xf0, 0, 0, 0, 1, 0x67, 1, 2,
                                      0, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 9,
                                      0, 0, 0, 1, 0x06 };
    uint8_t out[64];
    size_t written;

    CHECK(syncplay_annexb_unit(sps, 3, pps, 2, 4, frame, sizeof(frame), 1, out, sizeof(out),
                               &written) == 0);
    CHECK(written == sizeof(expect) && memcmp(out, expect, written) == 0);
    CHECK(written <= syncplay_annexb_bound(sizeof(frame), 3, 2));
    /* Not an IDR: no parameter sets. */
    CHECK(syncplay_annexb_unit(sps, 3, pps, 2, 4, frame, sizeof(frame), 0, out, sizeof(out),
                               &written) == 0 && written == sizeof(expect) - 13);
    /* A length past the end, a zero length, a short buffer. */
    CHECK(syncplay_annexb_unit(sps, 3, pps, 2, 4, frame, sizeof(frame) - 1, 0, out, sizeof(out),
                               &written) == -1);
    CHECK(syncplay_annexb_unit(sps, 3, pps, 2, 4, (const uint8_t *)"\0\0\0\0", 4, 0, out,
                               sizeof(out), &written) == -1);
    CHECK(syncplay_annexb_unit(sps, 3, pps, 2, 4, frame, sizeof(frame), 1, out, 20,
                               &written) == -1);
    CHECK(syncplay_annexb_unit(sps, 3, pps, 2, 5, frame, sizeof(frame), 1, out, sizeof(out),
                               &written) == -1);
}

/* Read a stream back: sync bytes, and on each PID a continuity counter
 * that advances with every payload and repeats on adaptation-only packets
 * (FFmpeg marks pictures corrupt otherwise). */
static void check_continuity(const char *path)
{
    static uint8_t data[1 << 20];
    int last[8192];
    size_t size, at;
    FILE *f = fopen(path, "rb");

    CHECK(f != NULL);
    if (f == NULL)
        return;
    size = fread(data, 1, sizeof(data), f);
    fclose(f);
    CHECK(size > 0 && size % SYNCPLAY_TS_PACKET == 0);
    for (at = 0; at < 8192; at++)
        last[at] = -1;
    for (at = 0; at + SYNCPLAY_TS_PACKET <= size; at += SYNCPLAY_TS_PACKET) {
        const uint8_t *p = data + at;
        unsigned pid = pid_of(p), cc = p[3] & 0x0fu;
        int payload = (p[3] & 0x10) != 0;

        CHECK(p[0] == 0x47);
        if (pid == 0x1fff)
            continue;
        if (last[pid] >= 0)
            CHECK(cc == (payload ? ((unsigned)last[pid] + 1) & 0x0fu : (unsigned)last[pid]));
        last[pid] = (int)cc;
    }
}

/* The clip as a stream: tables, then per picture a PCR packet, a null
 * packet and the PES; PTS 1/30 s apart from 1 s. */
static void write_clip(const char *clip, const char *path)
{
    static struct h264_sample s;
    static uint8_t es[H264_SAMPLE_CAPACITY * 4 + 1024], out[H264_SAMPLE_CAPACITY * 5];
    struct syncplay_h264_config config;
    struct syncplay_ts ts;
    uint8_t packet[2 * SYNCPLAY_TS_PACKET];
    FILE *f;
    unsigned i;

    CHECK(h264_sample_load(clip, &s) == 0 && s.units == 12);
    CHECK(syncplay_h264_config_parse(s.avcc, s.avcc_size, &config) == 0);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL || failures != 0)
        return;
    syncplay_ts_init(&ts);
    syncplay_ts_tables(&ts, packet);
    CHECK(fwrite(packet, 1, sizeof(packet), f) == sizeof(packet));
    for (i = 0; i < s.units; i++) {
        uint64_t pts = 90000u + i * 3000u;
        size_t es_size, written;

        CHECK(syncplay_annexb_unit(config.sps, config.sps_size, config.pps, config.pps_size,
                                   config.length_size, s.data + s.unit_offset[i], s.unit_size[i],
                                   s.unit_idr[i], es, sizeof(es), &es_size) == 0);
        syncplay_ts_pcr(&ts, pts - 9000, packet);
        syncplay_ts_null(packet + SYNCPLAY_TS_PACKET);
        CHECK(fwrite(packet, 1, sizeof(packet), f) == sizeof(packet));
        CHECK(syncplay_ts_pes(&ts, es, es_size, pts, 0, 0, s.unit_idr[i], out, sizeof(out),
                              &written) == 0);
        CHECK(fwrite(out, 1, written, f) == written);
    }
    CHECK(fclose(f) == 0);
    check_continuity(path);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s CLIP.h264 OUT.ts\n", argv[0]);
        return 2;
    }
    test_crc_and_tables();
    test_pes();
    test_annexb();
    write_clip(argv[1], argv[2]);
    if (failures != 0) {
        fprintf(stderr, "mpegts fixture: %d failures\n", failures);
        return 1;
    }
    printf("mpegts fixture passed\n");
    return 0;
}
