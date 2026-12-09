/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * A desktop stand-in for TI's libdce.so.1 (revision 35), built as a shared
 * library for tests/dce-test-fixture.sh. It checks what
 * diagnostics/dce-test.c hands to each call the way the real library and
 * codec would need it (control structures from dce_alloc, data buffers
 * from memplugin_alloc, the sizes in each structure, one access unit per
 * call starting with a delimiter) and "decodes" each unit into the output
 * buffers as a pattern derived from its bytes, inside a padded picture
 * like the IVA-HD H.264 decoder's (pitch 896, visible 800x480 at 32,24).
 * Like the codec it keeps the previous picture as a reference: each call
 * shows the new picture and frees the one before. FAKE_DCE_NO_TILER=1
 * makes TILER 1D allocations fail (the program must fall back to shared
 * memory). At Engine_close it reports to stderr how many allocations are
 * still live; the fixture expects none.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dce-api.h"

enum { MAGIC = 0x44434521, PITCH = 896, LUMA_ROWS = 576, CHROMA_ROWS = 288, X0 = 32, Y0 = 24 };

struct header {
    uint32_t magic;
    int size, region;
    int pad;
};

static int live, engines, codecs, calls, previous_id;

static void *alloc(int size, int region)
{
    struct header *h;

    if (size <= 0)
        return NULL;
    h = calloc(1, sizeof(*h) + (size_t)size);
    if (h == NULL)
        return NULL;
    h->magic = MAGIC;
    h->size = size;
    h->region = region;
    live++;
    return h + 1;
}

static struct header *head(void *p)
{
    struct header *h = p != NULL ? (struct header *)p - 1 : NULL;

    if (h == NULL || h->magic != MAGIC) {
        fprintf(stderr, "fake_dce: pointer not from dce_alloc/memplugin_alloc\n");
        abort();
    }
    return h;
}

static void release(void *p)
{
    struct header *h;

    if (p == NULL)
        return;
    h = head(p);
    h->magic = 0;
    live--;
    free(h);
}

/* Revision 39: libmemmgr's TILER 2D allocator (MemMgr_Alloc with an 8-bit
 * luma block and a 16-bit chroma block, MemMgr_Free, MemMgr_GetStride),
 * with a 1024-byte stride. FAKE_DCE_NO_TILER2D=1 makes MemMgr_Alloc fail;
 * FAKE_DCE_REFUSE_2D=1 makes the codec refuse 2D buffers (fatal error). */
enum { TILER_STRIDE = 1024, TILER_MAX = 32 };

struct fake_block {
    uint32_t format;
    union {
        struct {
            uint16_t width, height;
        } area;
        uint32_t len;
    } dim;
    uint32_t stride;
    void *ptr;
    uint32_t reserved;
};

static struct {
    unsigned char *base, *chroma;
    size_t luma_bytes, chroma_bytes;
} tiled[TILER_MAX];

static int env_set(const char *name)
{
    const char *v = getenv(name);

    return v != NULL && strcmp(v, "1") == 0;
}

void *MemMgr_Alloc(struct fake_block *b, int count)
{
    int i;

    if (env_set("FAKE_DCE_NO_TILER2D") || count != 2 || b[0].format != 1 || b[1].format != 2 ||
        b[0].dim.area.width == 0 || b[0].dim.area.width > TILER_STRIDE ||
        2u * b[1].dim.area.width > TILER_STRIDE || b[0].stride != 0 || b[1].stride != 0)
        return NULL;
    for (i = 0; i < TILER_MAX; i++) {
        if (tiled[i].base != NULL)
            continue;
        tiled[i].luma_bytes = (size_t)TILER_STRIDE * b[0].dim.area.height;
        tiled[i].chroma_bytes = (size_t)TILER_STRIDE * b[1].dim.area.height;
        tiled[i].base = calloc(1, tiled[i].luma_bytes + tiled[i].chroma_bytes);
        if (tiled[i].base == NULL)
            return NULL;
        tiled[i].chroma = tiled[i].base + tiled[i].luma_bytes;
        b[0].ptr = tiled[i].base;
        b[1].ptr = tiled[i].chroma;
        b[0].stride = b[1].stride = TILER_STRIDE;
        live++;
        return tiled[i].base;
    }
    return NULL;
}

int MemMgr_Free(void *ptr)
{
    int i;

    for (i = 0; i < TILER_MAX; i++)
        if (ptr != NULL && tiled[i].base == ptr) {
            free(tiled[i].base);
            tiled[i].base = tiled[i].chroma = NULL;
            live--;
            return 0;
        }
    fprintf(stderr, "fake_dce: MemMgr_Free of an unknown buffer\n");
    abort();
}

uint32_t MemMgr_GetStride(void *ptr)
{
    int i;

    for (i = 0; i < TILER_MAX; i++)
        if (ptr != NULL && (tiled[i].base == ptr || tiled[i].chroma == ptr))
            return TILER_STRIDE;
    return 0;
}

static int tiled_plane(void *ptr, size_t *bytes)
{
    int i;

    for (i = 0; i < TILER_MAX; i++) {
        if (ptr != NULL && tiled[i].base == ptr) {
            *bytes = tiled[i].luma_bytes;
            return 1;
        }
        if (ptr != NULL && tiled[i].chroma == ptr) {
            *bytes = tiled[i].chroma_bytes;
            return 1;
        }
    }
    return 0;
}

void *dce_alloc(int size)
{
    return alloc(size, DCE_MEM_SHARED);
}

void dce_free(void *p)
{
    release(p);
}

void *memplugin_alloc(int size, int height, int region, int align, int flags)
{
    const char *no_tiler = getenv("FAKE_DCE_NO_TILER");

    (void)align;
    if (height != 1 || flags != DCE_CORE_IPU || region < 0 || region > DCE_MEM_SHARED)
        return NULL;
    if (region == DCE_MEM_TILER_1D && no_tiler != NULL && strcmp(no_tiler, "1") == 0)
        return NULL;
    return alloc(size, region);
}

void memplugin_free(void *p)
{
    release(p);
}

Engine_Handle Engine_open(char *name, void *attrs, Engine_Error *ec)
{
    if (ec != NULL)
        *ec = 0;
    if (attrs != NULL || name == NULL || strcmp(name, "ivahd_vidsvr") != 0)
        return NULL;
    engines++;
    return &engines;
}

void Engine_close(Engine_Handle engine)
{
    if (engine == NULL)
        return;
    if (engine != &engines) {
        fprintf(stderr, "fake_dce: unknown engine\n");
        abort();
    }
    engines--;
    fprintf(stderr, "fake_dce=closed live:%d engines:%d codecs:%d calls:%d\n", live, engines,
            codecs, calls);
}

VIDDEC3_Handle VIDDEC3_create(Engine_Handle engine, char *name, IVIDDEC3_Params *params)
{
    if (engine != &engines || name == NULL || strcmp(name, "ivahd_h264dec") != 0)
        return NULL;
    head(params);
    if (params->size != (XDAS_Int32)sizeof(*params) || params->maxWidth != 800 ||
        params->maxHeight != 480 || params->forceChromaFormat != XDM_YUV_420SP ||
        params->displayBufsMode != IVIDDEC3_DISPLAYBUFS_EMBEDDED ||
        params->inputDataMode != IVIDEO_ENTIREFRAME || params->outputDataMode != IVIDEO_ENTIREFRAME)
        return NULL;
    codecs++;
    previous_id = 0;
    return &codecs;
}

XDAS_Int32 VIDDEC3_control(VIDDEC3_Handle codec, XDAS_Int32 id, IVIDDEC3_DynamicParams *dyn,
                           IVIDDEC3_Status *status)
{
    if (codec != &codecs)
        return IVIDDEC3_EFAIL;
    head(dyn);
    head(status);
    if (dyn->size != (XDAS_Int32)sizeof(*dyn) || status->size != (XDAS_Int32)sizeof(*status))
        return IVIDDEC3_EFAIL;
    if (id == XDM_SETPARAMS)
        return dyn->decodeHeader == XDM_DECODE_AU && dyn->newFrameFlag == XDAS_TRUE ? IVIDDEC3_EOK
                                                                                     : IVIDDEC3_EFAIL;
    if (id == XDM_GETBUFINFO) {
        memset(&status->bufInfo, 0, sizeof(status->bufInfo));
        status->bufInfo.minNumInBufs = 1;
        status->bufInfo.minNumOutBufs = 2;
        status->bufInfo.minInBufSize[0].bytes = 800 * 480;
        status->bufInfo.minOutBufSize[0].tileMem.width = PITCH;
        status->bufInfo.minOutBufSize[0].tileMem.height = LUMA_ROWS;
        status->bufInfo.outBufMemoryType[0] = XDM_MEMTYPE_TILED8;
        status->bufInfo.minOutBufSize[1].tileMem.width = PITCH; /* as the APIM codec reports */
        status->bufInfo.minOutBufSize[1].tileMem.height = CHROMA_ROWS;
        status->bufInfo.outBufMemoryType[1] = XDM_MEMTYPE_TILED16;
        status->bufInfo.minNumBufSets = 1;
        return IVIDDEC3_EOK;
    }
    return IVIDDEC3_EFAIL;
}

XDAS_Int32 VIDDEC3_process(VIDDEC3_Handle codec, XDM2_BufDesc *in, XDM2_BufDesc *out,
                           IVIDDEC3_InArgs *in_args, IVIDDEC3_OutArgs *out_args)
{
    struct header *hi, *hy = NULL, *huv = NULL;
    const uint8_t *bits;
    uint8_t value = 0;
    IVIDEO2_BufDesc *d;
    int i, y, tiled2d = out->descs[0].memType == XDM_MEMTYPE_TILED8;
    long pitch_y = PITCH, pitch_uv = PITCH;
    size_t yb = 0, uvb = 0;

    calls++;
    if (codec != &codecs)
        return IVIDDEC3_EFAIL;
    head(in);
    head(out);
    head(in_args);
    head(out_args);
    if (in_args->size != (XDAS_Int32)sizeof(*in_args) ||
        out_args->size != (XDAS_Int32)sizeof(*out_args) || in->numBufs != 1 || out->numBufs != 2 ||
        in_args->inputID == 0) {
        fprintf(stderr, "fake_dce: bad process arguments\n");
        abort();
    }
    hi = head(in->descs[0].buf);
    if (tiled2d) {
        if (out->descs[1].memType != XDM_MEMTYPE_TILED16 ||
            !tiled_plane(out->descs[0].buf, &yb) || !tiled_plane(out->descs[1].buf, &uvb) ||
            out->descs[0].bufSize.tileMem.width != PITCH ||
            out->descs[0].bufSize.tileMem.height != LUMA_ROWS ||
            out->descs[1].bufSize.tileMem.width != PITCH ||
            out->descs[1].bufSize.tileMem.height != CHROMA_ROWS ||
            yb < (size_t)TILER_STRIDE * LUMA_ROWS || uvb < (size_t)TILER_STRIDE * CHROMA_ROWS) {
            fprintf(stderr, "fake_dce: bad 2D buffers\n");
            abort();
        }
        if (env_set("FAKE_DCE_REFUSE_2D")) {
            out_args->extendedError = 1 << XDM_FATALERROR | 1 << XDM_UNSUPPORTEDPARAM;
            return IVIDDEC3_EFAIL;
        }
        pitch_y = pitch_uv = TILER_STRIDE;
    } else {
        hy = head(out->descs[0].buf);
        huv = head(out->descs[1].buf);
        if (out->descs[0].bufSize.bytes > hy->size || out->descs[1].bufSize.bytes > huv->size ||
            hy->size < PITCH * LUMA_ROWS || huv->size < PITCH * CHROMA_ROWS ||
            in->descs[0].memType != out->descs[0].memType) {
            fprintf(stderr, "fake_dce: bad buffers\n");
            abort();
        }
    }
    if (in_args->numBytes <= 4 || in_args->numBytes > hi->size ||
        (hi->region == DCE_MEM_TILER_1D) != (in->descs[0].memType == XDM_MEMTYPE_TILEDPAGE)) {
        fprintf(stderr, "fake_dce: bad input buffer\n");
        abort();
    }
    bits = (const uint8_t *)in->descs[0].buf;
    if (!(bits[0] == 0 && bits[1] == 0 && ((bits[2] == 1 && (bits[3] & 0x1f) == 9) ||
                                           (bits[2] == 0 && bits[3] == 1 && (bits[4] & 0x1f) == 9)))) {
        out_args->extendedError = 1 << XDM_CORRUPTEDDATA;
        return IVIDDEC3_EFAIL;
    }
    for (i = 0; i < in_args->numBytes; i++)
        value = (uint8_t)(value * 31u + bits[i]);
    for (y = 0; y < LUMA_ROWS; y++)
        memset((uint8_t *)out->descs[0].buf + y * pitch_y, (y >= Y0 && y < Y0 + 480) ? value : 16, PITCH);
    for (y = 0; y < CHROMA_ROWS; y++)
        memset((uint8_t *)out->descs[1].buf + y * pitch_uv, (uint8_t)(value ^ 0x80), PITCH);
    (void)hy;
    (void)huv;
    out_args->bytesConsumed = in_args->numBytes;
    out_args->outputID[0] = in_args->inputID;
    out_args->outputID[1] = 0;
    out_args->freeBufID[0] = previous_id;
    out_args->freeBufID[1] = 0;
    previous_id = in_args->inputID;
    out_args->displayBufsMode = IVIDDEC3_DISPLAYBUFS_EMBEDDED;
    d = &out_args->displayBufs.bufDesc[0];
    d->numPlanes = 2;
    d->imagePitch[0] = (XDAS_Int32)pitch_y;
    d->imagePitch[1] = (XDAS_Int32)pitch_uv;
    d->activeFrameRegion.topLeft.x = X0;
    d->activeFrameRegion.topLeft.y = Y0;
    d->activeFrameRegion.bottomRight.x = X0 + 800;
    d->activeFrameRegion.bottomRight.y = Y0 + 480;
    return IVIDDEC3_EOK;
}

void VIDDEC3_delete(VIDDEC3_Handle codec)
{
    if (codec == &codecs)
        codecs--;
}
