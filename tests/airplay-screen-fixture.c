/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host checks for core/airplay-screen.c and core/mp4-writer.c (OpenSSL 3):
 * the screen key against the test controller's OpenSSL HKDF, SPS sizes for
 * libx264 streams (baseline 800x480, main 720p, high 1080p with cropping,
 * high 4:4:4, interlaced 576, and the 170x90 clip), the stream reader on the
 * clip sealed by the controller and fed in odd pieces, rejections (a
 * flipped byte, a body too large), and an MP4 of the clip. Usage:
 * fixture CLIP.h264 OUT.mp4; tests/airplay-fixtures.sh then decodes OUT.mp4
 * with FFmpeg and compares it with the clip frame by frame. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/rand.h>

#include "airplay-controller.h"
#include "airplay-screen.h"
#include "h264-sample.h"
#include "mp4-writer.h"

static int failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static size_t unhex(uint8_t *out, const char *text)
{
    size_t n = 0;

    for (; text[0] != '\0' && text[1] != '\0'; text += 2) {
        unsigned v;

        sscanf(text, "%2x", &v);
        out[n++] = (uint8_t)v;
    }
    return n;
}

static void test_sps(void)
{
    static const struct {
        const char *hex;
        int width, height, chroma;
    } cases[] = {
        { "6742c01fda0320f6c044000003000400000300f03c60ca80", 800, 480, 1 },
        { "674d401fda014016ec0440000003004000000f03c60ca8", 1280, 720, 1 },
        { "67640028acb403c0113f2e0220000003002000000781e30654", 1920, 1080, 1 },
        { "67f4001e919680a02ff89c0440000003004000000f03c58ba8", 640, 360, 3 },
        { "6764001eace80b424d808800000300080000030190f8a155", 720, 576, 1 },
        { "6764000bacb4166f24980880000003008000001e078a1550", 170, 90, 1 },
    };
    uint8_t sps[64];
    size_t i, n;
    int w, h, chroma;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        n = unhex(sps, cases[i].hex);
        w = h = chroma = -1;
        CHECK(syncplay_h264_sps_size(sps, n, &w, &h, &chroma) == 0);
        if (w != cases[i].width || h != cases[i].height || chroma != cases[i].chroma) {
            fprintf(stderr, "FAIL sps %lu: %dx%d chroma %d\n", (unsigned long)i, w, h, chroma);
            failures++;
        }
        /* Truncated: never past the end. */
        CHECK(syncplay_h264_sps_size(sps, 5, &w, &h, &chroma) == -1);
    }
    sps[0] = 0x68;
    CHECK(syncplay_h264_sps_size(sps, n, &w, &h, &chroma) == -1);
}

struct collected {
    struct syncplay_mp4 *mp4;
    struct h264_sample *sample;
    unsigned frames, configs, idr, mismatches;
    uint64_t last_ns;
};

static void on_message(void *context, const struct syncplay_screen_message *m)
{
    struct collected *c = context;

    if (m->opcode == SYNCPLAY_SCREEN_OP_CONFIG) {
        struct syncplay_h264_config config;

        c->configs++;
        if (syncplay_h264_config_parse(m->payload, m->payload_size, &config) != 0 ||
            config.width != 170 || config.height != 90 || config.length_size != 4 ||
            config.profile != 100)
            c->mismatches++;
    } else if (m->opcode == SYNCPLAY_SCREEN_OP_FRAME) {
        int idr = 0;
        unsigned i = c->frames;

        if (i >= c->sample->units || m->payload_size != c->sample->unit_size[i] ||
            memcmp(m->payload, c->sample->data + c->sample->unit_offset[i], m->payload_size) != 0 ||
            syncplay_h264_frame_scan(m->payload, m->payload_size, 4, &idr) < 1 ||
            idr != c->sample->unit_idr[i] || m->sender_ns <= c->last_ns)
            c->mismatches++;
        c->idr += (unsigned)idr;
        c->last_ns = m->sender_ns;
        if (c->mp4 != NULL)
            syncplay_mp4_add(c->mp4, m->payload, m->payload_size, m->sender_ns, idr);
        c->frames++;
    }
}

static void test_stream(const char *clip, const char *mp4_path)
{
    static struct h264_sample sample;
    static uint8_t stream[131072], body[65536], config[300];
    static uint32_t sizes[64];
    static uint64_t times[64];
    static uint8_t sync[64];
    struct airplay_controller controller;
    struct syncplay_screen_reader reader;
    struct syncplay_mp4 mp4;
    struct collected c;
    uint8_t key[32], ours[32];
    size_t size = 0, pos, n;
    unsigned i;

    CHECK(h264_sample_load(clip, &sample) == 0);
    CHECK(sample.units == 12);
    memset(&controller, 0, sizeof(controller));
    RAND_bytes(controller.shared, 32);
    controller_screen_key(&controller, 18446744073709551615ull, key);
    CHECK(syncplay_screen_key(controller.shared, 18446744073709551615ull, ours) == 0);
    CHECK(memcmp(key, ours, 32) == 0);
    controller_screen_key(&controller, 8861512672873105722ull, key);
    CHECK(syncplay_screen_key(controller.shared, 8861512672873105722ull, ours) == 0);
    CHECK(memcmp(key, ours, 32) == 0);

    /* As DiPlay's detectConfig: the avcC record after an "avcC" code. */
    memcpy(config, "\0\0\0\0junkavcC", 12);
    memcpy(config + 12, sample.avcc, sample.avcc_size);
    n = controller_screen_message(key, 0, 1, 0, config, 12 + sample.avcc_size, stream + size,
                                  sizeof(stream) - size);
    CHECK(n > 0);
    size += n;
    for (i = 0; i < sample.units; i++) {
        uint64_t ntp = ((uint64_t)1000 << 32) + (uint64_t)i * (((uint64_t)1 << 32) / 30);

        n = controller_screen_message(key, i, 0, ntp, sample.data + sample.unit_offset[i],
                                      sample.unit_size[i], stream + size, sizeof(stream) - size);
        CHECK(n > 0);
        size += n;
        if (i == 5) { /* an unknown opcode in between */
            n = controller_screen_message(key, 0, 7, 0, (const uint8_t *)"x", 1, stream + size,
                                          sizeof(stream) - size);
            size += n;
        }
    }

    memset(&c, 0, sizeof(c));
    c.sample = &sample;
    c.mp4 = mp4_path != NULL ? &mp4 : NULL;
    if (mp4_path != NULL) {
        struct syncplay_h264_config parsed;

        CHECK(syncplay_h264_config_parse(sample.avcc, sample.avcc_size, &parsed) == 0);
        CHECK(syncplay_mp4_open(&mp4, mp4_path, parsed.avcc, parsed.avcc_size, parsed.width,
                                parsed.height, sizes, times, sync, 64) == 0);
    }
    syncplay_screen_reader_init(&reader, ours, body, sizeof(body));
    for (pos = 0; pos < size; pos += n) {
        n = (size_t)(rand() % 700) + 1;
        if (n > size - pos)
            n = size - pos;
        CHECK(syncplay_screen_feed(&reader, stream + pos, n, on_message, &c) == 0);
    }
    CHECK(c.configs == 1 && c.frames == 12 && c.idr == 2 && c.mismatches == 0);
    CHECK(reader.frames == 12 && reader.others == 1 && reader.counter == 12);
    if (mp4_path != NULL) {
        CHECK(mp4.count == 12);
        CHECK(syncplay_mp4_duration_ms(&mp4) >= 399 && syncplay_mp4_duration_ms(&mp4) <= 401);
        CHECK(syncplay_mp4_close(&mp4) == 0);
    }

    /* A flipped byte in a sealed frame stops the reader. */
    stream[size - 20] ^= 1;
    syncplay_screen_reader_init(&reader, ours, body, sizeof(body));
    memset(&c, 0, sizeof(c));
    c.sample = &sample;
    CHECK(syncplay_screen_feed(&reader, stream, size, on_message, &c) == -1);
    CHECK(reader.failed == 2 && c.frames == 11);
    CHECK(syncplay_screen_feed(&reader, stream, 10, on_message, &c) == -1);
    /* A body larger than the buffer. */
    syncplay_screen_reader_init(&reader, ours, body, 100);
    CHECK(syncplay_screen_feed(&reader, stream, size, on_message, &c) == -1 && reader.failed == 1);
    /* HEVC configuration is refused. */
    memcpy(config + 4, "hvcC", 4);
    CHECK(syncplay_h264_config_parse(config, 20, &(struct syncplay_h264_config){ 0 }) == -1);
    {
        int idr;

        CHECK(syncplay_h264_frame_scan((const uint8_t *)"\0\0\0\x09\x65", 5, 4, &idr) == -1);
        CHECK(syncplay_h264_frame_scan((const uint8_t *)"\0\0\0\x01\x65", 5, 4, &idr) == 1 && idr);
    }
}

static void test_mp4_rejections(void)
{
    static uint32_t sizes[2];
    static uint64_t times[2];
    static uint8_t sync[2];
    static const uint8_t avcc_bad[8] = { 1, 0x64, 0, 0x1e, 0xfd, 0xe1, 0, 0 };
    struct syncplay_mp4 m;

    CHECK(syncplay_mp4_open(&m, "/nonexistent/dir/x.mp4", avcc_bad, 8, 16, 16, sizes, times,
                            sync, 2) == -1);
    /* 2-byte NAL lengths are refused: the samples are written as sent. */
    CHECK(syncplay_mp4_open(&m, "x.mp4", avcc_bad, 8, 16, 16, sizes, times, sync, 2) == -1);
}

/* Revision 29: still screens are long gaps between pictures; they are kept
 * (r28 squeezed them to 1/30 s), capped at a minute, and the last picture
 * shows for at most 1 s. */
static void test_mp4_gaps(const char *clip)
{
    static struct h264_sample s;
    static uint32_t sizes[3];
    static uint64_t times[3];
    static uint8_t sync[3];
    static const uint64_t at[2][3] = { { 0, 33000000u, 5033000000ull },
                                       { 0, 120000000000ull, 0 } };
    static const unsigned long expected[2] = { 6033, 61000 };
    struct syncplay_h264_config parsed;
    struct syncplay_mp4 m;
    unsigned run, i;

    CHECK(h264_sample_load(clip, &s) == 0 && s.units >= 3);
    CHECK(syncplay_h264_config_parse(s.avcc, s.avcc_size, &parsed) == 0);
    for (run = 0; run < 2; run++) {
        unsigned count = run == 0 ? 3 : 2;

        CHECK(syncplay_mp4_open(&m, "gaps.mp4", parsed.avcc, parsed.avcc_size, parsed.width,
                                parsed.height, sizes, times, sync, 3) == 0);
        for (i = 0; i < count; i++)
            CHECK(syncplay_mp4_add(&m, s.data + s.unit_offset[i], s.unit_size[i], at[run][i],
                                   s.unit_idr[i]) == 0);
        CHECK(syncplay_mp4_duration_ms(&m) == expected[run]);
        CHECK(syncplay_mp4_close(&m) == 0);
    }
    (void)remove("gaps.mp4");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s CLIP.h264 [OUT.mp4]\n", argv[0]);
        return 2;
    }
    test_sps();
    test_stream(argv[1], argc > 2 ? argv[2] : NULL);
    test_mp4_rejections();
    test_mp4_gaps(argv[1]);
    if (failures != 0) {
        fprintf(stderr, "airplay screen fixture: %d failures\n", failures);
        return 1;
    }
    printf("airplay screen fixture passed\n");
    return 0;
}
