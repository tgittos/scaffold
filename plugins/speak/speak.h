#ifndef SPEAK_H
#define SPEAK_H

#include <stddef.h>

typedef struct {
    char endpoint[512];
    char model[256];
    char voice[64];
    double speed;
    char api_key[512];
    int max_time;
    char response_format[8]; /* "", "wav" or "mp3"; "" sends none */
    char notes[512]; /* "\n"-terminated settings the parser rejected; never a secret */
    int line_no;
} SpeakConfig;

void speak_config_defaults(SpeakConfig *c);

/* Applies one "key=value" line. Comments and blank lines leave c unchanged; unknown keys, malformed lines
 * and rejected values leave the setting unchanged and append a line to c->notes. Lines are numbered from 1
 * by call. */
void speak_config_parse_line(SpeakConfig *c, const char *line);

/* Longest config line, newline excluded. */
#define SPEAK_CONF_LINE_MAX 1023

/* Counts a line that can't be read ("too long", "has a NUL byte"): it is skipped and noted, never parsed. */
void speak_config_skip_line(SpeakConfig *c, const char *why);

/* url for display: everything up to the last "@" after the scheme, and the query string and fragment, are
 * removed, which hides more than userinfo when the URL is ambiguous. */
void speak_redact_endpoint(const char *url, char *out, size_t cap);

/* Markdown to speakable text. NULL when nothing speakable is left. Caller frees. */
char *speak_clean_text(const char *markdown);

/* One trimmed chunk per blank-line-separated paragraph. NULL with *count == 0 when empty. */
char **speak_chunks(const char *text, int *count);
void speak_chunks_free(char **chunks, int count);

/* File extension of a synthesized chunk: the response format, "wav" when unset. */
const char *speak_chunk_ext(const SpeakConfig *c);

/* {"model","input","voice","speed"} plus "response_format" when set, as unformatted JSON. Caller frees. */
char *speak_request_body(const SpeakConfig *c, const char *input);

#endif
