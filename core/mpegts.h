/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Revision 29: a minimal MPEG-2 transport stream writer (ISO/IEC 13818-1)
 * for one H.264 video stream, so a player on the APIM can read the CarPlay
 * screen while it arrives. The iPhone's pictures are length-prefixed NAL
 * units (avcC); they become Annex-B access units (an access unit
 * delimiter, the SPS and PPS before each IDR, start codes) in PES packets
 * with a PTS, cut into 188-byte packets. Tables: one PAT, one PMT (stream
 * type 0x1B), the PCR on the video PID.
 */
#ifndef SYNCPLAY_MPEGTS_H
#define SYNCPLAY_MPEGTS_H

#include <stddef.h>
#include <stdint.h>

enum {
    SYNCPLAY_TS_PACKET = 188,
    SYNCPLAY_TS_PMT_PID = 0x1000,
    SYNCPLAY_TS_VIDEO_PID = 0x0100
};

struct syncplay_ts {
    unsigned cc_pat, cc_pmt, cc_video; /* continuity counters */
};

void syncplay_ts_init(struct syncplay_ts *ts);

/* CRC-32/MPEG-2 (polynomial 0x04C11DB7, no reflection, initial ~0). */
uint32_t syncplay_ts_crc32(const uint8_t *data, size_t size);

/* PAT then PMT: two packets. */
void syncplay_ts_tables(struct syncplay_ts *ts, uint8_t out[2 * SYNCPLAY_TS_PACKET]);

/* An adaptation-only packet on the video PID carrying the PCR (90 kHz base,
 * extension 0). */
void syncplay_ts_pcr(struct syncplay_ts *ts, uint64_t pcr_90k, uint8_t out[SYNCPLAY_TS_PACKET]);

/* A null packet (PID 0x1FFF), which demultiplexers drop. */
void syncplay_ts_null(uint8_t out[SYNCPLAY_TS_PACKET]);

/* Annex-B access unit from one length-prefixed picture: AUD, then (for an
 * IDR) the SPS and PPS, then each NAL unit after a 4-byte start code.
 * Returns 0, or -1 (bad NAL lengths, or the output is too small). */
int syncplay_annexb_unit(const uint8_t *sps, size_t sps_size, const uint8_t *pps,
                         size_t pps_size, int length_size, const uint8_t *frame, size_t size,
                         int idr, uint8_t *out, size_t capacity, size_t *written);

/* The largest Annex-B unit syncplay_annexb_unit can make from a picture. */
size_t syncplay_annexb_bound(size_t frame_size, size_t sps_size, size_t pps_size);

/* One PES packet (stream 0xE0, PTS only) holding es, as TS packets. With
 * pcr set, the first packet carries the PCR; with random_access set, the
 * random access indicator. Returns 0, or -1 when capacity is too small. */
int syncplay_ts_pes(struct syncplay_ts *ts, const uint8_t *es, size_t es_size, uint64_t pts_90k,
                    int pcr, uint64_t pcr_90k, int random_access, uint8_t *out,
                    size_t capacity, size_t *written);

/* The bytes syncplay_ts_pes needs for es_size bytes of elementary stream. */
size_t syncplay_ts_pes_bound(size_t es_size);

#endif
