#ifndef VOICE_H
#define VOICE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define VOICE_SAMPLE_RATE 16000
#define VOICE_FRAME_SAMPLES 320
#define VOICE_FRAME_MS 20
#define VOICE_MAX_DURATION_MS 30000
/* One clip may spend this long recording and transcribing: a clip that starts
 * transcribing late gives curl what remains of it (at least 2 s). */
#define VOICE_BUDGET_MS 55000
/* Recording ends as silent when the first this-many ms are all exact zeros. */
#define VOICE_ZERO_STOP_MS 2000

typedef struct {
    char endpoint[512];
    char model[256];
    char api_key[512];
    int max_duration_ms, speech_gate_ms, silence_ms, no_speech_ms;
    /* listen=on: the plugin starts listening once initialized. */
    int listen;
    double rms_threshold;
    /* One line per rejected setting, unknown key or unparseable line. */
    char notes[2048];
    int line_no;
} VoiceConfig;

void voice_config_defaults(VoiceConfig *c);
void voice_config_parse_line(VoiceConfig *c, const char *line);

/* Call after the whole file is parsed. A speech_gate_ms that is not below
 * no_speech_ms can never pass, so it goes back to its default; no_speech_ms
 * goes back too only when the default gate still doesn't fit under it. */
void voice_config_validate(VoiceConfig *c);

typedef enum { VAD_CONTINUE, VAD_DONE, VAD_SILENT } VadStatus;

typedef struct {
    int max_ms, gate_ms, silence_ms, no_speech_ms;
    double threshold;
    int total_ms, speech_ms, trail_ms, heard_nonzero;
    int16_t partial[VOICE_FRAME_SAMPLES];
    size_t partial_n;
    VadStatus status;
} VadState;

void vad_init(VadState *v, const VoiceConfig *c);
VadStatus vad_feed(VadState *v, const int16_t *samples, size_t n);

int wav_write(const char *path, const int16_t *samples, size_t n, int rate);

/* 1 when the macOS permission prompt was still undecided (authorization 0) and
 * not one nonzero sample was heard, whichever stop ended the clip: the prompt
 * was on screen, not the room quiet. */
int voice_mic_prompt_pending(long authorization, const VadState *v);

/* 1 when the clip ended as silent after VOICE_ZERO_STOP_MS or more of exact digital zeros. Real
 * silence always carries some noise, so this means the OS feeds the process nothing. */
int voice_mic_dead(const VadState *v);

/* 1 once speech_gate_ms of above-threshold audio has been fed. */
int vad_gated(const VadState *v);

/* Returns the trimmed "text" field, or NULL when absent, blank or unparseable. */
char *voice_parse_transcription(const char *json);

typedef enum { WAIT_EXITED, WAIT_ABANDONED } WaitResult;

/* Waits for pid, which leads its own process group, and kills the group once
 * pid is reaped. When cancel_fd becomes readable or invalid first, kills the
 * group and reaps pid. Never reads from cancel_fd. */
WaitResult voice_wait_child(pid_t pid, int cancel_fd, int *status);

#endif
