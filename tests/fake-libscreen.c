/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * A desktop stand-in for QNX's libscreen.so.1 (revision 37) for
 * tests/dce-test-fixture.sh: one context, windows with two buffers whose
 * format, size and usage must be set before the buffers are made, and a
 * count of posted pictures. FAKE_SCREEN_NO_NV12=1 refuses the NV12 format
 * (the program must fall back to RGBX). At screen_destroy_context it
 * reports to stderr the windows still open, the posts, and how many
 * posted buffers held a decoded picture (the fake decoder's visible rows
 * are never the padding value 16). Revision 38: position, size and
 * visibility may change after the buffers are made (the player moves and
 * hides its window), sensitivity is recorded, and screen_flush_context
 * exists; the report adds the last geometry, visibility changes and
 * whether the window let touches through.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "screen-api.h"

enum { STRIDE_NV12 = 832, STRIDE_RGBX = 3328 };

struct fake_window {
    int format, usage, size[2], buffer_size[2], zorder, made, position[2], visible, sensitivity;
    unsigned char *mem[2];
    int stride;
};

static int contexts, windows, posts, pictures, visibility_changes, never, last_geometry[4];
static struct fake_window *last;

int screen_create_context(screen_context_t *ctx, int flags)
{
    if (ctx == NULL || flags != SCREEN_WINDOW_MANAGER_CONTEXT)
        return -1;
    contexts++;
    *ctx = &contexts;
    return 0;
}

int screen_destroy_context(screen_context_t ctx)
{
    if (ctx != &contexts)
        return -1;
    contexts--;
    fprintf(stderr, "fake_screen=closed contexts:%d windows:%d posts:%d pictures:%d "
            "visibility_changes:%d touch_through:%d geometry:%d,%d,%d,%d\n", contexts, windows,
            posts, pictures, visibility_changes, never, last_geometry[0], last_geometry[1],
            last_geometry[2], last_geometry[3]);
    return 0;
}

int screen_flush_context(screen_context_t ctx, int flags)
{
    if (ctx != &contexts || flags != 0)
        return -1;
    return 0;
}

int screen_create_window(screen_window_t *win, screen_context_t ctx)
{
    struct fake_window *w;

    if (win == NULL || ctx != &contexts || (w = calloc(1, sizeof(*w))) == NULL)
        return -1;
    windows++;
    w->visible = 1;
    *win = w;
    return 0;
}

int screen_destroy_window(screen_window_t win)
{
    struct fake_window *w = win;

    if (w == NULL)
        return -1;
    free(w->mem[0]);
    free(w->mem[1]);
    free(w);
    windows--;
    return 0;
}

int screen_set_window_property_iv(screen_window_t win, int pname, const int *param)
{
    struct fake_window *w = win;
    const char *no_nv12 = getenv("FAKE_SCREEN_NO_NV12");

    if (w == NULL || param == NULL)
        return -1;
    switch (pname) {
    case SCREEN_PROPERTY_POSITION:
        w->position[0] = last_geometry[0] = param[0];
        w->position[1] = last_geometry[1] = param[1];
        return 0;
    case SCREEN_PROPERTY_SIZE:
        w->size[0] = last_geometry[2] = param[0];
        w->size[1] = last_geometry[3] = param[1];
        return 0;
    case SCREEN_PROPERTY_VISIBLE:
        if (w->made && (param[0] != 0) != w->visible)
            visibility_changes++;
        w->visible = param[0] != 0;
        return 0;
    case SCREEN_PROPERTY_SENSITIVITY:
        w->sensitivity = param[0];
        never = param[0] == SCREEN_SENSITIVITY_NEVER;
        return 0;
    }
    if (w->made)
        return -1;
    switch (pname) {
    case SCREEN_PROPERTY_FORMAT:
        if (param[0] == SCREEN_FORMAT_NV12 && no_nv12 != NULL && strcmp(no_nv12, "1") == 0)
            return -1;
        if (param[0] != SCREEN_FORMAT_NV12 && param[0] != SCREEN_FORMAT_RGBX8888)
            return -1;
        w->format = param[0];
        return 0;
    case SCREEN_PROPERTY_USAGE: w->usage = param[0]; return 0;
    case SCREEN_PROPERTY_BUFFER_SIZE: w->buffer_size[0] = param[0]; w->buffer_size[1] = param[1]; return 0;
    case SCREEN_PROPERTY_ZORDER: w->zorder = param[0]; return 0;
    case SCREEN_PROPERTY_TRANSPARENCY:
    case SCREEN_PROPERTY_SWAP_INTERVAL:
        return 0;
    }
    return -1;
}

int screen_set_window_property_cv(screen_window_t win, int pname, int len, const char *param)
{
    return win != NULL && pname == SCREEN_PROPERTY_ID_STRING && len > 0 && param != NULL ? 0 : -1;
}

int screen_create_window_buffers(screen_window_t win, int count)
{
    struct fake_window *w = win;
    size_t bytes;

    if (w == NULL || count != 2 || w->made || w->format == 0 || !(w->usage & SCREEN_USAGE_WRITE) ||
        w->buffer_size[0] != 800 || w->buffer_size[1] != 480)
        return -1;
    if (w->sensitivity == 0)
        never = 0;
    w->stride = w->format == SCREEN_FORMAT_NV12 ? STRIDE_NV12 : STRIDE_RGBX;
    bytes = (size_t)w->stride * 480 * (w->format == SCREEN_FORMAT_NV12 ? 3 : 2) / 2;
    w->mem[0] = calloc(1, bytes);
    w->mem[1] = calloc(1, bytes);
    if (w->mem[0] == NULL || w->mem[1] == NULL)
        return -1;
    w->made = 1;
    last = w;
    return 0;
}

int screen_get_window_property_pv(screen_window_t win, int pname, void **param)
{
    struct fake_window *w = win;

    if (w == NULL || !w->made || pname != SCREEN_PROPERTY_RENDER_BUFFERS)
        return -1;
    param[0] = &w->mem[0];
    param[1] = &w->mem[1];
    return 0;
}

int screen_get_buffer_property_pv(screen_buffer_t buf, int pname, void **param)
{
    if (buf == NULL || pname != SCREEN_PROPERTY_POINTER)
        return -1;
    *param = *(unsigned char **)buf;
    return 0;
}

int screen_get_buffer_property_iv(screen_buffer_t buf, int pname, int *param)
{
    if (buf == NULL || last == NULL)
        return -1;
    if (pname == SCREEN_PROPERTY_STRIDE) {
        *param = last->stride;
        return 0;
    }
    if (pname == SCREEN_PROPERTY_PLANAR_OFFSETS && last->format == SCREEN_FORMAT_NV12) {
        param[0] = 0;
        param[1] = last->stride * 480;
        param[2] = 0;
        return 0;
    }
    return -1;
}

int screen_post_window(screen_window_t win, screen_buffer_t buf, int count, const int *dirty, int flags)
{
    struct fake_window *w = win;
    const unsigned char *p;

    if (w == NULL || !w->made || buf == NULL || count != 1 || dirty == NULL || flags != 0 ||
        dirty[2] != 800 || dirty[3] != 480)
        return -1;
    p = *(unsigned char **)buf;
    posts++;
    if (w->format == SCREEN_FORMAT_NV12 ? (p[0] != 0 && p[0] != 16) : p[3] == 255)
        pictures++;
    return 0;
}
