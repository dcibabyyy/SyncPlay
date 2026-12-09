/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See h264-sample.h. Test-only. */
#include "h264-sample.h"

#include <stdio.h>
#include <string.h>

static int append(struct h264_sample *s, size_t *used, const uint8_t *nal, size_t size)
{
    if (*used + 4 + size > sizeof(s->data))
        return -1;
    s->data[*used] = (uint8_t)(size >> 24);
    s->data[*used + 1] = (uint8_t)(size >> 16);
    s->data[*used + 2] = (uint8_t)(size >> 8);
    s->data[*used + 3] = (uint8_t)size;
    memcpy(s->data + *used + 4, nal, size);
    *used += 4 + size;
    return 0;
}

int h264_sample_load(const char *path, struct h264_sample *s)
{
    static uint8_t file[H264_SAMPLE_CAPACITY];
    const uint8_t *sps = NULL, *pps = NULL;
    size_t sps_size = 0, pps_size = 0, size, pos = 0, used = 0, pending = 0;
    FILE *f = fopen(path, "rb");

    memset(s, 0, sizeof(*s));
    if (f == NULL)
        return -1;
    size = fread(file, 1, sizeof(file), f);
    fclose(f);
    if (size == 0 || size == sizeof(file))
        return -1;
    while (pos + 3 <= size) {
        size_t start, end;

        if (!(file[pos] == 0 && file[pos + 1] == 0 && file[pos + 2] == 1)) {
            pos++;
            continue;
        }
        start = pos + 3;
        for (end = start; end + 3 <= size; end++)
            if (file[end] == 0 && file[end + 1] == 0 && file[end + 2] == 1)
                break;
        if (end + 3 > size)
            end = size;
        pos = end;
        while (end > start && file[end - 1] == 0)
            end--;
        if (end <= start)
            continue;
        switch (file[start] & 0x1f) {
        case 7:
            if (sps == NULL) {
                sps = file + start;
                sps_size = end - start;
            }
            break;
        case 8:
            if (pps == NULL) {
                pps = file + start;
                pps_size = end - start;
            }
            break;
        case 9:
            break;
        case 1:
        case 5:
            if (s->units >= H264_SAMPLE_MAX_UNITS)
                return -1;
            /* A new picture: this slice and any SEI before it. */
            s->unit_offset[s->units] = pending;
            if (append(s, &used, file + start, end - start) != 0)
                return -1;
            s->unit_size[s->units] = used - pending;
            s->unit_idr[s->units] = (file[start] & 0x1f) == 5;
            s->units++;
            pending = used;
            break;
        default:
            if (append(s, &used, file + start, end - start) != 0)
                return -1;
            break;
        }
    }
    if (sps == NULL || pps == NULL || s->units == 0 || 11 + sps_size + pps_size > sizeof(s->avcc))
        return -1;
    s->avcc[0] = 1;
    s->avcc[1] = sps[1];
    s->avcc[2] = sps[2];
    s->avcc[3] = sps[3];
    s->avcc[4] = 0xff; /* 4-byte lengths */
    s->avcc[5] = 0xe1; /* one SPS */
    s->avcc[6] = (uint8_t)(sps_size >> 8);
    s->avcc[7] = (uint8_t)sps_size;
    memcpy(s->avcc + 8, sps, sps_size);
    s->avcc[8 + sps_size] = 1;
    s->avcc[9 + sps_size] = (uint8_t)(pps_size >> 8);
    s->avcc[10 + sps_size] = (uint8_t)pps_size;
    memcpy(s->avcc + 11 + sps_size, pps, pps_size);
    s->avcc_size = 11 + sps_size + pps_size;
    return 0;
}
