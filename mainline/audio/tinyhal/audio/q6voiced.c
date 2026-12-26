// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdio.h>
#include <tinyalsa/asoundlib.h>

#define LOG_TAG "tinyhal-q6voice"
#include <log/log.h>

/* Minimal CS-Voice frontend trigger parameters for QDSP6 voice routing */
static struct pcm_config pcm_config_voice_call = {
    .channels = 1,
    .rate = 8000,
    .period_size = 160,
    .period_count = 2,
    .format = PCM_FORMAT_S16_LE,
};

struct q6voiced {
    struct pcm *tx;
    struct pcm *rx;
};

static struct q6voiced g_voice = { NULL, NULL };

void q6voiced_open(void)
{
    if (g_voice.tx || g_voice.rx) {
        return;
    }

    g_voice.tx = pcm_open(0, 4, PCM_IN, &pcm_config_voice_call);
    g_voice.rx = pcm_open(0, 4, PCM_OUT, &pcm_config_voice_call);

    if (!g_voice.tx || !pcm_is_ready(g_voice.tx) || pcm_prepare(g_voice.tx)) {
        ALOGE("Failed to open/prepare CS-Voice tx: %s",
              g_voice.tx ? pcm_get_error(g_voice.tx) : "oom");
    }
    if (!g_voice.rx || !pcm_is_ready(g_voice.rx) || pcm_prepare(g_voice.rx)) {
        ALOGE("Failed to open/prepare CS-Voice rx: %s",
              g_voice.rx ? pcm_get_error(g_voice.rx) : "oom");
    }

    ALOGI("q6voice CS-Voice PCM streams opened");
}

void q6voiced_close(void)
{
    if (!g_voice.tx && !g_voice.rx) {
        return;
    }

    if (g_voice.rx) {
        pcm_close(g_voice.rx);
        g_voice.rx = NULL;
    }
    if (g_voice.tx) {
        pcm_close(g_voice.tx);
        g_voice.tx = NULL;
    }

    ALOGI("q6voice CS-Voice PCM streams closed");
}
