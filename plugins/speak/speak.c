#include "speak.h"
#include <cJSON.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void speak_config_defaults(SpeakConfig *c) {
    memset(c, 0, sizeof(*c));
    snprintf(c->endpoint, sizeof(c->endpoint), "http://127.0.0.1:17801/v1/audio/speech");
    snprintf(c->model, sizeof(c->model), "mlx-community--Kokoro-82M-bf16");
    snprintf(c->voice, sizeof(c->voice), "af_heart");
    c->speed = 1.0;
    c->max_time = 25;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

__attribute__((format(__printf__, 2, 3))) static void note(SpeakConfig *c, const char *fmt, ...) {
    size_t len = strlen(c->notes);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->notes + len, sizeof(c->notes) - len, fmt, ap);
    va_end(ap);
}

void speak_redact_endpoint(const char *url, char *out, size_t cap) {
    const char *sep = strstr(url, "://");
    /* "://" is a scheme only when no "/", "?" or "#" comes before it. */
    const char *start = sep && strcspn(url, "/?#") == (size_t)(sep - url) + 1 ? sep + 3 : url;
    const char *at = strrchr(start, '@');
    const char *rest = at ? at + 1 : start;
    snprintf(out, cap, "%.*s%.*s", (int)(start - url), url, (int)strcspn(rest, "?#"), rest);
}

void speak_config_skip_line(SpeakConfig *c, const char *why) {
    c->line_no++;
    note(c, "line %d %s\n", c->line_no, why);
}

/* A non-empty value that fits dst; otherwise a note and dst is kept. */
static void set_str(SpeakConfig *c, char *dst, size_t cap, const char *key, const char *val) {
    if (*val && strlen(val) < cap) {
        memcpy(dst, val, strlen(val) + 1);
        return;
    }
    char shown[1100], kept[1100];
    if (strcmp(key, "endpoint") == 0) {
        speak_redact_endpoint(val, shown, sizeof(shown));
        speak_redact_endpoint(dst, kept, sizeof(kept));
    } else {
        snprintf(shown, sizeof(shown), "%s", val);
        snprintf(kept, sizeof(kept), "%s", dst);
    }
    note(c, "%s=%s rejected, keeping %s\n", key, shown, kept);
}

void speak_config_parse_line(SpeakConfig *c, const char *line) {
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

    char *end;
    if (strcmp(key, "endpoint") == 0) {
        set_str(c, c->endpoint, sizeof(c->endpoint), key, val);
    } else if (strcmp(key, "model") == 0) {
        set_str(c, c->model, sizeof(c->model), key, val);
    } else if (strcmp(key, "voice") == 0) {
        set_str(c, c->voice, sizeof(c->voice), key, val);
    } else if (strcmp(key, "api_key") == 0) {
        if (strlen(val) < sizeof(c->api_key)) memcpy(c->api_key, val, strlen(val) + 1);
        else note(c, "api_key rejected, keeping the previous key\n");
    } else if (strcmp(key, "speed") == 0) {
        double v = strtod(val, &end);
        if (*val && *end == '\0' && v >= 0.25 && v <= 4.0) c->speed = v;
        else note(c, "speed=%s rejected, keeping %g\n", val, c->speed);
    } else if (strcmp(key, "max_time") == 0) {
        long v = strtol(val, &end, 10);
        if (*val && *end == '\0' && v >= 1 && v <= 25) c->max_time = (int)v;
        else note(c, "max_time=%s rejected, keeping %d\n", val, c->max_time);
    } else if (strcmp(key, "response_format") == 0) {
        if (!*val || strcmp(val, "wav") == 0 || strcmp(val, "mp3") == 0)
            memcpy(c->response_format, val, strlen(val) + 1);
        else note(c, "response_format=%s rejected, keeping %s\n", val, c->response_format[0] ? c->response_format : "unset");
    } else {
        note(c, "unknown key %s\n", key);
    }
}

static int has_word(const char *s) {
    for (; *s; s++)
        if (isalnum((unsigned char)*s) || (unsigned char)*s >= 0x80) return 1;
    return 0;
}

/* Fence character of a line that opens (open=1) or closes (open=0) a fence, else 0. An opener closed later on the same line is inline code. */
static char fence_char(const char *s, int open) {
    while (*s == ' ' || *s == '\t') s++;
    if (strncmp(s, "```", 3) == 0) return (!open || !strstr(s + 3, "```")) ? '`' : 0;
    if (strncmp(s, "~~~", 3) == 0) return (!open || !strstr(s + 3, "~~~")) ? '~' : 0;
    return 0;
}

/* Cleans one non-fence line into out (cap >= 4 * strlen(line) + 1). */
static void clean_line(const char *s, char *out) {
    while (*s == ' ' || *s == '\t') s++;
    while (*s == '#' || *s == '>') { s++; while (*s == ' ') s++; }
    if ((*s == '-' || *s == '*' || *s == '+') && s[1] == ' ') s += 2;

    char *o = out;
    int pending_space = 0;
    for (; *s; s++) {
        if (isspace((unsigned char)*s) || *s == '|') { pending_space = 1; continue; }
        if (*s == '`' || *s == '*' || *s == '~') continue;
        if (*s == '_' && !(o > out && !pending_space && isalnum((unsigned char)o[-1]) && isalnum((unsigned char)s[1])))
            continue;

        const char *emit = NULL;
        size_t emit_len = 0;
        if (*s == '[') {
            const char *rb = strchr(s, ']');
            if (rb && rb[1] == '(') {
                const char *rp = strchr(rb + 2, ')');
                if (rp) {
                    /* link text is cleaned as part of the line; only the "(url)" tail is skipped */
                    const char *text = s + 1;
                    for (; text < rb; text++) {
                        if (isspace((unsigned char)*text)) { pending_space = 1; continue; }
                        if (*text == '`' || *text == '*' || *text == '~') continue;
                        if (pending_space && o > out) *o++ = ' ';
                        pending_space = 0;
                        *o++ = *text;
                    }
                    s = rp;
                    continue;
                }
            }
        } else if (strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0) {
            const char *e = s;
            while (*e && !isspace((unsigned char)*e) && *e != ')' && *e != '>') e++;
            while (e > s && strchr(".,;:!?", e[-1])) e--;
            emit = "link";
            emit_len = 4;
            s = e - 1;
        }
        if (pending_space && o > out) *o++ = ' ';
        pending_space = 0;
        if (emit) { memcpy(o, emit, emit_len); o += emit_len; }
        else *o++ = *s;
    }
    *o = '\0';
}

char *speak_clean_text(const char *md) {
    if (!md) return NULL;
    size_t n = strlen(md);
    char *out = malloc(4 * n + 16);
    char *line = malloc(4 * n + 16);
    if (!out || !line) { free(out); free(line); return NULL; }
    char *o = out;
    char in_fence = 0;
    int blank_pending = 0;

    const char *p = md;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char *raw = strndup(p, len);
        p += len + (nl ? 1 : 0);
        if (!raw) break;

        const char *text = NULL;
        char fc = fence_char(raw, !in_fence);
        if (in_fence && fc == in_fence) {
            in_fence = 0;
        } else if (!in_fence && fc) {
            in_fence = fc;
            text = "code block";
        } else if (!in_fence) {
            clean_line(raw, line);
            if (!has_word(line)) line[0] = '\0';
            text = line;
        }
        if (text && *text) {
            if (o != out) { *o++ = '\n'; if (blank_pending) *o++ = '\n'; }
            blank_pending = 0;
            size_t tl = strlen(text);
            memcpy(o, text, tl);
            o += tl;
        } else if (text) {
            blank_pending = 1;
        }
        free(raw);
    }
    *o = '\0';
    free(line);
    if (o == out) { free(out); return NULL; }
    return out;
}

char **speak_chunks(const char *text, int *count) {
    *count = 0;
    if (!text) return NULL;
    char **chunks = NULL;
    const char *p = text;
    size_t start = 0, len = strlen(text);
    int in_para = 0;
    size_t para_start = 0, para_end = 0;

    while (start <= len) {
        const char *nl = memchr(text + start, '\n', len - start);
        size_t end = nl ? (size_t)(nl - text) : len;
        int blank = 1;
        for (size_t i = start; i < end; i++)
            if (!isspace((unsigned char)p[i])) { blank = 0; break; }
        if (!blank) {
            if (!in_para) { para_start = start; in_para = 1; }
            para_end = end;
        }
        if ((blank || !nl) && in_para) {
            char **grown = realloc(chunks, sizeof(char *) * (*count + 1));
            if (!grown) break;
            chunks = grown;
            char *s = strndup(text + para_start, para_end - para_start);
            if (!s) break;
            char *t = trim(s);
            memmove(s, t, strlen(t) + 1);
            chunks[(*count)++] = s;
            in_para = 0;
        }
        if (!nl) break;
        start = end + 1;
    }
    return chunks;
}

void speak_chunks_free(char **chunks, int count) {
    for (int i = 0; i < count; i++) free(chunks[i]);
    free(chunks);
}

const char *speak_chunk_ext(const SpeakConfig *c) {
    return c->response_format[0] ? c->response_format : "wav";
}

char *speak_request_body(const SpeakConfig *c, const char *input) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "model", c->model);
    cJSON_AddStringToObject(o, "input", input);
    cJSON_AddStringToObject(o, "voice", c->voice);
    cJSON_AddNumberToObject(o, "speed", c->speed);
    if (c->response_format[0]) cJSON_AddStringToObject(o, "response_format", c->response_format);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}
