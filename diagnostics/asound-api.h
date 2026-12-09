/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Revision 41: the few QNX audio (libasound) names the tone test uses, for
 * host builds and the fake library only. The QNX build includes the SDK's
 * own <sys/asoundlib.h> instead (SYNCPLAY_SDK_ASOUND), so the structure
 * layouts on the APIM are always the SDK's; here only the field names
 * matter. Written for SyncPlay from the names in the QNX documentation.
 */
#ifndef SYNCPLAY_ASOUND_API_H
#define SYNCPLAY_ASOUND_API_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define SND_PCM_OPEN_PLAYBACK 0x0001
#define SND_PCM_CHANNEL_PLAYBACK 0
#define SND_PCM_MODE_BLOCK 1
#define SND_PCM_SFMT_S16_LE 4
#define SND_PCM_START_DATA 1
#define SND_PCM_START_FULL 2
#define SND_PCM_STOP_STOP 1
#define SND_PCM_STATUS_READY 1
#define SND_PCM_STATUS_UNDERRUN 4

typedef struct syncplay_fake_pcm snd_pcm_t;

typedef struct snd_pcm_format {
    uint32_t interleave : 1;
    int32_t format;
    int32_t rate;
    int32_t voices;
} snd_pcm_format_t;

typedef struct snd_pcm_channel_params {
    int32_t channel;
    int32_t mode;
    snd_pcm_format_t format;
    int32_t start_mode;
    int32_t stop_mode;
    uint32_t why_failed;
    union {
        struct {
            int32_t frag_size;
            int32_t frags_min;
            int32_t frags_max;
        } block;
    } buf;
    char sw_mixer_subchn_name[32];
} snd_pcm_channel_params_t;

typedef struct snd_pcm_channel_setup {
    int32_t channel;
    int32_t mode;
    snd_pcm_format_t format;
    union {
        struct {
            int32_t frag_size;
            int32_t frags;
            int32_t frags_min;
            int32_t frags_max;
        } block;
    } buf;
} snd_pcm_channel_setup_t;

typedef struct snd_pcm_channel_status {
    int32_t channel;
    int32_t mode;
    int32_t status;
    uint32_t scount;
    int32_t count;
    int32_t underrun;
} snd_pcm_channel_status_t;

#endif
