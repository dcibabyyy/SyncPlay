/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Direct decoder, step 2 (revision 35): decode an H.264 clip with the
 * APIM's hardware decoder (IVA-HD through TI DCE, /usr/lib/libdce.so.1)
 * into memory, show nothing, and report how it went: the library and its
 * symbols, the engine and codec, the buffer sizes the codec asks for, and
 * for each picture a CRC-32 of the visible luma and chroma (comparable
 * with a desktop decode of the same clip), the time it took and the
 * codec's error bits. The clip is a synthetic test pattern shipped on the
 * drive (800x480 High profile, like the iPhone's CarPlay stream); no
 * CarPlay picture is used.
 *
 * Safety: the program runs apart from the probe and the Ford HMI; it
 * stops itself after SYNCPLAY_DCE_SECONDS (alarm) and the wrapper also
 * kills it; every codec, buffer and engine it opens is released on the
 * normal path. It only reads the clip and writes its report on stdout.
 *
 * Usage: syncplay-qnx-dce-test CLIP.h264 [DUMP_DIRECTORY] (Annex-B, one
 * access unit delimiter before each picture).
 *
 * Revision 36: r35 decoded all 60 pictures on the APIM (5-6 ms each, no
 * error) but their CRCs differ from the desktop decode; the codec asked
 * for TILER 2D planes (types 1 and 2) and was given 1D ones. Each
 * attempt now runs (TILER 1D and shared memory), each picture line gives
 * the active and image regions, and with DUMP_DIRECTORY the whole luma
 * and chroma buffers of pictures 0, 1 and 30 of each attempt are written
 * there (the synthetic clip only) to find the layout on the desktop.
 */
#include <dlfcn.h>
#include <poll.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "dce-api.h"
#include "screen-api.h"

#ifndef SYNCPLAY_DCE_LIBRARY
#define SYNCPLAY_DCE_LIBRARY "libdce.so.1"
#endif
#ifndef SYNCPLAY_DCE_SECONDS
#define SYNCPLAY_DCE_SECONDS 25
#endif

enum {
    DCE_WIDTH = 800,
    DCE_HEIGHT = 480,
    DCE_POOL = 12,
    DCE_MAX_UNITS = 240,
    DCE_CLIP_MAX = 4 * 1024 * 1024,
    DCE_INPUT_MAX = 1024 * 1024,
    DCE_PLANE_MAX = 4 * 1024 * 1024,
    DCE_FRAMES_PRINTED = 90
};

static const char *dump_dir;
static int show_wanted, show_done;

static struct dce_api dce;
static void *library;

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void on_alarm(int signo)
{
    static const char line[] = "dce_test=timeout\n";

    (void)signo;
    (void)!write(1, line, sizeof(line) - 1);
    _exit(3);
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    static uint32_t table[256];
    static int ready;
    size_t i;

    if (!ready) {
        uint32_t k, c;
        int b;

        for (k = 0; k < 256; k++) {
            c = k;
            for (b = 0; b < 8; b++)
                c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[k] = c;
        }
        ready = 1;
    }
    for (i = 0; i < n; i++)
        crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return crc;
}

static int load_symbols(void)
{
    static const char *const names[] = {
        "Engine_open", "Engine_close", "VIDDEC3_create", "VIDDEC3_control", "VIDDEC3_process",
        "VIDDEC3_delete", "dce_alloc", "dce_free", "memplugin_alloc", "memplugin_free"
    };
    void **slots[] = {
        (void **)&dce.Engine_open, (void **)&dce.Engine_close, (void **)&dce.VIDDEC3_create,
        (void **)&dce.VIDDEC3_control, (void **)&dce.VIDDEC3_process, (void **)&dce.VIDDEC3_delete,
        (void **)&dce.dce_alloc, (void **)&dce.dce_free, (void **)&dce.memplugin_alloc,
        (void **)&dce.memplugin_free
    };
    unsigned i, missing = 0;

    library = dlopen(SYNCPLAY_DCE_LIBRARY, RTLD_NOW | RTLD_LOCAL);
    if (library == NULL) {
        const char *why = dlerror();

        printf("dce_library=unavailable name:%s reason:%s\n", SYNCPLAY_DCE_LIBRARY,
               why != NULL ? why : "unknown");
        return -1;
    }
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        *slots[i] = dlsym(library, names[i]);
        if (*slots[i] == NULL) {
            printf("dce_symbol=missing name:%s\n", names[i]);
            missing++;
        }
    }
    printf("dce_library=loaded name:%s symbols:%u missing:%u\n", SYNCPLAY_DCE_LIBRARY,
           (unsigned)(sizeof(names) / sizeof(names[0])) - missing, missing);
    return missing == 0 ? 0 : -1;
}

/* Access units: from one access unit delimiter (00 00 00 01 09 or
 * 00 00 01 09) to the next. Returns how many were found. */
static unsigned split_units(const uint8_t *clip, size_t size, size_t *start, size_t *length)
{
    unsigned n = 0;
    size_t i;

    for (i = 0; i + 4 <= size && n < DCE_MAX_UNITS; i++) {
        if (clip[i] == 0 && clip[i + 1] == 0 &&
            ((clip[i + 2] == 1 && (clip[i + 3] & 0x1f) == 9) ||
             (i + 5 <= size && clip[i + 2] == 0 && clip[i + 3] == 1 && (clip[i + 4] & 0x1f) == 9))) {
            if (n > 0)
                length[n - 1] = i - start[n - 1];
            start[n++] = i;
            i += 3;
        }
    }
    if (n > 0)
        length[n - 1] = size - start[n - 1];
    return n;
}

struct picture {
    void *luma, *chroma;
    int locked;
};

struct variant {
    const char *name;
    int region, memtype;
    int tiler2d, shift; /* revision 39: 2D picture buffers; columns to the left */
};

struct session {
    Engine_Handle engine;
    VIDDEC3_Handle codec;
    IVIDDEC3_Params *params;
    IVIDDEC3_DynamicParams *dyn;
    IVIDDEC3_Status *status;
    XDM2_BufDesc *in_bufs, *out_bufs;
    IVIDDEC3_InArgs *in_args;
    IVIDDEC3_OutArgs *out_args;
    void *input;
    struct picture pool[DCE_POOL];
    long luma_bytes, chroma_bytes;
    int tiler2d;
    long pitch_y, pitch_uv; /* revision 39: TILER 2D strides (0: the codec's) */
    XDM2_BufSize tile[2];
};

/* Revision 39: TILER 2D picture buffers, as the codec asks (TILED8 luma,
 * TILED16 chroma). r36 showed that 1D buffers give a picture 12 pixels off
 * with spoiled edges. Allocated with MemMgr_Alloc from the APIM's
 * libmemmgr.so.1 (TI's ti-qnx-tiler); the block layout follows TI's BSD
 * memmgr.h/mem_types.h, and the APIM's MemMgr_Alloc steps through the block
 * array 20 bytes at a time, which this layout gives on 32-bit ARM. */
#ifndef SYNCPLAY_MEMMGR_LIBRARY
#define SYNCPLAY_MEMMGR_LIBRARY "libmemmgr.so.1"
#endif
enum { TILER_FMT_8BIT = 1, TILER_FMT_16BIT = 2 };

struct tiler_block {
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
#if defined(__arm__)
typedef char tiler_block_is_20_bytes[sizeof(struct tiler_block) == 20 ? 1 : -1];
#endif

static struct {
    int loaded;
    void *(*alloc)(struct tiler_block *blocks, int count);
    int (*free)(void *ptr);
    uint32_t (*stride)(void *ptr);
} mm;

static int memmgr_load(void)
{
    void *lib;

    if (mm.loaded)
        return mm.loaded > 0 ? 0 : -1;
    mm.loaded = -1;
    lib = dlopen(SYNCPLAY_MEMMGR_LIBRARY, RTLD_NOW | RTLD_LOCAL);
    if (lib == NULL) {
        const char *why = dlerror();

        printf("dce_memmgr=unavailable reason:%s\n", why != NULL ? why : "unknown");
        return -1;
    }
    *(void **)&mm.alloc = dlsym(lib, "MemMgr_Alloc");
    *(void **)&mm.free = dlsym(lib, "MemMgr_Free");
    *(void **)&mm.stride = dlsym(lib, "MemMgr_GetStride");
    if (mm.alloc == NULL || mm.free == NULL || mm.stride == NULL) {
        printf("dce_memmgr=missing_symbols\n");
        return -1;
    }
    mm.loaded = 1;
    return 0;
}


static void session_close(struct session *s)
{
    unsigned i;

    if (s->codec != NULL)
        dce.VIDDEC3_delete(s->codec);
    for (i = 0; i < DCE_POOL; i++) {
        if (s->tiler2d) {
            if (s->pool[i].luma != NULL)
                mm.free(s->pool[i].luma);
            continue;
        }
        if (s->pool[i].luma != NULL)
            dce.memplugin_free(s->pool[i].luma);
        if (s->pool[i].chroma != NULL)
            dce.memplugin_free(s->pool[i].chroma);
    }
    if (s->input != NULL)
        dce.memplugin_free(s->input);
    if (s->params != NULL)
        dce.dce_free(s->params);
    if (s->dyn != NULL)
        dce.dce_free(s->dyn);
    if (s->status != NULL)
        dce.dce_free(s->status);
    if (s->in_bufs != NULL)
        dce.dce_free(s->in_bufs);
    if (s->out_bufs != NULL)
        dce.dce_free(s->out_bufs);
    if (s->in_args != NULL)
        dce.dce_free(s->in_args);
    if (s->out_args != NULL)
        dce.dce_free(s->out_args);
    memset(s, 0, sizeof(*s));
}

/* The plane sizes from XDM_GETBUFINFO, as bytes for a linear buffer. */
static long plane_bytes(const XDM1_AlgBufInfo *info, int plane)
{
    XDAS_Int32 type = info->outBufMemoryType[plane];
    long w = info->minOutBufSize[plane].tileMem.width, h = info->minOutBufSize[plane].tileMem.height;

    if (type == XDM_MEMTYPE_TILED8 || type == XDM_MEMTYPE_TILED16 || type == XDM_MEMTYPE_TILED32) {
        if (w <= 0 || h <= 0 || w > 8192 || h > 8192)
            return 0;
        return w * h * (type == XDM_MEMTYPE_TILED16 ? 2 : type == XDM_MEMTYPE_TILED32 ? 4 : 1);
    }
    return info->minOutBufSize[plane].bytes;
}

/* Revision 37: the decoded pictures on the screen, in a QNX Screen window
 * of SyncPlay's own (as the SYNC 3 Quake II port opens one), for the
 * clip's few seconds; then the window is destroyed. r36 showed that with
 * 1D buffers the codec puts the picture 12 pixels left of the active
 * region it reports (and spoils about 12 columns at each edge), so the
 * copy starts there. NV12 first; RGBX with a software conversion if the
 * window refuses NV12. */
#ifndef SYNCPLAY_SCREEN_LIBRARY
#define SYNCPLAY_SCREEN_LIBRARY "libscreen.so.1"
#endif
enum { DCE_TILER1D_SHIFT = 12, SHOW_PASSES = 3, SHOW_FRAME_MS = 33 };

static struct screen_api scr;
/* Revision 38: where the window goes; the player moves it to the app's
 * picture and keeps it hidden until the app is in front. */
static struct {
    int x, y, w, h, player;
} layout = { 0, 0, DCE_WIDTH, DCE_HEIGHT, 0 };
/* Revision 46: SYNCPLAY_FULLSCREEN=1 puts the player's window over the
 * whole screen (800x480, like the Quake II port) instead of the app's
 * picture, takes the touches itself and sends them to the probe; it still
 * shows only while the SyncPlay app is in front (camera and Ford screens
 * hide it), and holding the top-left corner for 1.5 s dismisses it until
 * the app is left and opened again. SYNCPLAY_ALWAYS_ON=1 removes the
 * player's time limit (it ends when the probe closes). */
static int play_fullscreen, play_always, play_dismissed;
#ifndef SYNCPLAY_FULLSCREEN_FILE
#define SYNCPLAY_FULLSCREEN_FILE "/fs/tmpfs/syncplay-fullscreen.txt"
#endif

static struct {
    int open, rgbx, stride, offsets[3], visible;
    screen_context_t ctx;
    screen_window_t win;
    screen_buffer_t bufs[2];
    unsigned char *ptr[2];
    unsigned posted, failed;
    long copy_ms, max_copy_ms, last_post_ms;
} show;

static int screen_symbols(void)
{
    static const char *const names[] = {
        "screen_create_context", "screen_destroy_context", "screen_create_window",
        "screen_destroy_window", "screen_set_window_property_iv", "screen_set_window_property_cv",
        "screen_get_window_property_pv", "screen_create_window_buffers",
        "screen_get_buffer_property_pv", "screen_get_buffer_property_iv", "screen_post_window",
        "screen_flush_context"
    };
    void **slots[] = {
        (void **)&scr.create_context, (void **)&scr.destroy_context, (void **)&scr.create_window,
        (void **)&scr.destroy_window, (void **)&scr.set_window_property_iv,
        (void **)&scr.set_window_property_cv, (void **)&scr.get_window_property_pv,
        (void **)&scr.create_window_buffers, (void **)&scr.get_buffer_property_pv,
        (void **)&scr.get_buffer_property_iv, (void **)&scr.post_window, (void **)&scr.flush_context
    };
    void *lib = dlopen(SYNCPLAY_SCREEN_LIBRARY, RTLD_NOW | RTLD_LOCAL);
    unsigned i, missing = 0;

    if (lib == NULL) {
        const char *why = dlerror();

        printf("screen_library=unavailable reason:%s\n", why != NULL ? why : "unknown");
        return -1;
    }
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        *slots[i] = dlsym(lib, names[i]);
        if (*slots[i] == NULL) {
            printf("screen_symbol=missing name:%s\n", names[i]);
            missing++;
        }
    }
    printf("screen_library=loaded symbols:%u missing:%u\n",
           (unsigned)(sizeof(names) / sizeof(names[0])) - missing, missing);
    {
        void *a = dlsym(lib, "screen_create_event"), *b = dlsym(lib, "screen_destroy_event");
        void *c = dlsym(lib, "screen_get_event"), *d = dlsym(lib, "screen_get_event_property_iv");

        memcpy(&scr.create_event, &a, sizeof(a));
        memcpy(&scr.destroy_event, &b, sizeof(b));
        memcpy(&scr.get_event, &c, sizeof(c));
        memcpy(&scr.get_event_property_iv, &d, sizeof(d));
        printf("screen_events=%s\n", a && b && c && d ? "available" : "missing");
    }
    return missing == 0 ? 0 : -1;
}

static void show_close(void)
{
    long t = now_ms();

    if (show.win != NULL)
        scr.destroy_window(show.win);
    if (show.ctx != NULL)
        scr.destroy_context(show.ctx);
    if (show.open || show.ctx != NULL)
        printf("screen_closed=posted:%u failed:%u copy_ms:%ld max_copy_ms:%ld ms:%ld\n",
               show.posted, show.failed, show.copy_ms, show.max_copy_ms, now_ms() - t);
    memset(&show, 0, sizeof(show));
}

/* One window, NV12 or RGBX, two buffers. Returns 0 when ready. */
static int show_window(int rgbx)
{
    int usage = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE, format = rgbx ? SCREEN_FORMAT_RGBX8888
                                                                        : SCREEN_FORMAT_NV12;
    int size[2] = { DCE_WIDTH, DCE_HEIGHT }, view[2] = { layout.w, layout.h },
        pos[2] = { layout.x, layout.y }, zorder = 0x7fffffff;
    int never = SCREEN_SENSITIVITY_NEVER, hidden = 0;
    int touch = SCREEN_SENSITIVITY_TEST;
    int transparency = SCREEN_TRANSPARENCY_NONE, interval = 1, rc, i;
    const char *step = "create_window";
    static const char id[] = "syncplay";

    rc = scr.create_window(&show.win, show.ctx);
    if (rc == 0) { step = "usage"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_USAGE, &usage); }
    if (rc == 0) { step = "format"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_FORMAT, &format); }
    if (rc == 0) { step = "buffer_size"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_BUFFER_SIZE, size); }
    if (rc == 0) { step = "size"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_SIZE, view); }
    if (rc == 0) { step = "position"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_POSITION, pos); }
    if (rc == 0) { step = "zorder"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_ZORDER, &zorder); }
    if (rc == 0) { step = "transparency"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_TRANSPARENCY, &transparency); }
    if (rc == 0) { step = "swap_interval"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_SWAP_INTERVAL, &interval); }
    if (rc == 0 && layout.player) {
        step = "sensitivity";
        rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_SENSITIVITY,
                                        &never);
        (void)touch;
        if (rc == 0) { step = "visible"; rc = scr.set_window_property_iv(show.win, SCREEN_PROPERTY_VISIBLE, &hidden); }
    }
    if (rc == 0)
        (void)scr.set_window_property_cv(show.win, SCREEN_PROPERTY_ID_STRING, (int)strlen(id), id);
    if (rc == 0) { step = "create_buffers"; rc = scr.create_window_buffers(show.win, 2); }
    if (rc == 0) { step = "render_buffers"; rc = scr.get_window_property_pv(show.win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)show.bufs); }
    for (i = 0; i < 2 && rc == 0; i++) {
        void *p = NULL;

        step = "pointer";
        rc = show.bufs[i] == NULL ? -1 : scr.get_buffer_property_pv(show.bufs[i], SCREEN_PROPERTY_POINTER, &p);
        show.ptr[i] = p;
        if (rc == 0) { step = "stride"; rc = scr.get_buffer_property_iv(show.bufs[i], SCREEN_PROPERTY_STRIDE, &show.stride); }
        if (rc == 0 && !rgbx) {
            step = "planar_offsets";
            rc = scr.get_buffer_property_iv(show.bufs[i], SCREEN_PROPERTY_PLANAR_OFFSETS, show.offsets);
        }
        if (rc == 0 && (p == NULL || show.stride < (rgbx ? 4 * DCE_WIDTH : DCE_WIDTH) ||
                        show.stride > 16384)) {
            step = "buffer_check";
            rc = -1;
        }
    }
    if (rc == 0 && !rgbx) {
        if (show.offsets[1] == 0)
            show.offsets[1] = show.stride * DCE_HEIGHT;
        if (show.offsets[0] < 0 || show.offsets[1] < show.offsets[0] + show.stride * DCE_HEIGHT ||
            show.offsets[1] > 64 * 1024 * 1024) {
            step = "offsets_check";
            rc = -1;
        }
    }
    printf("screen_window=%s format:%s stride:%d offsets:%d,%d step:%s errno:%d\n",
           rc == 0 ? "ready" : "failed", rgbx ? "rgbx" : "nv12", show.stride, show.offsets[0],
           show.offsets[1], step, rc == 0 ? 0 : errno);
    if (rc != 0) {
        if (show.win != NULL)
            scr.destroy_window(show.win);
        show.win = NULL;
        return -1;
    }
    show.rgbx = rgbx;
    show.open = 1;
    show.visible = !layout.player;
    return 0;
}

/* Revision 38: move, show or hide the player's window. */
static void show_view(int on, int x, int y, int w, int h)
{
    int pos[2], size[2], visible = on ? 1 : 0;

    if (!show.open)
        return;
    if (play_fullscreen) {
        /* The whole screen whatever the app says; the app only says
         * whether it is in front. Dismissed: hidden until it is not. */
        if (!on)
            play_dismissed = 0;
        if (play_dismissed)
            on = 0;
        x = layout.x;
        y = layout.y;
        w = layout.w;
        h = layout.h;
    }
    if (on && w >= 64 && h >= 64 && x >= 0 && y >= 0 && x + w <= 1920 && y + h <= 1080 &&
        (x != layout.x || y != layout.y || w != layout.w || h != layout.h)) {
        layout.x = x;
        layout.y = y;
        layout.w = w;
        layout.h = h;
        pos[0] = x;
        pos[1] = y;
        size[0] = w;
        size[1] = h;
        (void)scr.set_window_property_iv(show.win, SCREEN_PROPERTY_POSITION, pos);
        (void)scr.set_window_property_iv(show.win, SCREEN_PROPERTY_SIZE, size);
        printf("player_view=placed x:%d y:%d w:%d h:%d\n", x, y, w, h);
    }
    if (visible != show.visible) {
        (void)scr.set_window_property_iv(show.win, SCREEN_PROPERTY_VISIBLE, &visible);
        show.visible = visible;
        printf("player_view=%s\n", visible ? "shown" : "hidden");
    }
    (void)scr.flush_context(show.ctx, 0);
}

static int show_open(void)
{
    int rc;

    if (screen_symbols() != 0)
        return -1;
    /* Revision 47: checked once the symbols are loaded (r46 checked before
     * and always fell back to the app's window). */
    if (play_fullscreen && (scr.create_event == NULL || scr.get_event == NULL ||
                            scr.get_event_property_iv == NULL || scr.destroy_event == NULL)) {
        play_fullscreen = 0;
        layout.x = layout.y = 0;
        printf("player_fullscreen=off reason:no_events\n");
    }
    rc = scr.create_context(&show.ctx, SCREEN_WINDOW_MANAGER_CONTEXT);
    printf("screen_context=%s errno:%d\n", rc == 0 ? "created" : "failed", rc == 0 ? 0 : errno);
    if (rc != 0) {
        show.ctx = NULL;
        return -1;
    }
    if (show_window(0) == 0 || show_window(1) == 0)
        return 0;
    show_close();
    return -1;
}

static unsigned char clamp(int v)
{
    return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* Copy one decoded picture (its visible 800x480 from x0,y0 in the
 * codec's buffers) into the next window buffer and post it. */
static void show_frame(const unsigned char *luma, const unsigned char *chroma, long luma_bytes,
                       long chroma_bytes, long pitch, long pitch_uv, long x0, long y0)
{
    unsigned b = show.posted % 2;
    unsigned char *dst = show.ptr[b];
    int dirty[4] = { 0, 0, DCE_WIDTH, DCE_HEIGHT }, rc;
    long t = now_ms(), r, c;

    if (!show.open)
        return;
    if (x0 < 0 || y0 < 0 || (y0 + DCE_HEIGHT - 1) * pitch + x0 + DCE_WIDTH > luma_bytes ||
        (y0 / 2 + DCE_HEIGHT / 2 - 1) * pitch_uv + x0 + DCE_WIDTH > chroma_bytes) {
        show.failed++;
        return;
    }
    if (!show.rgbx) {
        for (r = 0; r < DCE_HEIGHT; r++)
            memcpy(dst + show.offsets[0] + r * show.stride, luma + (y0 + r) * pitch + x0, DCE_WIDTH);
        for (r = 0; r < DCE_HEIGHT / 2; r++)
            memcpy(dst + show.offsets[1] + r * show.stride, chroma + (y0 / 2 + r) * pitch_uv + x0,
                   DCE_WIDTH);
    } else {
        for (r = 0; r < DCE_HEIGHT; r++) {
            const unsigned char *ly = luma + (y0 + r) * pitch + x0;
            const unsigned char *uv = chroma + (y0 / 2 + r / 2) * pitch_uv + x0;
            unsigned char *out = dst + r * show.stride;

            for (c = 0; c < DCE_WIDTH; c++) {
                int yy = 298 * (ly[c] - 16), u = uv[c & ~1L] - 128, v = uv[c | 1L] - 128;

                out[4 * c] = clamp((yy + 409 * v + 128) >> 8);
                out[4 * c + 1] = clamp((yy - 100 * u - 208 * v + 128) >> 8);
                out[4 * c + 2] = clamp((yy + 516 * u + 128) >> 8);
                out[4 * c + 3] = 255;
            }
        }
    }
    t = now_ms() - t;
    show.copy_ms += t;
    if (t > show.max_copy_ms)
        show.max_copy_ms = t;
    rc = scr.post_window(show.win, show.bufs[b], 1, dirty, 0);
    if (rc != 0) {
        if (show.failed++ == 0)
            printf("screen_post=failed n:%u errno:%d\n", show.posted, errno);
        return;
    }
    if (show.posted++ == 0)
        printf("screen_post=first copy_ms:%ld\n", t);
    /* Pace at about 30 pictures a second (not in the player: it shows
     * pictures as they come). */
    if (show.last_post_ms != 0 && !layout.player) {
        long wait = SHOW_FRAME_MS - (now_ms() - show.last_post_ms);

        if (wait > 0) {
            struct timespec ts = { 0, wait * 1000000L };

            nanosleep(&ts, NULL);
        }
    }
    show.last_post_ms = now_ms();
}

/* Revision 36: the whole buffers of one picture, for the desktop. */
static void dump_picture(const struct variant *v, const struct picture *p, long luma, long chroma,
                         unsigned n)
{
    char path[512];
    FILE *f;
    int ok;

    if (dump_dir == NULL || (n != 0 && n != 1 && n != 30))
        return;
    snprintf(path, sizeof(path), "%s/%s-%02u-y.raw", dump_dir, v->name, n);
    f = fopen(path, "wb");
    ok = f != NULL && fwrite(p->luma, 1, (size_t)luma, f) == (size_t)luma;
    if (f != NULL)
        ok = fclose(f) == 0 && ok;
    snprintf(path, sizeof(path), "%s/%s-%02u-uv.raw", dump_dir, v->name, n);
    f = ok ? fopen(path, "wb") : NULL;
    ok = f != NULL && fwrite(p->chroma, 1, (size_t)chroma, f) == (size_t)chroma;
    if (f != NULL)
        ok = fclose(f) == 0 && ok;
    printf("dce_dump=%s n:%u luma:%ld chroma:%ld %s\n", v->name, n, luma, chroma,
           ok ? "written" : "failed");
}

static void report_frame(const struct variant *v, struct session *s, unsigned n, int id, long ms,
                         XDAS_Int32 err, unsigned *printed)
{
    const IVIDEO2_BufDesc *d = &s->out_args->displayBufs.bufDesc[0];
    long pitch_y = s->tiler2d ? s->pitch_y : d->imagePitch[0];
    long pitch_uv = s->tiler2d ? s->pitch_uv : d->imagePitch[1];
    long x0 = d->activeFrameRegion.topLeft.x, y0 = d->activeFrameRegion.topLeft.y;
    long x1 = d->activeFrameRegion.bottomRight.x, y1 = d->activeFrameRegion.bottomRight.y;
    const struct picture *p;
    uint32_t crc_y = 0xffffffffu, crc_uv = 0xffffffffu;
    long y;

    if (*printed >= DCE_FRAMES_PRINTED)
        return;
    (*printed)++;
    if (n == 0)
        printf("dce_layout=n:0 planes:%d layout:%d image:%d,%d-%d,%d active:%d,%d-%d,%d "
               "frame_type:%d chroma_format:%d content:%d plane0_type:%d plane1_type:%d\n",
               (int)d->numPlanes, (int)d->dataLayout, (int)d->imageRegion.topLeft.x,
               (int)d->imageRegion.topLeft.y, (int)d->imageRegion.bottomRight.x,
               (int)d->imageRegion.bottomRight.y, (int)x0, (int)y0, (int)x1, (int)y1,
               (int)d->frameType, (int)d->chromaFormat, (int)d->contentType,
               (int)d->planeDesc[0].memType, (int)d->planeDesc[1].memType);
    if (id >= 1 && id <= DCE_POOL && !s->tiler2d)
        dump_picture(v, &s->pool[id - 1], s->luma_bytes, s->chroma_bytes, n);
    if (n == 0)
        printf("dce_pitch=n:0 codec:%d/%d used:%ld/%ld shift:%d\n", (int)d->imagePitch[0],
               (int)d->imagePitch[1], pitch_y, pitch_uv, v->shift);
    if (id < 1 || id > DCE_POOL) {
        printf("dce_frame=n:%u id:%d unknown_id ext:0x%x\n", n, id, (unsigned)err);
        return;
    }
    p = &s->pool[id - 1];
    if (pitch_uv <= 0)
        pitch_uv = pitch_y;
    if (x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 || pitch_y < x1 || pitch_uv < x1 ||
        y1 * pitch_y > s->luma_bytes || (y1 / 2) * pitch_uv > s->chroma_bytes) {
        printf("dce_frame=n:%u id:%d region:%ld,%ld-%ld,%ld pitch:%ld/%ld outside_buffer ext:0x%x\n",
               n, id, x0, y0, x1, y1, pitch_y, pitch_uv, (unsigned)err);
        return;
    }
    for (y = y0; y < y1; y++)
        crc_y = crc32_update(crc_y, (const uint8_t *)p->luma + y * pitch_y + x0, (size_t)(x1 - x0));
    for (y = y0 / 2; y < y1 / 2; y++)
        crc_uv = crc32_update(crc_uv, (const uint8_t *)p->chroma + y * pitch_uv + x0,
                              (size_t)(x1 - x0));
    printf("dce_frame=n:%u id:%d size:%ldx%ld at:%ld,%ld pitch:%ld/%ld crc_y:%08x crc_uv:%08x "
           "ms:%ld ext:0x%x\n",
           n, id, x1 - x0, y1 - y0, x0, y0, pitch_y, pitch_uv, (unsigned)(crc_y ^ 0xffffffffu),
           (unsigned)(crc_uv ^ 0xffffffffu), ms, (unsigned)err);
}

/* Engine, codec, parameters and buffers for one kind of buffer. Returns 0
 * when ready; on failure what was made stays in s for session_end. */
static int session_open(struct session *s, const struct variant *v)
{
    Engine_Error ec = 0;
    XDAS_Int32 rc;
    long t;
    unsigned i;

    t = now_ms();
    s->engine = dce.Engine_open("ivahd_vidsvr", NULL, &ec);
    printf("dce_engine=%s ec:%d ms:%ld\n", s->engine != NULL ? "open" : "failed", ec, now_ms() - t);
    if (s->engine == NULL)
        return -1;

    s->params = dce.dce_alloc(sizeof(*s->params));
    s->dyn = dce.dce_alloc(sizeof(*s->dyn));
    s->status = dce.dce_alloc(sizeof(*s->status));
    s->in_bufs = dce.dce_alloc(sizeof(*s->in_bufs));
    s->out_bufs = dce.dce_alloc(sizeof(*s->out_bufs));
    s->in_args = dce.dce_alloc(sizeof(*s->in_args));
    s->out_args = dce.dce_alloc(sizeof(*s->out_args));
    if (s->params == NULL || s->dyn == NULL || s->status == NULL || s->in_bufs == NULL ||
        s->out_bufs == NULL || s->in_args == NULL || s->out_args == NULL) {
        printf("dce_alloc=failed what:control_structures\n");
        return -1;
    }
    memset(s->params, 0, sizeof(*s->params));
    s->params->size = sizeof(*s->params);
    s->params->maxWidth = DCE_WIDTH;
    s->params->maxHeight = DCE_HEIGHT;
    s->params->maxFrameRate = 30000;
    s->params->maxBitRate = 10000000;
    s->params->dataEndianness = XDM_BYTE;
    s->params->forceChromaFormat = XDM_YUV_420SP;
    s->params->operatingMode = IVIDEO_DECODE_ONLY;
    s->params->displayDelay = IVIDDEC3_DECODE_ORDER;
    s->params->inputDataMode = IVIDEO_ENTIREFRAME;
    s->params->outputDataMode = IVIDEO_ENTIREFRAME;
    s->params->numInputDataUnits = 0;
    s->params->numOutputDataUnits = 0;
    s->params->errorInfoMode = IVIDEO_ERRORINFO_OFF;
    s->params->displayBufsMode = IVIDDEC3_DISPLAYBUFS_EMBEDDED;
    for (i = 0; i < IVIDEO_MAX_NUM_METADATA_PLANES; i++)
        s->params->metadataType[i] = IVIDEO_METADATAPLANE_NONE;

    t = now_ms();
    s->codec = dce.VIDDEC3_create(s->engine, "ivahd_h264dec", s->params);
    printf("dce_codec=%s name:ivahd_h264dec ms:%ld\n", s->codec != NULL ? "created" : "failed",
           now_ms() - t);
    if (s->codec == NULL)
        return -1;

    memset(s->dyn, 0, sizeof(*s->dyn));
    s->dyn->size = sizeof(*s->dyn);
    s->dyn->decodeHeader = XDM_DECODE_AU;
    s->dyn->displayWidth = 0;
    s->dyn->frameSkipMode = IVIDEO_NO_SKIP;
    s->dyn->newFrameFlag = XDAS_TRUE;
    s->dyn->lateAcquireArg = -1;
    memset(s->status, 0, sizeof(*s->status));
    s->status->size = sizeof(*s->status);
    rc = dce.VIDDEC3_control(s->codec, XDM_SETPARAMS, s->dyn, s->status);
    printf("dce_control=setparams rc:%d ext:0x%x\n", (int)rc, (unsigned)s->status->extendedError);
    if (rc != IVIDDEC3_EOK)
        return -1;
    rc = dce.VIDDEC3_control(s->codec, XDM_GETBUFINFO, s->dyn, s->status);
    printf("dce_bufinfo=rc:%d in_bufs:%d out_bufs:%d in_bytes:%d out0:%d,%d type0:%d out1:%d,%d "
           "type1:%d sets:%d\n",
           (int)rc, (int)s->status->bufInfo.minNumInBufs, (int)s->status->bufInfo.minNumOutBufs,
           (int)s->status->bufInfo.minInBufSize[0].bytes,
           (int)s->status->bufInfo.minOutBufSize[0].tileMem.width,
           (int)s->status->bufInfo.minOutBufSize[0].tileMem.height,
           (int)s->status->bufInfo.outBufMemoryType[0],
           (int)s->status->bufInfo.minOutBufSize[1].tileMem.width,
           (int)s->status->bufInfo.minOutBufSize[1].tileMem.height,
           (int)s->status->bufInfo.outBufMemoryType[1], (int)s->status->bufInfo.minNumBufSets);
    if (rc != IVIDDEC3_EOK)
        return -1;
    s->luma_bytes = plane_bytes(&s->status->bufInfo, 0);
    s->chroma_bytes = plane_bytes(&s->status->bufInfo, 1);
    if (s->luma_bytes <= 0 || s->luma_bytes > DCE_PLANE_MAX || s->chroma_bytes <= 0 ||
        s->chroma_bytes > DCE_PLANE_MAX) {
        printf("dce_bufinfo=unusable luma:%ld chroma:%ld\n", s->luma_bytes, s->chroma_bytes);
        return -1;
    }

    s->tile[0] = s->status->bufInfo.minOutBufSize[0];
    s->tile[1] = s->status->bufInfo.minOutBufSize[1];
    s->input = dce.memplugin_alloc(DCE_INPUT_MAX, 1, v->region, 0, DCE_CORE_IPU);
    if (v->tiler2d && (memmgr_load() != 0 || s->tile[0].tileMem.width <= 0 ||
                       s->tile[0].tileMem.height <= 0 || s->tile[1].tileMem.width <= 0 ||
                       s->tile[1].tileMem.height <= 0 || s->tile[0].tileMem.width > 4096 ||
                       s->tile[0].tileMem.height > 4096)) {
        printf("dce_buffers=failed reason:tiler2d_unavailable\n");
        return -1;
    }
    s->tiler2d = v->tiler2d;
    for (i = 0; i < DCE_POOL && s->input != NULL; i++) {
        if (v->tiler2d) {
            struct tiler_block b[2];

            memset(b, 0, sizeof(b));
            b[0].format = TILER_FMT_8BIT;
            b[0].dim.area.width = (uint16_t)s->tile[0].tileMem.width;
            b[0].dim.area.height = (uint16_t)s->tile[0].tileMem.height;
            b[1].format = TILER_FMT_16BIT;
            b[1].dim.area.width = (uint16_t)(s->tile[1].tileMem.width / 2);
            b[1].dim.area.height = (uint16_t)s->tile[1].tileMem.height;
            s->pool[i].luma = mm.alloc(b, 2);
            s->pool[i].chroma = s->pool[i].luma != NULL ? b[1].ptr : NULL;
            if (s->pool[i].luma == NULL || s->pool[i].chroma == NULL)
                break;
            if (i == 0) {
                s->pitch_y = (long)mm.stride(s->pool[i].luma);
                s->pitch_uv = (long)mm.stride(s->pool[i].chroma);
                s->luma_bytes = s->pitch_y * s->tile[0].tileMem.height;
                s->chroma_bytes = s->pitch_uv * s->tile[1].tileMem.height;
                printf("dce_tiler2d=luma:%dx%d stride:%ld chroma:%dx%d stride:%ld\n",
                       (int)s->tile[0].tileMem.width, (int)s->tile[0].tileMem.height, s->pitch_y,
                       (int)s->tile[1].tileMem.width, (int)s->tile[1].tileMem.height, s->pitch_uv);
                if (s->pitch_y < s->tile[0].tileMem.width || s->pitch_uv < s->tile[1].tileMem.width) {
                    printf("dce_buffers=failed reason:tiler2d_stride\n");
                    i++;
                    break;
                }
            }
            continue;
        }
        s->pool[i].luma = dce.memplugin_alloc((int)s->luma_bytes, 1, v->region, 0, DCE_CORE_IPU);
        s->pool[i].chroma = dce.memplugin_alloc((int)s->chroma_bytes, 1, v->region, 0, DCE_CORE_IPU);
        if (s->pool[i].luma == NULL || s->pool[i].chroma == NULL)
            break;
    }
    printf("dce_buffers=%s input:%d pictures:%u luma:%ld chroma:%ld\n",
           s->input != NULL && i == DCE_POOL ? "allocated" : "failed", DCE_INPUT_MAX, i,
           s->luma_bytes, s->chroma_bytes);
    if (s->input == NULL || i != DCE_POOL)
        return -1;

    return 0;
}

/* Revision 38: one access unit through the codec. Returns the pool id of
 * the picture shown (1..DCE_POOL), 0 when none, -1 when the unit could not
 * be sent (too large, pool full), -2 on a fatal codec error. */
static int session_decode(struct session *s, const struct variant *v, const uint8_t *unit,
                          size_t length, long *ms, XDAS_Int32 *rc_out)
{
    int slot = -1;
    unsigned i;
    long t;
    XDAS_Int32 rc;

    *ms = 0;
    *rc_out = 0;
    if (length == 0 || length > DCE_INPUT_MAX)
        return -1;
    for (i = 0; i < DCE_POOL && slot < 0; i++)
        if (!s->pool[i].locked)
            slot = (int)i;
    if (slot < 0)
        return -1;
    memcpy(s->input, unit, length);
    memset(s->in_bufs, 0, sizeof(*s->in_bufs));
    s->in_bufs->numBufs = 1;
    s->in_bufs->descs[0].buf = (XDAS_Int8 *)s->input;
    s->in_bufs->descs[0].memType = (XDAS_Int16)v->memtype;
    s->in_bufs->descs[0].bufSize.bytes = (XDAS_Int32)length;
    memset(s->out_bufs, 0, sizeof(*s->out_bufs));
    s->out_bufs->numBufs = 2;
    s->out_bufs->descs[0].buf = (XDAS_Int8 *)s->pool[slot].luma;
    s->out_bufs->descs[1].buf = (XDAS_Int8 *)s->pool[slot].chroma;
    if (s->tiler2d) {
        s->out_bufs->descs[0].memType = XDM_MEMTYPE_TILED8;
        s->out_bufs->descs[0].bufSize = s->tile[0];
        s->out_bufs->descs[1].memType = XDM_MEMTYPE_TILED16;
        s->out_bufs->descs[1].bufSize = s->tile[1];
    } else {
        s->out_bufs->descs[0].memType = (XDAS_Int16)v->memtype;
        s->out_bufs->descs[0].bufSize.bytes = (XDAS_Int32)s->luma_bytes;
        s->out_bufs->descs[1].memType = (XDAS_Int16)v->memtype;
        s->out_bufs->descs[1].bufSize.bytes = (XDAS_Int32)s->chroma_bytes;
    }
    memset(s->in_args, 0, sizeof(*s->in_args));
    s->in_args->size = sizeof(*s->in_args);
    s->in_args->numBytes = (XDAS_Int32)length;
    s->in_args->inputID = slot + 1;
    memset(s->out_args, 0, sizeof(*s->out_args));
    s->out_args->size = sizeof(*s->out_args);
    s->pool[slot].locked = 1;

    t = now_ms();
    rc = dce.VIDDEC3_process(s->codec, s->in_bufs, s->out_bufs, s->in_args, s->out_args);
    *ms = now_ms() - t;
    *rc_out = rc;
    if (XDM_ISFATALERROR(s->out_args->extendedError) || rc < -1)
        return -2;
    for (i = 0; i < IVIDEO2_MAX_IO_BUFFERS && s->out_args->freeBufID[i] != 0; i++)
        if (s->out_args->freeBufID[i] >= 1 && s->out_args->freeBufID[i] <= DCE_POOL)
            s->pool[s->out_args->freeBufID[i] - 1].locked = 0;
    if (s->out_args->outputID[0] >= 1 && s->out_args->outputID[0] <= DCE_POOL)
        return (int)s->out_args->outputID[0];
    return 0;
}

static void session_end(struct session *s)
{
    long t = now_ms();
    Engine_Handle engine = s->engine;

    session_close(s);
    if (engine != NULL)
        dce.Engine_close(engine);
    printf("dce_closed=ms:%ld\n", now_ms() - t);
}

/* One full attempt with one kind of buffer. Returns the pictures shown,
 * or -1 when the codec could not start. */
static int attempt(const struct variant *v, const uint8_t *clip, const size_t *start,
                   const size_t *length, unsigned units)
{
    struct session s;
    XDAS_Int32 rc;
    long t, total_ms = 0, max_ms = 0, first_ms = -1;
    unsigned k, shown = 0, errors = 0, fatal = 0, printed = 0, input_bytes = 0;
    unsigned passes = show_wanted && !show_done && v->region == DCE_MEM_TILER_1D ? SHOW_PASSES : 1;
    int result = -1;

    memset(&s, 0, sizeof(s));
    printf("dce_attempt=%s region:%d memtype:%d\n", v->name, v->region, v->memtype);
    if (session_open(&s, v) != 0)
        goto done;
    result = 0;
    if (passes > 1 && show_open() != 0)
        passes = 1;
    if (passes > 1)
        show_done = 1;
    for (k = 0; k < units * passes; k++) {
        unsigned u = k % units;
        int id = session_decode(&s, v, clip + start[u], length[u], &t, &rc);

        if (id == -1) {
            printf("dce_unit=n:%u not_sent bytes:%lu\n", k, (unsigned long)length[u]);
            errors++;
            break;
        }
        input_bytes += (unsigned)length[u];
        total_ms += t;
        if (t > max_ms)
            max_ms = t;
        if (first_ms < 0)
            first_ms = t;
        if (rc != IVIDDEC3_EOK || s.out_args->extendedError != 0)
            errors++;
        if (id == -2) {
            printf("dce_process=fatal n:%u rc:%d ext:0x%x consumed:%d ms:%ld\n", k, (int)rc,
                   (unsigned)s.out_args->extendedError, (int)s.out_args->bytesConsumed, t);
            fatal++;
            break;
        }
        if (id > 0) {
            const IVIDEO2_BufDesc *d = &s.out_args->displayBufs.bufDesc[0];

            report_frame(v, &s, k, id, t, s.out_args->extendedError, &printed);
            if (show.open)
                show_frame(s.pool[id - 1].luma, s.pool[id - 1].chroma, s.luma_bytes,
                           s.chroma_bytes, s.tiler2d ? s.pitch_y : d->imagePitch[0],
                           s.tiler2d ? s.pitch_uv : d->imagePitch[0],
                           d->activeFrameRegion.topLeft.x - v->shift,
                           d->activeFrameRegion.topLeft.y);
            shown++;
        } else if (printed < DCE_FRAMES_PRINTED) {
            printed++;
            printf("dce_frame=n:%u none rc:%d ext:0x%x consumed:%d ms:%ld\n", k, (int)rc,
                   (unsigned)s.out_args->extendedError, (int)s.out_args->bytesConsumed, t);
        }
    }
    show_close();
    printf("dce_summary=variant:%s units:%u input_bytes:%u shown:%u errors:%u fatal:%u "
           "first_ms:%ld max_ms:%ld total_ms:%ld\n",
           v->name, units * passes, input_bytes, shown, errors, fatal, first_ms, max_ms, total_ms);
    result = (int)shown;
done:
    show_close();
    session_end(&s);
    return result;
}

/* Revision 38: the player (--play PORT). It connects to the probe's
 * player port on 127.0.0.1 (retrying while the probe starts), opens the
 * decoder (TILER 1D) and a window placed where the SyncPlay - CarPlay app
 * says its picture is, hidden until the app says it is in front, and
 * letting touches through to the app (SCREEN_SENSITIVITY_NEVER). Each 'F'
 * record is decoded and shown at once; 'V' records move, show or hide the
 * window; with no 'V' for PLAY_VIEW_MS the window hides itself (the app
 * sends one a second while it is in front). It stops when the probe
 * closes the connection, after PLAY_MAX_S, or on SIGALRM. */
/* Revision 58: 5 s without the app's heartbeat (2.5 s before). The app
 * still hides the picture at once when it leaves the screen (camera, Ford
 * screens); the timeout only covers an app that stopped. */
enum { PLAY_MAX_S = 200, PLAY_CONNECT_S = 150, PLAY_VIEW_MS = 5000, PLAY_RECORD_MAX = 1024 * 1024,
       PLAY_STATS_MS = 10000 };

static int play_connect(int port)
{
    long deadline = now_ms() + PLAY_CONNECT_S * 1000L;
    struct sockaddr_in address;
    unsigned tries = 0;

    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    while (play_always || now_ms() < deadline) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);

        tries++;
        if (fd >= 0 && connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0) {
            printf("player=connected port:%d tries:%u\n", port, tries);
            return fd;
        }
        if (fd >= 0)
            close(fd);
        {
            struct timespec ts = { 0, 500000000L };

            nanosleep(&ts, NULL);
        }
    }
    printf("player=no_probe port:%d tries:%u\n", port, tries);
    return -1;
}

static void play_view(const uint8_t *p, long now, long *last_view)
{
    int v[5], i;

    for (i = 0; i < 5; i++)
        v[i] = (int)(((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) |
                     ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3]);
    if (v[0])
        *last_view = now;
    show_view(v[0], v[1], v[2], v[3], v[4]);
}

/* Revision 46: one contact to the probe ('T', down, x, y big-endian). */
static void play_send_touch(int fd, int down, int x, int y)
{
    uint8_t r[6];

    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (x > DCE_WIDTH - 1)
        x = DCE_WIDTH - 1;
    if (y > DCE_HEIGHT - 1)
        y = DCE_HEIGHT - 1;
    r[0] = 'T';
    r[1] = (uint8_t)(down ? 1 : 0);
    r[2] = (uint8_t)(x >> 8);
    r[3] = (uint8_t)x;
    r[4] = (uint8_t)(y >> 8);
    r[5] = (uint8_t)y;
    (void)send(fd, r, sizeof(r), 0);
}

static struct {
    screen_event_t ev;
    int down, corner;
    long corner_since;
    unsigned touches, moves, releases, pointers, others, dismissals;
} input;

/* Every event Screen has for us; touches go to the probe. */
static void play_events(int fd, long now)
{
    int guard;

    if (!play_fullscreen || input.ev == NULL)
        return;
    for (guard = 0; guard < 64 && scr.get_event(show.ctx, input.ev, 0) == 0; guard++) {
        int type = SCREEN_EVENT_NONE, pos[2] = { 0, 0 }, buttons = 0, down = -1;

        if (scr.get_event_property_iv(input.ev, SCREEN_PROPERTY_TYPE, &type) != 0 ||
            type == SCREEN_EVENT_NONE)
            break;
        (void)scr.get_event_property_iv(input.ev, SCREEN_PROPERTY_SOURCE_POSITION, pos);
        if (type == SCREEN_EVENT_MTOUCH_TOUCH) {
            input.touches++;
            down = 1;
        } else if (type == SCREEN_EVENT_MTOUCH_MOVE) {
            input.moves++;
            down = 1;
        } else if (type == SCREEN_EVENT_MTOUCH_RELEASE) {
            input.releases++;
            down = 0;
        } else if (type == SCREEN_EVENT_POINTER) {
            input.pointers++;
            (void)scr.get_event_property_iv(input.ev, SCREEN_PROPERTY_BUTTONS, &buttons);
            if (buttons & 1)
                down = 1;
            else if (input.down)
                down = 0;
        } else {
            input.others++;
            if (input.others <= 4)
                printf("player_event=other type:%d\n", type);
        }
        if (down < 0 || !show.visible)
            continue;
        play_send_touch(fd, down, pos[0], pos[1]);
        if (down && pos[0] < 80 && pos[1] < 80) {
            if (!input.corner) {
                input.corner = 1;
                input.corner_since = now;
            }
        } else {
            input.corner = 0;
        }
        input.down = down;
    }
    /* Held in the corner: lift the finger for the iPhone and step aside. */
    if (input.down && input.corner && show.visible && now - input.corner_since >= 1500) {
        play_send_touch(fd, 0, 0, 0);
        input.down = input.corner = 0;
        input.dismissals++;
        play_dismissed = 1;
        show_view(0, 0, 0, 0, 0);
        printf("player_view=dismissed\n");
    }
}

static void play_audio(const uint8_t *p, size_t size);
static void play_audio_summary(void);

static int play(int port)
{
    static const struct variant tiler2d = { "tiler2d", DCE_MEM_TILER_1D, XDM_MEMTYPE_TILEDPAGE, 1, 0 };
    static const struct variant tiler1d = { "tiler1d", DCE_MEM_TILER_1D, XDM_MEMTYPE_TILEDPAGE, 0,
                                            DCE_TILER1D_SHIFT };
    const struct variant *v = &tiler2d;
    unsigned variant_frames = 0, variant_fatal = 0;
    static uint8_t buffer[PLAY_RECORD_MAX + 64];
    struct session s;
    size_t have = 0;
    long started = now_ms(), last_view = 0, last_stats = now_ms(), t, decode_ms = 0, max_ms = 0;
    unsigned frames = 0, shown = 0, errors = 0, fatal = 0, views = 0;
    const char *why = "time";
    int fd, result = 1;
    XDAS_Int32 rc;

    fd = play_connect(port);
    if (fd < 0)
        return 1;
    memset(&s, 0, sizeof(s));
    layout.player = 1;
    /* Revision 39: TILER 2D picture buffers first (clean edges), TILER 1D
     * (r38) if they cannot be made or the codec refuses them. */
    if (session_open(&s, v) != 0) {
        session_end(&s);
        memset(&s, 0, sizeof(s));
        v = &tiler1d;
        if (session_open(&s, v) != 0) {
            why = "setup_failed";
            goto done;
        }
    }
    printf("player_variant=%s\n", v->name);
    if (play_fullscreen)
        layout.x = layout.y = 0, layout.w = DCE_WIDTH, layout.h = DCE_HEIGHT;
    if (show_open() != 0) {
        why = "setup_failed";
        goto done;
    }
    if (play_fullscreen && scr.create_event(&input.ev) != 0) {
        input.ev = NULL;
        play_fullscreen = 0;
        printf("player_fullscreen=off reason:event_failed\n");
    }
    printf("player_mode=fullscreen:%d always_on:%d\n", play_fullscreen, play_always);
    /* Revision 49: r48's drive run showed Screen gives this window no touch
     * on the APIM (only property events, type 2); the touches reach the
     * SyncPlay - CarPlay app under it. The window lets them through again,
     * and this file tells the app the picture is full screen, so it maps a
     * touch by its place on the screen. */
    if (play_fullscreen) {
        FILE *f = fopen(SYNCPLAY_FULLSCREEN_FILE, "w");

        if (f != NULL) {
            fputs("1\n", f);
            fclose(f);
        }
    }
    result = 0;
    while (play_always || now_ms() - started < PLAY_MAX_S * 1000L) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        ssize_t got;
        long now;

        if (poll(&pfd, 1, play_fullscreen ? 10 : 100) < 0 && errno != EINTR) {
            why = "poll_failed";
            break;
        }
        now = now_ms();
        play_events(fd, now);
        if (show.visible && now - last_view > PLAY_VIEW_MS) {
            show_view(0, 0, 0, 0, 0);
            printf("player_view=hidden reason:no_heartbeat t_ms=%ld\n", now - started);
        }
        if (now - last_stats >= PLAY_STATS_MS) {
            last_stats = now;
            printf("player_stats=t_ms:%ld frames:%u shown:%u posted:%u errors:%u fatal:%u "
                   "avg_decode_ms:%ld max_decode_ms:%ld visible:%d\n",
                   now - started, frames, shown, show.posted, errors, fatal,
                   frames ? decode_ms / (long)frames : 0, max_ms, show.visible);
        }
        if (!(pfd.revents & (POLLIN | POLLHUP | POLLERR)))
            continue;
        got = recv(fd, buffer + have, sizeof(buffer) - have, 0);
        if (got == 0) {
            why = "probe_closed";
            break;
        }
        if (got < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            why = "recv_failed";
            break;
        }
        have += (size_t)got;
        for (;;) {
            uint32_t length;
            uint8_t type;

            if (have < 8)
                break;
            if (buffer[0] != 'S' || buffer[1] != 'P') {
                why = "bad_record";
                goto done;
            }
            type = buffer[2];
            length = ((uint32_t)buffer[4] << 24) | ((uint32_t)buffer[5] << 16) |
                     ((uint32_t)buffer[6] << 8) | buffer[7];
            if (length > PLAY_RECORD_MAX) {
                why = "record_too_large";
                goto done;
            }
            if (have < 8 + length)
                break;
            if (type == 'F') {
                int id = session_decode(&s, v, buffer + 8, length, &t, &rc);

                frames++;
                variant_frames++;
                if (id == -2)
                    variant_fatal++;
                /* The codec refusing the 2D buffers: reopen with 1D ones and
                 * ask the probe for a key frame. */
                if (v->tiler2d && variant_frames <= 5 && variant_fatal >= 3) {
                    session_end(&s);
                    memset(&s, 0, sizeof(s));
                    v = &tiler1d;
                    variant_frames = variant_fatal = 0;
                    if (session_open(&s, v) != 0) {
                        why = "fallback_failed";
                        goto done;
                    }
                    printf("player_variant=tiler1d reason:tiler2d_refused\n");
                    (void)send(fd, "K", 1, 0);
                    fatal++;
                    id = 0;
                }
                decode_ms += t;
                if (t > max_ms)
                    max_ms = t;
                if (rc != IVIDDEC3_EOK || s.out_args->extendedError != 0)
                    errors++;
                if (frames == 1)
                    printf("player_first_frame=bytes:%u id:%d rc:%d ext:0x%x ms:%ld t_ms=%ld\n",
                           (unsigned)length, id, (int)rc, (unsigned)s.out_args->extendedError, t,
                           now_ms() - started);
                if (id == -2) {
                    fatal++;
                    if (fatal <= 5)
                        printf("player_decode=fatal n:%u rc:%d ext:0x%x\n", frames, (int)rc,
                               (unsigned)s.out_args->extendedError);
                } else if (id > 0) {
                    const IVIDEO2_BufDesc *d = &s.out_args->displayBufs.bufDesc[0];

                    shown++;
                    if (show.visible)
                        show_frame(s.pool[id - 1].luma, s.pool[id - 1].chroma, s.luma_bytes,
                                   s.chroma_bytes, s.tiler2d ? s.pitch_y : d->imagePitch[0],
                                   s.tiler2d ? s.pitch_uv : d->imagePitch[0],
                                   d->activeFrameRegion.topLeft.x - v->shift,
                                   d->activeFrameRegion.topLeft.y);
                }
            } else if (type == 'A') {
                play_audio(buffer + 8, length);
            } else if (type == 'V' && length == 20) {
                views++;
                play_view(buffer + 8, now_ms(), &last_view);
                if (views == 1)
                    printf("player_view=first t_ms=%ld\n", now_ms() - started);
            }
            memmove(buffer, buffer + 8 + length, have - 8 - length);
            have -= 8 + length;
        }
    }
done:
    printf("player_summary=reason:%s frames:%u shown:%u posted:%u errors:%u fatal:%u views:%u "
           "avg_decode_ms:%ld max_decode_ms:%ld seconds:%ld\n",
           why, frames, shown, show.posted, errors, fatal, views,
           frames ? decode_ms / (long)frames : 0, max_ms, (now_ms() - started) / 1000L);
    play_audio_summary();
    if (play_fullscreen)
        printf("player_input=touches:%u moves:%u releases:%u pointers:%u others:%u dismissals:%u\n",
               input.touches, input.moves, input.releases, input.pointers, input.others,
               input.dismissals);
    if (play_fullscreen)
        (void)remove(SYNCPLAY_FULLSCREEN_FILE);
    if (input.ev != NULL)
        scr.destroy_event(input.ev);
    input.ev = NULL;
    show_close();
    session_end(&s);
    close(fd);
    return result;
}

/* Revision 41: a sound test (--tone). The iPhone's CarPlay audio will
 * need a way out through the APIM's io-audio. r41 and r42 played one quiet
 * beep on the preferred device (card 0 device 1) and the owner heard
 * nothing. Revision 43 tries every playback device in turn instead: try N
 * (card C, device D, N = 2C + D + 1) plays N short beeps, so the owner can
 * say which one reaches the speakers by counting. The beeps are louder
 * (peak about -15 dBFS), 660 Hz, 180 ms each with 10 ms fades, 220 ms
 * apart, and a second of silence separates the tries. Playback starts as
 * soon as data arrives (r41 waited for a full queue). Each device is
 * opened, written and closed before the next; a device another program
 * holds is reported and skipped. libasound is loaded with dlopen (no
 * link-time dependency) and the program stops itself after 30 s. */
#ifdef SYNCPLAY_SDK_ASOUND
#include <sys/asoundlib.h>
#else
#include "asound-api.h"
#endif
#ifndef SYNCPLAY_ASOUND_LIBRARY
#define SYNCPLAY_ASOUND_LIBRARY "libasound.so.2"
#endif
#ifndef SYNCPLAY_TONE_GAP_MS
#define SYNCPLAY_TONE_GAP_MS 1000
#endif

enum {
    TONE_RATE = 48000,
    TONE_VOICES = 2,
    TONE_ON = TONE_RATE * 180 / 1000,
    TONE_BEEP = TONE_RATE * 400 / 1000, /* 180 ms of tone, 220 ms of silence */
    TONE_FADE = TONE_RATE / 100,
    TONE_PEAK = 6000,
    TONE_FRAG = 4096,
    TONE_CARDS = 4,
    TONE_DEVICES = 2,
    TONE_SYMBOLS = 11
};

struct asound_api {
    int (*cards)(void);
    int (*card_get_name)(int, char *, size_t);
    int (*open_preferred)(snd_pcm_t **, int *, int *, int);
    int (*open)(snd_pcm_t **, int, int, int);
    int (*close)(snd_pcm_t *);
    int (*params)(snd_pcm_t *, snd_pcm_channel_params_t *);
    int (*setup)(snd_pcm_t *, snd_pcm_channel_setup_t *);
    int (*status)(snd_pcm_t *, snd_pcm_channel_status_t *);
    int (*prepare)(snd_pcm_t *, int);
    int (*flush)(snd_pcm_t *, int);
    ssize_t (*write)(snd_pcm_t *, const void *, size_t);
};

static int tone_symbol(void *lib, const char *name, void *slot, unsigned *missing)
{
    void *symbol = dlsym(lib, name);

    if (symbol == NULL) {
        printf("tone_symbol=missing name:%s\n", name);
        (*missing)++;
        return -1;
    }
    memcpy(slot, &symbol, sizeof(symbol));
    return 0;
}

static void tone_clean(char *text)
{
    for (; *text; text++) {
        char c = *text;

        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == ' ' || c == '_' || c == '.' || c == '-'))
            *text = '_';
    }
}

/* One beep and its silence, 16-bit little-endian stereo: a sine from a
 * rotation (no libm), its level ramped up and down over 10 ms. */
static int16_t *tone_samples(int *peak)
{
    static const double c = 0.9962703764929413, s = 0.08628636579792337; /* 660 Hz at 48 kHz */
    int16_t *pcm = calloc((size_t)TONE_BEEP * TONE_VOICES, sizeof(int16_t));
    double x = 1.0, y = 0.0;
    int i;

    *peak = 0;
    if (pcm == NULL)
        return NULL;
    for (i = 0; i < TONE_ON; i++) {
        double gain = 1.0, nx;
        int v;

        if (i < TONE_FADE)
            gain = (double)i / TONE_FADE;
        else if (i >= TONE_ON - TONE_FADE)
            gain = (double)(TONE_ON - 1 - i) / TONE_FADE;
        v = (int)(y * gain * TONE_PEAK);
        if (v > TONE_PEAK)
            v = TONE_PEAK;
        if (v < -TONE_PEAK)
            v = -TONE_PEAK;
        if (abs(v) > *peak)
            *peak = abs(v);
        pcm[2 * i] = (int16_t)v;
        pcm[2 * i + 1] = (int16_t)v;
        nx = x * c - y * s;
        y = x * s + y * c;
        x = nx;
    }
    return pcm;
}

/* Try N: open card/device, set 48 kHz stereo, write N beeps, play them out,
 * close. One report line per try. Returns 1 when every beep was written. */
static int tone_try(struct asound_api *snd, int n, int card, int device, const int16_t *beep,
                    long started)
{
    snd_pcm_channel_params_t params;
    snd_pcm_channel_setup_t setup;
    snd_pcm_channel_status_t status;
    snd_pcm_t *pcm = NULL;
    size_t one = (size_t)TONE_BEEP * TONE_VOICES * sizeof(int16_t);
    size_t total = one * (size_t)n, offset = 0;
    unsigned short_writes = 0, underruns = 0, failed_writes = 0;
    long t = now_ms();
    int rc;

    rc = snd->open(&pcm, card, device, SND_PCM_OPEN_PLAYBACK);
    if (rc != 0 || pcm == NULL) {
        printf("tone_try=%d card:%d device:%d open:failed rc:%d t_ms:%ld\n", n, card, device, rc,
               t - started);
        return 0;
    }
    memset(&params, 0, sizeof(params));
    params.channel = SND_PCM_CHANNEL_PLAYBACK;
    params.mode = SND_PCM_MODE_BLOCK;
    params.start_mode = SND_PCM_START_DATA;
    params.stop_mode = SND_PCM_STOP_STOP;
    params.format.interleave = 1;
    params.format.format = SND_PCM_SFMT_S16_LE;
    params.format.rate = TONE_RATE;
    params.format.voices = TONE_VOICES;
    params.buf.block.frag_size = TONE_FRAG;
    params.buf.block.frags_min = 1;
    params.buf.block.frags_max = 8;
    rc = snd->params(pcm, &params);
    if (rc < 0) {
        printf("tone_try=%d card:%d device:%d open:ok params:failed rc:%d why:%u t_ms:%ld\n", n,
               card, device, rc, (unsigned)params.why_failed, t - started);
        snd->close(pcm);
        return 0;
    }
    memset(&setup, 0, sizeof(setup));
    setup.channel = SND_PCM_CHANNEL_PLAYBACK;
    setup.mode = SND_PCM_MODE_BLOCK;
    if (snd->setup(pcm, &setup) != 0)
        memset(&setup, 0, sizeof(setup));
    rc = snd->prepare(pcm, SND_PCM_CHANNEL_PLAYBACK);
    while (rc == 0 && offset < total) {
        size_t at = offset % one, chunk = one - at < TONE_FRAG ? one - at : TONE_FRAG;
        ssize_t written = snd->write(pcm, (const unsigned char *)beep + at, chunk);

        if (written > 0)
            offset += (size_t)written;
        if (written == (ssize_t)chunk)
            continue;
        short_writes++;
        memset(&status, 0, sizeof(status));
        status.channel = SND_PCM_CHANNEL_PLAYBACK;
        if (snd->status(pcm, &status) < 0 ||
            (status.status != SND_PCM_STATUS_READY && status.status != SND_PCM_STATUS_UNDERRUN) ||
            ++failed_writes > 20)
            break;
        if (status.status == SND_PCM_STATUS_UNDERRUN)
            underruns++;
        if (snd->prepare(pcm, SND_PCM_CHANNEL_PLAYBACK) != 0)
            break;
    }
    {
        int flushed = rc == 0 ? snd->flush(pcm, SND_PCM_CHANNEL_PLAYBACK) : -1;
        int closed = snd->close(pcm);

        printf("tone_try=%d card:%d device:%d open:ok rate:%d voices:%d frag:%d frags:%d "
               "prepare:%d bytes:%lu of:%lu short_writes:%u underruns:%u flush:%d close:%d "
               "t_ms:%ld ms:%ld\n",
               n, card, device, (int)setup.format.rate, (int)setup.format.voices,
               (int)setup.buf.block.frag_size, (int)setup.buf.block.frags, rc,
               (unsigned long)offset, (unsigned long)total, short_writes, underruns, flushed,
               closed, t - started, now_ms() - t);
    }
    return offset == total;
}

static int tone(void)
{
    struct asound_api snd;
    snd_pcm_t *pcm = NULL;
    unsigned missing = 0;
    long started = now_ms();
    int16_t *beep;
    int cards, card = -1, device = -1, rc, i, peak, tries = 0, played = 0;
    void *lib;

    printf("tone=started rate:%d voices:%d beep_ms:180 every_ms:400 frequency:660 sweep:1\n",
           TONE_RATE, TONE_VOICES);
    lib = dlopen(SYNCPLAY_ASOUND_LIBRARY, RTLD_NOW | RTLD_LOCAL);
    if (lib == NULL) {
        printf("tone_library=missing\ntone=stopped\n");
        return 1;
    }
    memset(&snd, 0, sizeof(snd));
    tone_symbol(lib, "snd_cards", &snd.cards, &missing);
    tone_symbol(lib, "snd_card_get_name", &snd.card_get_name, &missing);
    tone_symbol(lib, "snd_pcm_open_preferred", &snd.open_preferred, &missing);
    tone_symbol(lib, "snd_pcm_open", &snd.open, &missing);
    tone_symbol(lib, "snd_pcm_close", &snd.close, &missing);
    tone_symbol(lib, "snd_pcm_plugin_params", &snd.params, &missing);
    tone_symbol(lib, "snd_pcm_plugin_setup", &snd.setup, &missing);
    tone_symbol(lib, "snd_pcm_plugin_status", &snd.status, &missing);
    tone_symbol(lib, "snd_pcm_plugin_prepare", &snd.prepare, &missing);
    tone_symbol(lib, "snd_pcm_plugin_flush", &snd.flush, &missing);
    tone_symbol(lib, "snd_pcm_plugin_write", &snd.write, &missing);
    printf("tone_library=loaded symbols:%u missing:%u\n", TONE_SYMBOLS - missing, missing);
    if (missing != 0) {
        dlclose(lib);
        printf("tone=stopped\n");
        return 1;
    }

    cards = snd.cards();
    printf("tone_cards=%d\n", cards);
    for (i = 0; i < cards && i < 8; i++) {
        char name[48];

        memset(name, 0, sizeof(name));
        if (snd.card_get_name(i, name, sizeof(name) - 1) == 0) {
            tone_clean(name);
            printf("tone_card=%d name:%.40s\n", i, name);
        }
    }
    /* Which device QNX would pick, for the record; closed at once. */
    rc = snd.open_preferred(&pcm, &card, &device, SND_PCM_OPEN_PLAYBACK);
    if (rc == 0 && pcm != NULL) {
        printf("tone_preferred=card:%d device:%d\n", card, device);
        snd.close(pcm);
    } else {
        printf("tone_preferred=none rc:%d\n", rc);
    }

    beep = tone_samples(&peak);
    if (beep == NULL) {
        dlclose(lib);
        printf("tone=stopped\n");
        return 1;
    }
    printf("tone_beep=peak:%d\n", peak);
    for (card = 0; card < cards && card < TONE_CARDS; card++) {
        for (device = 0; device < TONE_DEVICES; device++) {
            int n = card * TONE_DEVICES + device + 1;

            if (tries > 0) {
                struct timespec gap = { SYNCPLAY_TONE_GAP_MS / 1000,
                                        (SYNCPLAY_TONE_GAP_MS % 1000) * 1000000L };

                nanosleep(&gap, NULL);
            }
            tries++;
            played += tone_try(&snd, n, card, device, beep, started);
        }
    }
    free(beep);
    dlclose(lib);
    printf("tone=%s tries:%d played:%d ms:%ld\n", played > 0 ? "played" : "silent", tries, played,
           now_ms() - started);
    return played > 0 ? 0 : 1;
}

/* Revision 64: CarPlay audio. The probe hands over 'A' records (stream
 * slot, channels, rate as 32-bit big-endian, then 16-bit little-endian
 * interleaved PCM). Each slot has a FIFO of 48 kHz stereo frames (mono is
 * doubled; other rates are counted and dropped: the probe offers 48 kHz
 * only). A thread mixes the FIFOs one fragment at a time and writes them
 * to the ALSA device the r41-r45 tone sweep heard in the car (card 1,
 * device 1; SYNCPLAY_AUDIO_CARD and SYNCPLAY_AUDIO_DEVICE override it).
 * Playback starts once 60 ms are queued, and the device is closed after
 * 2 s of silence so Ford gets it back. */
#include <pthread.h>

enum {
    MIX_RATE = 48000,
    MIX_SLOTS = 4,
    MIX_FIFO = MIX_RATE / 2,        /* 500 ms a slot */
    MIX_FRAG_FRAMES = 1024,         /* 4096 bytes, as the tone test */
    MIX_PREFILL = MIX_RATE * 60 / 1000,
    MIX_IDLE_FRAGS = MIX_RATE * 2 / MIX_FRAG_FRAMES
};

static struct {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    int started, card, device, open_rc, opened, symbols;
    int16_t fifo[MIX_SLOTS][MIX_FIFO * 2];
    unsigned head[MIX_SLOTS], count[MIX_SLOTS];
    unsigned long records, in_frames, out_frames, dropped_frames, wrong_rate, short_writes,
        underruns, opens, silent_frags;
} mix = { .lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER };

static unsigned mix_queued(void)
{
    unsigned s, most = 0;

    for (s = 0; s < MIX_SLOTS; s++)
        if (mix.count[s] > most)
            most = mix.count[s];
    return most;
}

static int mix_load(struct asound_api *snd)
{
    void *lib = dlopen(SYNCPLAY_ASOUND_LIBRARY, RTLD_NOW | RTLD_LOCAL);
    unsigned missing = 0;

    if (lib == NULL)
        return -1;
    memset(snd, 0, sizeof(*snd));
    tone_symbol(lib, "snd_pcm_open", &snd->open, &missing);
    tone_symbol(lib, "snd_pcm_close", &snd->close, &missing);
    tone_symbol(lib, "snd_pcm_plugin_params", &snd->params, &missing);
    tone_symbol(lib, "snd_pcm_plugin_setup", &snd->setup, &missing);
    tone_symbol(lib, "snd_pcm_plugin_status", &snd->status, &missing);
    tone_symbol(lib, "snd_pcm_plugin_prepare", &snd->prepare, &missing);
    tone_symbol(lib, "snd_pcm_plugin_flush", &snd->flush, &missing);
    tone_symbol(lib, "snd_pcm_plugin_write", &snd->write, &missing);
    return missing == 0 ? 0 : -1;
}

static snd_pcm_t *mix_open(struct asound_api *snd)
{
    snd_pcm_channel_params_t params;
    snd_pcm_t *pcm = NULL;
    int rc = snd->open(&pcm, mix.card, mix.device, SND_PCM_OPEN_PLAYBACK);

    mix.open_rc = rc;
    if (rc != 0 || pcm == NULL)
        return NULL;
    memset(&params, 0, sizeof(params));
    params.channel = SND_PCM_CHANNEL_PLAYBACK;
    params.mode = SND_PCM_MODE_BLOCK;
    params.start_mode = SND_PCM_START_DATA;
    params.stop_mode = SND_PCM_STOP_STOP;
    params.format.interleave = 1;
    params.format.format = SND_PCM_SFMT_S16_LE;
    params.format.rate = MIX_RATE;
    params.format.voices = 2;
    params.buf.block.frag_size = MIX_FRAG_FRAMES * 4;
    params.buf.block.frags_min = 1;
    params.buf.block.frags_max = 4;
    if (snd->params(pcm, &params) < 0 || snd->prepare(pcm, SND_PCM_CHANNEL_PLAYBACK) != 0) {
        mix.open_rc = -2;
        snd->close(pcm);
        return NULL;
    }
    mix.opens++;
    return pcm;
}

static void *mix_thread(void *unused)
{
    static int16_t out[MIX_FRAG_FRAMES * 2];
    static int32_t sum[MIX_FRAG_FRAMES * 2];
    struct asound_api snd;
    snd_pcm_t *pcm = NULL;
    unsigned idle = 0;

    (void)unused;
    if (mix_load(&snd) != 0) {
        pthread_mutex_lock(&mix.lock);
        mix.symbols = -1;
        pthread_mutex_unlock(&mix.lock);
        return NULL;
    }
    for (;;) {
        unsigned s, i, any = 0;
        ssize_t written;

        pthread_mutex_lock(&mix.lock);
        if (pcm == NULL)
            while (mix_queued() < MIX_PREFILL)
                pthread_cond_wait(&mix.ready, &mix.lock);
        memset(sum, 0, sizeof(sum));
        for (s = 0; s < MIX_SLOTS; s++) {
            unsigned take = mix.count[s] < MIX_FRAG_FRAMES ? mix.count[s] : MIX_FRAG_FRAMES;

            for (i = 0; i < take; i++) {
                unsigned at = (mix.head[s] + i) % MIX_FIFO;

                sum[2 * i] += mix.fifo[s][2 * at];
                sum[2 * i + 1] += mix.fifo[s][2 * at + 1];
            }
            mix.head[s] = (mix.head[s] + take) % MIX_FIFO;
            mix.count[s] -= take;
            any += take;
        }
        pthread_mutex_unlock(&mix.lock);
        if (any == 0) {
            if (pcm != NULL && ++idle >= MIX_IDLE_FRAGS) {
                (void)snd.flush(pcm, SND_PCM_CHANNEL_PLAYBACK);
                snd.close(pcm);
                pcm = NULL;
                pthread_mutex_lock(&mix.lock);
                mix.opened = 0;
                pthread_mutex_unlock(&mix.lock);
                continue;
            }
            mix.silent_frags++;
        } else {
            idle = 0;
        }
        if (pcm == NULL) {
            pcm = mix_open(&snd);
            pthread_mutex_lock(&mix.lock);
            mix.opened = pcm != NULL;
            pthread_mutex_unlock(&mix.lock);
            if (pcm == NULL) {
                struct timespec wait = { 1, 0 };

                nanosleep(&wait, NULL); /* the device is busy: try again later */
                continue;
            }
        }
        for (i = 0; i < MIX_FRAG_FRAMES * 2; i++)
            out[i] = (int16_t)(sum[i] > 32767 ? 32767 : sum[i] < -32768 ? -32768 : sum[i]);
        written = snd.write(pcm, out, sizeof(out));
        if (written != (ssize_t)sizeof(out)) {
            snd_pcm_channel_status_t status;

            mix.short_writes++;
            memset(&status, 0, sizeof(status));
            status.channel = SND_PCM_CHANNEL_PLAYBACK;
            if (snd.status(pcm, &status) == 0 && status.status == SND_PCM_STATUS_UNDERRUN)
                mix.underruns++;
            (void)snd.prepare(pcm, SND_PCM_CHANNEL_PLAYBACK);
        } else {
            mix.out_frames += MIX_FRAG_FRAMES;
        }
    }
    return NULL;
}

static void play_audio(const uint8_t *p, size_t size)
{
    unsigned slot, channels, rate, frames, i;

    if (size < 6)
        return;
    slot = p[0];
    channels = p[1];
    rate = ((unsigned)p[2] << 24) | ((unsigned)p[3] << 16) | ((unsigned)p[4] << 8) | p[5];
    if (slot >= MIX_SLOTS || (channels != 1 && channels != 2))
        return;
    frames = (unsigned)((size - 6) / (2 * channels));
    pthread_mutex_lock(&mix.lock);
    mix.records++;
    if (rate != MIX_RATE) {
        mix.wrong_rate++;
        pthread_mutex_unlock(&mix.lock);
        return;
    }
    if (!mix.started) {
        const char *c = getenv("SYNCPLAY_AUDIO_CARD"), *d = getenv("SYNCPLAY_AUDIO_DEVICE");
        pthread_t thread;

        mix.card = c != NULL ? atoi(c) : 1;
        mix.device = d != NULL ? atoi(d) : 1;
        mix.started = pthread_create(&thread, NULL, mix_thread, NULL) == 0 ? 1 : -1;
        if (mix.started == 1)
            pthread_detach(thread);
        printf("player_audio=started card:%d device:%d thread:%s\n", mix.card, mix.device,
               mix.started == 1 ? "ok" : "failed");
    }
    for (i = 0; i < frames; i++) {
        const uint8_t *f = p + 6 + (size_t)i * 2 * channels;
        int16_t left = (int16_t)(f[0] | (f[1] << 8));
        int16_t right = channels == 2 ? (int16_t)(f[2] | (f[3] << 8)) : left;
        unsigned at;

        if (mix.count[slot] == MIX_FIFO) {
            mix.head[slot] = (mix.head[slot] + 1) % MIX_FIFO;
            mix.count[slot]--;
            mix.dropped_frames++;
        }
        at = (mix.head[slot] + mix.count[slot]) % MIX_FIFO;
        mix.fifo[slot][2 * at] = left;
        mix.fifo[slot][2 * at + 1] = right;
        mix.count[slot]++;
    }
    mix.in_frames += frames;
    pthread_cond_signal(&mix.ready);
    pthread_mutex_unlock(&mix.lock);
}

static void play_audio_summary(void)
{
    pthread_mutex_lock(&mix.lock);
    if (mix.records > 0)
        printf("player_audio_summary=records:%lu in_frames:%lu out_frames:%lu dropped:%lu "
               "wrong_rate:%lu card:%d device:%d open_rc:%d opens:%lu opened:%d symbols:%d "
               "short_writes:%lu underruns:%lu silent_frags:%lu\n",
               mix.records, mix.in_frames, mix.out_frames, mix.dropped_frames, mix.wrong_rate,
               mix.card, mix.device, mix.open_rc, mix.opens, mix.opened, mix.symbols,
               mix.short_writes, mix.underruns, mix.silent_frags);
    pthread_mutex_unlock(&mix.lock);
}

int main(int argc, char **argv)
{
    static const struct variant variants[] = {
        { "tiler2d", DCE_MEM_TILER_1D, XDM_MEMTYPE_TILEDPAGE, 1, 0 },
        { "tiler1d", DCE_MEM_TILER_1D, XDM_MEMTYPE_TILEDPAGE, 0, DCE_TILER1D_SHIFT },
        { "shared", DCE_MEM_SHARED, XDM_MEMTYPE_RAW, 0, 0 }
    };
    static size_t start[DCE_MAX_UNITS], length[DCE_MAX_UNITS];
    uint8_t *clip;
    size_t size;
    unsigned units, i;
    FILE *f;
    int shown = -1;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGALRM, on_alarm);
    alarm(SYNCPLAY_DCE_SECONDS);
    printf("dce_test=started revision:64 seconds:%d\n", SYNCPLAY_DCE_SECONDS);
    if (argc == 2 && strcmp(argv[1], "--tone") == 0) {
        alarm(30);
        return tone();
    }
    if (argc == 3 && strcmp(argv[1], "--play") == 0) {
        int port = atoi(argv[2]);

        {
            const char *f = getenv("SYNCPLAY_FULLSCREEN"), *a = getenv("SYNCPLAY_ALWAYS_ON");

            play_fullscreen = f != NULL && strcmp(f, "1") == 0;
            play_always = a != NULL && strcmp(a, "1") == 0;
        }
        alarm(play_always ? 0 : PLAY_CONNECT_S + PLAY_MAX_S + 10);
        if (port <= 0 || port > 65535 || load_symbols() != 0) {
            printf("player=stopped\n");
            return 1;
        }
        return play(port);
    }
    if (argc >= 2 && strcmp(argv[1], "--show") == 0) {
        show_wanted = 1;
        argc--;
        argv++;
    }
    if (argc != 2 && argc != 3) {
        printf("dce_test=usage\n");
        return 2;
    }
    clip = malloc(DCE_CLIP_MAX);
    f = fopen(argv[1], "rb");
    if (clip == NULL || f == NULL) {
        printf("dce_clip=unreadable errno:%d\n", errno);
        free(clip);
        if (f != NULL)
            fclose(f);
        return 1;
    }
    size = fread(clip, 1, DCE_CLIP_MAX, f);
    fclose(f);
    if (argc == 3) {
        dump_dir = argv[2];
        if (mkdir(dump_dir, 0700) != 0 && errno != EEXIST) {
            printf("dce_dump=directory_failed errno:%d\n", errno);
            dump_dir = NULL;
        }
    }
    units = split_units(clip, size, start, length);
    printf("dce_clip=bytes:%lu units:%u\n", (unsigned long)size, units);
    if (units == 0 || load_symbols() != 0) {
        free(clip);
        printf("dce_test=stopped\n");
        return 1;
    }
    /* Revision 36: every attempt runs, to compare their pictures. */
    for (i = 0; i < sizeof(variants) / sizeof(variants[0]); i++) {
        int n = attempt(&variants[i], clip, start, length, units);

        if (n > shown)
            shown = n;
    }
    free(clip);
    printf("dce_test=%s shown:%d\n", shown > 0 ? "decoded" : "not_decoded", shown);
    return shown > 0 ? 0 : 1;
}
