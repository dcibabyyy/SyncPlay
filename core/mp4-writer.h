/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A minimal MP4 (ISO/IEC 14496-12 and -15) writer for one H.264 video
 * track, so the head unit can replay a recorded CarPlay screen with Qt
 * Multimedia (revision 28). Samples are written as they come into one
 * mdat; the sample tables go into a moov at the end. SyncPlay code. */
#ifndef SYNCPLAY_MP4_WRITER_H
#define SYNCPLAY_MP4_WRITER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct syncplay_mp4 {
    FILE *file;
    long mdat_offset; /* of the mdat box header */
    uint64_t mdat_bytes;
    uint8_t avcc[512];
    size_t avcc_size;
    int width, height;
    /* Caller storage, max_samples entries each. */
    uint32_t *sizes;
    uint64_t *times_ns;
    uint8_t *sync;
    unsigned count, max_samples;
    int failed;
};

/* Start a file. avcc is the AVCDecoderConfigurationRecord (4-byte NAL
 * lengths). Returns 0, or -1 (nothing is left open). */
int syncplay_mp4_open(struct syncplay_mp4 *m, const char *path, const uint8_t *avcc,
                      size_t avcc_size, int width, int height, uint32_t *sizes,
                      uint64_t *times_ns, uint8_t *sync, unsigned max_samples);
/* Add one access unit (length-prefixed NAL units) with its sender time.
 * Returns 0, or -1 when full or the write failed. */
int syncplay_mp4_add(struct syncplay_mp4 *m, const uint8_t *frame, size_t size, uint64_t time_ns,
                     int keyframe);
/* Write the sample tables and close. Durations come from the time
 * differences (90 kHz); a step that is zero or negative counts as 1/30 s,
 * one over a minute as a minute, and the last sample repeats the one
 * before, at most 1 s (revision 29). Returns 0,
 * or -1 (the file is closed either way). */
int syncplay_mp4_close(struct syncplay_mp4 *m);
/* The duration in milliseconds the close wrote or would write. */
unsigned long syncplay_mp4_duration_ms(const struct syncplay_mp4 *m);

#endif
