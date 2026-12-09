/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Test-only: load an Annex-B H.264 clip (tests/fixtures/screen-sample.h264,
 * made with FFmpeg's libx264) as the iPhone sends a screen: one avcC
 * record from its first SPS and PPS, and access units of 4-byte
 * length-prefixed NAL units (SPS, PPS and access unit delimiters left
 * out; SEI kept with the next slice). One slice per picture assumed. */
#ifndef SYNCPLAY_TEST_H264_SAMPLE_H
#define SYNCPLAY_TEST_H264_SAMPLE_H

#include <stddef.h>
#include <stdint.h>

enum { H264_SAMPLE_MAX_UNITS = 64, H264_SAMPLE_CAPACITY = 65536 };

struct h264_sample {
    uint8_t avcc[256];
    size_t avcc_size;
    uint8_t data[H264_SAMPLE_CAPACITY]; /* the access units, back to back */
    size_t unit_offset[H264_SAMPLE_MAX_UNITS], unit_size[H264_SAMPLE_MAX_UNITS];
    int unit_idr[H264_SAMPLE_MAX_UNITS];
    unsigned units;
};

/* Returns 0, or -1. */
int h264_sample_load(const char *path, struct h264_sample *s);

#endif
