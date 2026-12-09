/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See mp4-writer.h. Box layouts from ISO/IEC 14496-12 (ftyp, mdat, moov,
 * mvhd, trak, tkhd, mdia, mdhd, hdlr, minf, vmhd, dinf, dref, stbl, stsd,
 * stts, stss, stsc, stsz, stco) and 14496-15 (avc1, avcC). SyncPlay code. */
#include "mp4-writer.h"

#include <string.h>

enum { TIMESCALE = 90000, DEFAULT_STEP = 3000, LAST_STEP_MAX = 90000, MOOV_CAPACITY = 131072 };

struct buf {
    uint8_t *d;
    size_t n, cap;
    int bad;
};

static void put(struct buf *b, const void *p, size_t size)
{
    if (b->bad || size > b->cap - b->n) {
        b->bad = 1;
        return;
    }
    memcpy(b->d + b->n, p, size);
    b->n += size;
}

static void u8(struct buf *b, unsigned v)
{
    uint8_t x = (uint8_t)v;

    put(b, &x, 1);
}

static void u16(struct buf *b, unsigned v)
{
    u8(b, v >> 8);
    u8(b, v);
}

static void u32(struct buf *b, uint32_t v)
{
    u16(b, v >> 16);
    u16(b, v & 0xffff);
}

static void zeros(struct buf *b, size_t n)
{
    while (n-- > 0)
        u8(b, 0);
}

static size_t box(struct buf *b, const char *type)
{
    size_t at = b->n;

    u32(b, 0);
    put(b, type, 4);
    return at;
}

static size_t full_box(struct buf *b, const char *type, unsigned version, uint32_t flags)
{
    size_t at = box(b, type);

    u32(b, ((uint32_t)version << 24) | flags);
    return at;
}

static void end(struct buf *b, size_t at)
{
    uint32_t size = (uint32_t)(b->n - at);

    if (b->bad)
        return;
    b->d[at] = (uint8_t)(size >> 24);
    b->d[at + 1] = (uint8_t)(size >> 16);
    b->d[at + 2] = (uint8_t)(size >> 8);
    b->d[at + 3] = (uint8_t)size;
}

static void matrix(struct buf *b)
{
    static const uint32_t unity[9] = { 0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000 };
    int i;

    for (i = 0; i < 9; i++)
        u32(b, unity[i]);
}

int syncplay_mp4_open(struct syncplay_mp4 *m, const char *path, const uint8_t *avcc,
                      size_t avcc_size, int width, int height, uint32_t *sizes,
                      uint64_t *times_ns, uint8_t *sync, unsigned max_samples)
{
    uint8_t head[32 + 8];
    struct buf b;
    size_t at;

    memset(m, 0, sizeof(*m));
    if (path == NULL || avcc == NULL || avcc_size < 7 || avcc_size > sizeof(m->avcc) ||
        (avcc[4] & 3) != 3 || width <= 0 || width > 0xffff || height <= 0 || height > 0xffff ||
        sizes == NULL || times_ns == NULL || sync == NULL || max_samples == 0)
        return -1;
    memcpy(m->avcc, avcc, avcc_size);
    m->avcc_size = avcc_size;
    m->width = width;
    m->height = height;
    m->sizes = sizes;
    m->times_ns = times_ns;
    m->sync = sync;
    m->max_samples = max_samples;
    b.d = head;
    b.n = 0;
    b.cap = sizeof(head);
    b.bad = 0;
    at = box(&b, "ftyp");
    put(&b, "isom", 4);
    u32(&b, 0x200);
    put(&b, "isomiso2avc1mp41", 16);
    end(&b, at);
    m->mdat_offset = (long)b.n;
    u32(&b, 8); /* patched at close */
    put(&b, "mdat", 4);
    m->file = fopen(path, "wb");
    if (m->file == NULL)
        return -1;
    if (b.bad || fwrite(head, 1, b.n, m->file) != b.n) {
        fclose(m->file);
        m->file = NULL;
        return -1;
    }
    return 0;
}

int syncplay_mp4_add(struct syncplay_mp4 *m, const uint8_t *frame, size_t size, uint64_t time_ns,
                     int keyframe)
{
    if (m->file == NULL || m->failed || m->count >= m->max_samples || size == 0 ||
        size > 0x7fffffffu || m->mdat_bytes + size > 0xfff00000u)
        return -1;
    if (fwrite(frame, 1, size, m->file) != size) {
        m->failed = 1;
        return -1;
    }
    m->sizes[m->count] = (uint32_t)size;
    m->times_ns[m->count] = time_ns;
    m->sync[m->count] = keyframe ? 1 : 0;
    m->count++;
    m->mdat_bytes += size;
    return 0;
}

/* Revision 29: CarPlay sends a picture only when the screen changes, so a
 * still screen is a long gap. r28 counted gaps over 1 s as 1/30 s, which
 * squeezed 20 s of screen into 3.2 s; gaps are now kept (up to a minute),
 * and the last picture shows for the step before it, at most 1 s. */
static uint32_t step(const struct syncplay_mp4 *m, unsigned i)
{
    uint64_t delta;

    if (i + 1 >= m->count) {
        uint32_t last = i > 0 ? step(m, i - 1) : DEFAULT_STEP;

        return last > LAST_STEP_MAX ? LAST_STEP_MAX : last;
    }
    if (m->times_ns[i + 1] <= m->times_ns[i])
        return DEFAULT_STEP;
    delta = m->times_ns[i + 1] - m->times_ns[i];
    if (delta > 60000000000ull)
        delta = 60000000000ull;
    delta = delta * 9 / 100000; /* ns to 90 kHz */
    return delta == 0 ? DEFAULT_STEP : (uint32_t)delta;
}

static uint64_t total_steps(const struct syncplay_mp4 *m)
{
    uint64_t total = 0;
    unsigned i;

    for (i = 0; i < m->count; i++)
        total += step(m, i);
    return total;
}

unsigned long syncplay_mp4_duration_ms(const struct syncplay_mp4 *m)
{
    return (unsigned long)(total_steps(m) / (TIMESCALE / 1000));
}

int syncplay_mp4_close(struct syncplay_mp4 *m)
{
    static uint8_t moov[MOOV_CAPACITY];
    struct buf b;
    size_t moov_at, trak, mdia, minf, dinf, dref, stbl, stsd, avc1, at, runs_at;
    uint64_t total = total_steps(m);
    uint32_t duration_ms = (uint32_t)(total / (TIMESCALE / 1000)), runs = 0;
    unsigned i, syncs = 0;
    int ok;

    if (m->file == NULL)
        return -1;
    ok = !m->failed && m->count > 0;
    b.d = moov;
    b.n = 0;
    b.cap = sizeof(moov);
    b.bad = 0;
    moov_at = box(&b, "moov");
    at = full_box(&b, "mvhd", 0, 0);
    u32(&b, 0);
    u32(&b, 0);
    u32(&b, 1000);
    u32(&b, duration_ms);
    u32(&b, 0x00010000);
    u16(&b, 0x0100);
    zeros(&b, 10);
    matrix(&b);
    zeros(&b, 24);
    u32(&b, 2);
    end(&b, at);
    trak = box(&b, "trak");
    at = full_box(&b, "tkhd", 0, 3);
    u32(&b, 0);
    u32(&b, 0);
    u32(&b, 1);
    u32(&b, 0);
    u32(&b, duration_ms);
    zeros(&b, 8);
    u16(&b, 0);
    u16(&b, 0);
    u16(&b, 0);
    u16(&b, 0);
    matrix(&b);
    u32(&b, (uint32_t)m->width << 16);
    u32(&b, (uint32_t)m->height << 16);
    end(&b, at);
    mdia = box(&b, "mdia");
    at = full_box(&b, "mdhd", 0, 0);
    u32(&b, 0);
    u32(&b, 0);
    u32(&b, TIMESCALE);
    u32(&b, (uint32_t)total);
    u16(&b, 0x55c4); /* "und" */
    u16(&b, 0);
    end(&b, at);
    at = full_box(&b, "hdlr", 0, 0);
    u32(&b, 0);
    put(&b, "vide", 4);
    zeros(&b, 12);
    put(&b, "VideoHandler", 13);
    end(&b, at);
    minf = box(&b, "minf");
    at = full_box(&b, "vmhd", 0, 1);
    zeros(&b, 8);
    end(&b, at);
    dinf = box(&b, "dinf");
    dref = full_box(&b, "dref", 0, 0);
    u32(&b, 1);
    at = full_box(&b, "url ", 0, 1);
    end(&b, at);
    end(&b, dref);
    end(&b, dinf);
    stbl = box(&b, "stbl");
    stsd = full_box(&b, "stsd", 0, 0);
    u32(&b, 1);
    avc1 = box(&b, "avc1");
    zeros(&b, 6);
    u16(&b, 1);
    zeros(&b, 16);
    u16(&b, (unsigned)m->width);
    u16(&b, (unsigned)m->height);
    u32(&b, 0x00480000);
    u32(&b, 0x00480000);
    u32(&b, 0);
    u16(&b, 1);
    zeros(&b, 32);
    u16(&b, 0x0018);
    u16(&b, 0xffff);
    at = box(&b, "avcC");
    put(&b, m->avcc, m->avcc_size);
    end(&b, at);
    end(&b, avc1);
    end(&b, stsd);
    /* stts: runs of equal steps. */
    at = full_box(&b, "stts", 0, 0);
    runs_at = b.n;
    u32(&b, 0);
    for (i = 0; i < m->count;) {
        uint32_t s = step(m, i), n = 0;

        while (i < m->count && step(m, i) == s) {
            n++;
            i++;
        }
        u32(&b, n);
        u32(&b, s);
        runs++;
    }
    if (!b.bad) {
        b.d[runs_at] = (uint8_t)(runs >> 24);
        b.d[runs_at + 1] = (uint8_t)(runs >> 16);
        b.d[runs_at + 2] = (uint8_t)(runs >> 8);
        b.d[runs_at + 3] = (uint8_t)runs;
    }
    end(&b, at);
    for (i = 0; i < m->count; i++)
        syncs += m->sync[i];
    if (syncs < m->count) {
        at = full_box(&b, "stss", 0, 0);
        u32(&b, syncs);
        for (i = 0; i < m->count; i++)
            if (m->sync[i])
                u32(&b, i + 1);
        end(&b, at);
    }
    at = full_box(&b, "stsc", 0, 0);
    u32(&b, 1);
    u32(&b, 1);
    u32(&b, m->count);
    u32(&b, 1);
    end(&b, at);
    at = full_box(&b, "stsz", 0, 0);
    u32(&b, 0);
    u32(&b, m->count);
    for (i = 0; i < m->count; i++)
        u32(&b, m->sizes[i]);
    end(&b, at);
    at = full_box(&b, "stco", 0, 0);
    u32(&b, 1);
    u32(&b, (uint32_t)m->mdat_offset + 8);
    end(&b, at);
    end(&b, stbl);
    end(&b, minf);
    end(&b, mdia);
    end(&b, trak);
    end(&b, moov_at);
    ok = ok && !b.bad;
    if (ok) {
        uint8_t size[4];
        uint64_t mdat = 8 + m->mdat_bytes;

        size[0] = (uint8_t)(mdat >> 24);
        size[1] = (uint8_t)(mdat >> 16);
        size[2] = (uint8_t)(mdat >> 8);
        size[3] = (uint8_t)mdat;
        ok = fseek(m->file, m->mdat_offset, SEEK_SET) == 0 &&
             fwrite(size, 1, 4, m->file) == 4 && fseek(m->file, 0, SEEK_END) == 0 &&
             fwrite(moov, 1, b.n, m->file) == b.n;
    }
    if (fclose(m->file) != 0)
        ok = 0;
    m->file = NULL;
    return ok ? 0 : -1;
}
