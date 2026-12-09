/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Revision 41: a stand-in for the APIM's libasound.so.2, for the tone
 * test's host fixture. Two cards; the preferred device is card 1 device 0.
 * SYNCPLAY_FAKE_ASOUND picks a failure: "noopen" (no device), "params"
 * (the format is refused) or "underrun" (the third write comes back short
 * with the channel underrun). On close it prints what it received on
 * stderr, and checks that every write came after a prepare.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asound-api.h"

struct syncplay_fake_pcm {
    int card, device, prepared, writes, underrun_sent;
    long bytes;
    int peak, params_ok;
};

static const char *mode(void)
{
    const char *value = getenv("SYNCPLAY_FAKE_ASOUND");

    return value ? value : "";
}

int snd_cards(void)
{
    return 2;
}

int snd_card_get_name(int card, char *name, size_t size)
{
    snprintf(name, size, "%s", card == 0 ? "omap-mcbsp1 voice" : "omap-mcbsp3 media/out");
    return 0;
}

int snd_pcm_open_preferred(snd_pcm_t **handle, int *card, int *device, int open_mode)
{
    if (strcmp(mode(), "noopen") == 0 || open_mode != SND_PCM_OPEN_PLAYBACK)
        return -19;
    *handle = calloc(1, sizeof(**handle));
    if (*handle == NULL)
        return -12;
    (*handle)->card = *card = 1;
    (*handle)->device = *device = 0;
    return 0;
}

/* Revision 43: the sweep opens each card and device; card 0 device 1 is
 * busy (held by another program), card 2 and above do not exist. */
int snd_pcm_open(snd_pcm_t **handle, int card, int device, int open_mode)
{
    if (strcmp(mode(), "noopen") == 0 || open_mode != SND_PCM_OPEN_PLAYBACK || card < 0 ||
        card > 1 || device < 0 || device > 1)
        return -19;
    if (card == 0 && device == 1)
        return -16;
    *handle = calloc(1, sizeof(**handle));
    if (*handle == NULL)
        return -12;
    (*handle)->card = card;
    (*handle)->device = device;
    return 0;
}

int snd_pcm_close(snd_pcm_t *pcm)
{
    fprintf(stderr, "fake_asound=closed card:%d device:%d bytes:%ld writes:%d peak:%d\n", pcm->card,
            pcm->device, pcm->bytes, pcm->writes, pcm->peak);
    free(pcm);
    return 0;
}

int snd_pcm_plugin_params(snd_pcm_t *pcm, snd_pcm_channel_params_t *p)
{
    if (strcmp(mode(), "params") == 0) {
        p->why_failed = 5;
        return -22;
    }
    if (p->channel != SND_PCM_CHANNEL_PLAYBACK || p->mode != SND_PCM_MODE_BLOCK ||
        p->format.format != SND_PCM_SFMT_S16_LE || p->format.rate != 48000 ||
        p->format.voices != 2 || !p->format.interleave) {
        fprintf(stderr, "fake_asound=unexpected_params\n");
        return -22;
    }
    pcm->params_ok = 1;
    return 0;
}

int snd_pcm_plugin_setup(snd_pcm_t *pcm, snd_pcm_channel_setup_t *s)
{
    (void)pcm;
    s->format.rate = 48000;
    s->format.voices = 2;
    s->format.format = SND_PCM_SFMT_S16_LE;
    s->buf.block.frag_size = 4096;
    s->buf.block.frags = 4;
    return 0;
}

int snd_pcm_plugin_status(snd_pcm_t *pcm, snd_pcm_channel_status_t *s)
{
    s->status = pcm->prepared ? 3 : SND_PCM_STATUS_UNDERRUN;
    return 0;
}

int snd_pcm_plugin_prepare(snd_pcm_t *pcm, int channel)
{
    if (!pcm->params_ok || channel != SND_PCM_CHANNEL_PLAYBACK)
        return -22;
    pcm->prepared = 1;
    return 0;
}

int snd_pcm_plugin_flush(snd_pcm_t *pcm, int channel)
{
    (void)pcm;
    return channel == SND_PCM_CHANNEL_PLAYBACK ? 0 : -22;
}

ssize_t snd_pcm_plugin_write(snd_pcm_t *pcm, const void *data, size_t size)
{
    const short *s = data;
    size_t i;

    if (!pcm->prepared) {
        fprintf(stderr, "fake_asound=write_before_prepare\n");
        return -1;
    }
    pcm->writes++;
    if (strcmp(mode(), "underrun") == 0 && pcm->writes == 3 && !pcm->underrun_sent) {
        pcm->underrun_sent = 1;
        pcm->prepared = 0;
        size /= 2;
    }
    for (i = 0; i < size / 2; i++) {
        int v = s[i] < 0 ? -s[i] : s[i];

        if (v > pcm->peak)
            pcm->peak = v;
    }
    pcm->bytes += (long)size;
    return (ssize_t)size;
}
