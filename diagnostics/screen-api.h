/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The parts of QNX Screen (the APIM's /usr/lib/libscreen.so.1,
 * "Screen-service-PASA-syn3--QNX6.5.0-SP1") that SyncPlay calls, written
 * from QNX's public Screen documentation (screen.h synopsis, QNX 7.1:
 * property, pixel format, usage, context and transparency types, and the
 * function prototypes); QNX's header is not copied. The values are the
 * ones the documentation gives; the SYNC 3 Quake II port, built against a
 * QNX Screen header, runs on this APIM with the z-order, usage,
 * transparency, swap interval and ID string values used here. The
 * functions are looked up with dlsym.
 */
#ifndef SYNCPLAY_SCREEN_API_H
#define SYNCPLAY_SCREEN_API_H

typedef void *screen_context_t;
typedef void *screen_window_t;
typedef void *screen_buffer_t;
typedef void *screen_event_t;

enum {
    SCREEN_APPLICATION_CONTEXT = 0,
    SCREEN_WINDOW_MANAGER_CONTEXT = 1,

    SCREEN_PROPERTY_BUFFER_SIZE = 5,
    SCREEN_PROPERTY_FORMAT = 14,
    SCREEN_PROPERTY_ID_STRING = 20,
    SCREEN_PROPERTY_PLANAR_OFFSETS = 33,
    SCREEN_PROPERTY_POINTER = 34,
    SCREEN_PROPERTY_POSITION = 35,
    SCREEN_PROPERTY_RENDER_BUFFERS = 37,
    SCREEN_PROPERTY_SIZE = 40,
    SCREEN_PROPERTY_STRIDE = 44,
    SCREEN_PROPERTY_SWAP_INTERVAL = 45,
    SCREEN_PROPERTY_TRANSPARENCY = 46,
    SCREEN_PROPERTY_USAGE = 48,
    SCREEN_PROPERTY_VISIBLE = 51,
    SCREEN_PROPERTY_ZORDER = 54,
    SCREEN_PROPERTY_SENSITIVITY = 57,

    SCREEN_FORMAT_RGBX8888 = 9,
    SCREEN_FORMAT_NV12 = 12,

    SCREEN_USAGE_READ = 1 << 1,
    SCREEN_USAGE_WRITE = 1 << 2,
    SCREEN_USAGE_NATIVE = 1 << 3,

    SCREEN_TRANSPARENCY_NONE = 4,

    SCREEN_SENSITIVITY_TEST = 0,
    SCREEN_SENSITIVITY_NEVER = 2,

    /* Revision 46: input events for the full-screen player (QNX Screen
     * documentation: event types and event properties). */
    SCREEN_PROPERTY_BUTTONS = 6,
    SCREEN_PROPERTY_SOURCE_POSITION = 41,
    SCREEN_PROPERTY_TYPE = 47,
    SCREEN_EVENT_NONE = 0,
    SCREEN_EVENT_POINTER = 6,
    SCREEN_EVENT_MTOUCH_TOUCH = 100,
    SCREEN_EVENT_MTOUCH_MOVE = 101,
    SCREEN_EVENT_MTOUCH_RELEASE = 102
};

struct screen_api {
    int (*create_context)(screen_context_t *ctx, int flags);
    int (*destroy_context)(screen_context_t ctx);
    int (*create_window)(screen_window_t *win, screen_context_t ctx);
    int (*destroy_window)(screen_window_t win);
    int (*set_window_property_iv)(screen_window_t win, int pname, const int *param);
    int (*set_window_property_cv)(screen_window_t win, int pname, int len, const char *param);
    int (*get_window_property_pv)(screen_window_t win, int pname, void **param);
    int (*create_window_buffers)(screen_window_t win, int count);
    int (*get_buffer_property_pv)(screen_buffer_t buf, int pname, void **param);
    int (*get_buffer_property_iv)(screen_buffer_t buf, int pname, int *param);
    int (*post_window)(screen_window_t win, screen_buffer_t buf, int count, const int *dirty,
                       int flags);
    int (*flush_context)(screen_context_t ctx, int flags);
    /* Revision 46, optional: without them the player keeps r38's window. */
    int (*create_event)(screen_event_t *ev);
    int (*destroy_event)(screen_event_t ev);
    int (*get_event)(screen_context_t ctx, screen_event_t ev, unsigned long long timeout);
    int (*get_event_property_iv)(screen_event_t ev, int pname, int *param);
};

#endif
