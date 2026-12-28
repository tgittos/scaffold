#ifndef CAPTURE_H
#define CAPTURE_H

#include "voice.h"

#include <stddef.h>
#include <stdint.h>

#define CAPTURE_MISSING_RECORDER "voice capture needs parecord (pulseaudio-utils) or pw-record (pipewire-bin)"
#define CAPTURE_DEAD_MIC_MACOS "The microphone is sending no audio. Allow your terminal app under System Settings → Privacy & Security → Microphone, then restart it."
#define CAPTURE_DEAD_MIC_LINUX "The microphone is sending no audio. Check that a microphone is connected and not muted."

/* Also the recording child's exit status. */
typedef enum { CAPTURE_OK, CAPTURE_SILENT, CAPTURE_UNSUPPORTED, CAPTURE_ERROR, CAPTURE_DENIED,
               CAPTURE_PROMPT_PENDING, CAPTURE_DEAD } CaptureStatus;

/* Records one clip from the default input device until the pause rule fires,
 * or stops early once the process is no longer a child of parent. Runs in the
 * recording child only. On CAPTURE_OK *samples (caller frees) holds *n
 * samples; otherwise err may hold a reason. */
CaptureStatus capture_record(const VoiceConfig *c, pid_t parent, int16_t **samples, size_t *n,
                             char *err, size_t err_len);

typedef struct {
    int16_t *buf;
    size_t n, cap;
    VadState vad;
    int deadline_ms;  /* wall-clock bound when the device delivers nothing */
    pid_t parent;
} Clip;

/* Appends samples and feeds the pause detector. Allocates nothing. */
VadStatus clip_feed(Clip *clip, const int16_t *samples, size_t n);

/* Result when the wall-clock deadline passes: the clip so far once speech
 * passed the gate, else silence. */
CaptureStatus clip_deadline_status(const Clip *clip);

/* 1 when no speech has passed the gate within no_speech_ms of wall-clock time
 * since recording started, whether or not audio arrived. */
int clip_no_speech_expired(const Clip *clip, long elapsed_ms);

/* 1 once the process that started the recording is gone. */
int clip_orphaned(const Clip *clip);

/* Maps an AVAuthorizationStatus for audio to CAPTURE_DENIED (restricted or
 * denied) or CAPTURE_OK (not determined or authorized). */
CaptureStatus capture_mic_status(long authorization);

CaptureStatus capture_macos_record(Clip *clip, char *err, size_t err_len);
CaptureStatus capture_linux_record(Clip *clip, char *err, size_t err_len);

/* argv of the first recorder found on PATH (parecord, then pw-record), or NULL. */
const char *const *capture_linux_recorder(char *path, size_t path_len);

#endif
