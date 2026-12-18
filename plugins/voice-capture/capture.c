#include "capture.h"

#include <cosmo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

VadStatus clip_feed(Clip *clip, const int16_t *samples, size_t n) {
    size_t room = clip->cap - clip->n;
    memcpy(clip->buf + clip->n, samples, (n < room ? n : room) * sizeof(int16_t));
    clip->n += n < room ? n : room;
    return vad_feed(&clip->vad, samples, n);
}

CaptureStatus clip_deadline_status(const Clip *clip) {
    return vad_gated(&clip->vad) ? CAPTURE_OK : CAPTURE_SILENT;
}

int clip_no_speech_expired(const Clip *clip, long elapsed_ms) {
    return !vad_gated(&clip->vad) && elapsed_ms >= clip->vad.no_speech_ms;
}

int clip_orphaned(const Clip *clip) {
    return getppid() != clip->parent;
}

CaptureStatus capture_mic_status(long authorization) {
    return authorization == 1 || authorization == 2 ? CAPTURE_DENIED : CAPTURE_OK;
}

CaptureStatus capture_record(const VoiceConfig *c, pid_t parent, int16_t **samples, size_t *n,
                             char *err, size_t err_len) {
    *samples = NULL;
    *n = 0;
    err[0] = '\0';
    if (!IsXnuSilicon() && !IsLinux()) return CAPTURE_UNSUPPORTED;

    Clip clip = {0};
    clip.cap = (size_t)c->max_duration_ms * (VOICE_SAMPLE_RATE / 1000) + VOICE_FRAME_SAMPLES;
    clip.buf = malloc(clip.cap * sizeof(int16_t));
    if (!clip.buf) {
        snprintf(err, err_len, "out of memory");
        return CAPTURE_ERROR;
    }
    vad_init(&clip.vad, c);
    clip.deadline_ms = c->max_duration_ms + 2000;
    clip.parent = parent;

    CaptureStatus s = IsXnuSilicon() ? capture_macos_record(&clip, err, err_len)
                                     : capture_linux_record(&clip, err, err_len);
    if (s == CAPTURE_SILENT && voice_mic_dead(&clip.vad)) s = CAPTURE_DEAD;
    if (s == CAPTURE_OK) {
        *samples = clip.buf;
        *n = clip.n;
    } else {
        free(clip.buf);
    }
    return s;
}
