#include "voice.h"

#include <cJSON.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

void voice_config_defaults(VoiceConfig *c) {
    memset(c, 0, sizeof(*c));
    snprintf(c->endpoint, sizeof(c->endpoint), "%s", "http://127.0.0.1:17801/v1/audio/transcriptions");
    snprintf(c->model, sizeof(c->model), "%s", "CohereLabs--cohere-transcribe-2.0-nano-8bit");
    c->max_duration_ms = VOICE_MAX_DURATION_MS;
    c->speech_gate_ms = 150;
    c->silence_ms = 600;
    c->rms_threshold = 0.01;
    c->no_speech_ms = VOICE_MAX_DURATION_MS;
}

__attribute__((format(__printf__, 2, 3)))
static void note(VoiceConfig *c, const char *fmt, ...);

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = '\0';
    return s;
}

static void set_positive_int(VoiceConfig *c, int *dst, const char *key, const char *val, int max) {
    char *end;
    errno = 0;
    long n = strtol(val, &end, 10);
    if (errno || end == val || *end || n <= 0 || n > max) {
        note(c, "%s=%s is not a whole number from 1 to %d, using %s=%d\n", key, val, max, key, *dst);
        return;
    }
    *dst = (int)n;
}

static void note(VoiceConfig *c, const char *fmt, ...) {
    size_t len = strlen(c->notes);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->notes + len, sizeof(c->notes) - len, fmt, ap);
    va_end(ap);
}

void voice_config_validate(VoiceConfig *c) {
    if (c->speech_gate_ms < c->no_speech_ms) return;
    VoiceConfig d;
    voice_config_defaults(&d);
    note(c, "speech_gate_ms=%d is not below no_speech_ms=%d, using speech_gate_ms=%d\n",
         c->speech_gate_ms, c->no_speech_ms, d.speech_gate_ms);
    c->speech_gate_ms = d.speech_gate_ms;
    if (c->speech_gate_ms < c->no_speech_ms) return;
    note(c, "no_speech_ms=%d is not above speech_gate_ms=%d, using no_speech_ms=%d\n",
         c->no_speech_ms, c->speech_gate_ms, d.no_speech_ms);
    c->no_speech_ms = d.no_speech_ms;
}

void voice_config_parse_line(VoiceConfig *c, const char *line) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", line);
    c->line_no++;
    char *key = trim(buf);
    if (!*key || *key == '#') return;
    char *eq = strchr(key, '=');
    if (!eq) {
        note(c, "line %d not understood\n", c->line_no);
        return;
    }
    *eq = '\0';
    key = trim(key);
    char *val = trim(eq + 1);

    if (strcmp(key, "endpoint") == 0) snprintf(c->endpoint, sizeof(c->endpoint), "%s", val);
    else if (strcmp(key, "model") == 0) snprintf(c->model, sizeof(c->model), "%s", val);
    else if (strcmp(key, "api_key") == 0) snprintf(c->api_key, sizeof(c->api_key), "%s", val);
    else if (strcmp(key, "max_duration_ms") == 0) set_positive_int(c, &c->max_duration_ms, "max_duration_ms", val, VOICE_MAX_DURATION_MS);
    else if (strcmp(key, "speech_gate_ms") == 0) set_positive_int(c, &c->speech_gate_ms, "speech_gate_ms", val, INT_MAX);
    else if (strcmp(key, "silence_ms") == 0) set_positive_int(c, &c->silence_ms, "silence_ms", val, INT_MAX);
    else if (strcmp(key, "no_speech_ms") == 0) set_positive_int(c, &c->no_speech_ms, "no_speech_ms", val, INT_MAX);
    else if (strcmp(key, "listen") == 0) {
        if (strcmp(val, "on") == 0) c->listen = 1;
        else if (strcmp(val, "off") == 0) c->listen = 0;
        else note(c, "listen=%s is not on or off, using listen=%s\n", val, c->listen ? "on" : "off");
    }
    else if (strcmp(key, "rms_threshold") == 0) {
        char *end;
        double d = strtod(val, &end);
        if (end != val && !*end && d > 0.0 && d <= 1.0) c->rms_threshold = d;
        else note(c, "rms_threshold=%s is not a number above 0 up to 1, using rms_threshold=%g\n", val, c->rms_threshold);
    } else {
        note(c, "unknown key %s\n", key);
    }
}

void vad_init(VadState *v, const VoiceConfig *c) {
    memset(v, 0, sizeof(*v));
    v->max_ms = c->max_duration_ms;
    v->gate_ms = c->speech_gate_ms;
    v->silence_ms = c->silence_ms;
    v->no_speech_ms = c->no_speech_ms;
    v->threshold = c->rms_threshold;
    v->status = VAD_CONTINUE;
}

static void vad_frame(VadState *v, const int16_t *f) {
    double sum = 0;
    for (int i = 0; i < VOICE_FRAME_SAMPLES; i++) {
        double s = f[i] / 32768.0;
        sum += s * s;
        if (f[i]) v->heard_nonzero = 1;
    }
    v->total_ms += VOICE_FRAME_MS;
    if (sqrt(sum / VOICE_FRAME_SAMPLES) >= v->threshold) {
        v->speech_ms += VOICE_FRAME_MS;
        v->trail_ms = 0;
    } else {
        v->trail_ms += VOICE_FRAME_MS;
    }
    int gated = vad_gated(v);
    if (gated && v->trail_ms >= v->silence_ms) v->status = VAD_DONE;
    else if (v->total_ms >= v->max_ms) v->status = gated ? VAD_DONE : VAD_SILENT;
    else if (!gated && v->total_ms >= v->no_speech_ms) v->status = VAD_SILENT;
    else if (!v->heard_nonzero && v->total_ms >= VOICE_ZERO_STOP_MS) v->status = VAD_SILENT;
}

int voice_mic_prompt_pending(long authorization, const VadState *v) {
    return authorization == 0 && !v->heard_nonzero;
}

int voice_mic_dead(const VadState *v) {
    return v->status == VAD_SILENT && !v->heard_nonzero && v->total_ms >= VOICE_ZERO_STOP_MS;
}

int vad_gated(const VadState *v) {
    return v->speech_ms >= v->gate_ms;
}

VadStatus vad_feed(VadState *v, const int16_t *samples, size_t n) {
    size_t i = 0;
    while (i < n && v->status == VAD_CONTINUE) {
        if (v->partial_n == 0 && n - i >= VOICE_FRAME_SAMPLES) {
            vad_frame(v, samples + i);
            i += VOICE_FRAME_SAMPLES;
            continue;
        }
        size_t take = VOICE_FRAME_SAMPLES - v->partial_n;
        if (take > n - i) take = n - i;
        memcpy(v->partial + v->partial_n, samples + i, take * sizeof(int16_t));
        v->partial_n += take;
        i += take;
        if (v->partial_n == VOICE_FRAME_SAMPLES) {
            v->partial_n = 0;
            vad_frame(v, v->partial);
        }
    }
    return v->status;
}

static void put_le(unsigned char *p, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; i++) p[i] = (unsigned char)(v >> (8 * i));
}

int wav_write(const char *path, const int16_t *samples, size_t n, int rate) {
    unsigned char h[44];
    uint32_t data = (uint32_t)(n * 2);
    memcpy(h, "RIFF", 4);
    put_le(h + 4, 36 + data, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    put_le(h + 16, 16, 4);
    put_le(h + 20, 1, 2);
    put_le(h + 22, 1, 2);
    put_le(h + 24, (uint32_t)rate, 4);
    put_le(h + 28, (uint32_t)rate * 2, 4);
    put_le(h + 32, 2, 2);
    put_le(h + 34, 16, 2);
    memcpy(h + 36, "data", 4);
    put_le(h + 40, data, 4);

    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(h, 1, sizeof(h), f) == sizeof(h);
    for (size_t i = 0; ok && i < n; i++) {
        unsigned char s[2];
        put_le(s, (uint16_t)samples[i], 2);
        ok = fwrite(s, 1, 2, f) == 2;
    }
    if (fclose(f) != 0) ok = 0;
    return ok ? 0 : -1;
}

char *voice_parse_transcription(const char *json) {
    cJSON *root = cJSON_Parse(json);
    if (!root) return NULL;
    cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "text");
    char *out = NULL;
    if (cJSON_IsString(t) && t->valuestring) {
        char *copy = strdup(t->valuestring);
        if (copy) {
            char *s = trim(copy);
            if (*s) out = strdup(s);
            free(copy);
        }
    }
    cJSON_Delete(root);
    return out;
}

WaitResult voice_wait_child(pid_t pid, int cancel_fd, int *status) {
    for (;;) {
        pid_t r = waitpid(pid, status, WNOHANG);
        if (r == pid || (r < 0 && errno != EINTR)) {
            if (r != pid) *status = 0;
            kill(-pid, SIGKILL);
            return WAIT_EXITED;
        }
        struct pollfd p = { .fd = cancel_fd, .events = POLLIN };
        if (poll(&p, 1, 50) > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, status, 0) < 0 && errno == EINTR) {}
            return WAIT_ABANDONED;
        }
    }
}
