/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The parts of TI's Distributed Codec Engine (libdce, IPC 3.x QNX build on
 * the SYNC 3 APIM: /usr/lib/libdce.so.1) that SyncPlay calls. The codec
 * structures come from TI's XDAIS headers (BSD, third_party/ti-xdais);
 * the base types they expect from xdc/std.h are defined here for 32-bit
 * ARM and x86-64 alike. The functions are looked up with dlsym, so the
 * program needs no libdce at link time and reports a missing symbol
 * instead of failing to start. Signatures follow TI's libdce.c and
 * memplugin.h (git.ti.com android-sdk/repo-libdce) and were checked
 * against the symbols the APIM's libdce.so.1 exports.
 */
#ifndef SYNCPLAY_DCE_API_H
#define SYNCPLAY_DCE_API_H

typedef void Void;
typedef int Int;
typedef unsigned int Uns;
typedef signed char Int8;
typedef unsigned char Uint8;
typedef short Int16;
typedef unsigned short Uint16;
typedef int Int32;
typedef unsigned int Uint32;

#include <ti/xdais/dm/ividdec3.h>

typedef void *Engine_Handle;
typedef int Engine_Error;
typedef void *VIDDEC3_Handle;

/* memplugin.h: MemRegion and the core a buffer is shared with. */
enum {
    DCE_MEM_TILER_1D = 0,
    DCE_MEM_TILER8_2D = 1,
    DCE_MEM_TILER16_2D = 2,
    DCE_MEM_CARVEOUT = 3,
    DCE_MEM_SHARED = 4,
    DCE_CORE_IPU = 0
};

struct dce_api {
    Engine_Handle (*Engine_open)(char *name, void *attrs, Engine_Error *ec);
    void (*Engine_close)(Engine_Handle engine);
    VIDDEC3_Handle (*VIDDEC3_create)(Engine_Handle engine, char *name, IVIDDEC3_Params *params);
    XDAS_Int32 (*VIDDEC3_control)(VIDDEC3_Handle codec, XDAS_Int32 id,
                                  IVIDDEC3_DynamicParams *dynParams, IVIDDEC3_Status *status);
    XDAS_Int32 (*VIDDEC3_process)(VIDDEC3_Handle codec, XDM2_BufDesc *inBufs,
                                  XDM2_BufDesc *outBufs, IVIDDEC3_InArgs *inArgs,
                                  IVIDDEC3_OutArgs *outArgs);
    void (*VIDDEC3_delete)(VIDDEC3_Handle codec);
    void *(*dce_alloc)(int size);
    void (*dce_free)(void *ptr);
    void *(*memplugin_alloc)(int size, int height, int region, int align, int flags);
    void (*memplugin_free)(void *ptr);
};

#endif
