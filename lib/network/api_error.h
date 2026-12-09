#ifndef API_ERROR_H
#define API_ERROR_H

#include <curl/curl.h>

typedef struct {
    int is_retryable;
    int attempts_made;
    long http_status;           // 0 if network error (no HTTP response)
    CURLcode curl_code;
    char error_message[256];
    char provider_body[1024];   // first 1 KiB of a non-2xx response body
} APIError;

void api_error_init(APIError *err);
void api_error_set(APIError *err, long http_status, CURLcode curl_code, int attempts);

// Returns a static user-friendly string suitable for display
const char* api_error_user_message(const APIError *err);

// Retryable means transient: network failures, rate limits, 5xx errors
int api_error_is_retryable(long http_status, CURLcode curl_code);

// Global last-error state used by the HTTP client for post-hoc error inspection
void get_last_api_error(APIError *err);
void set_last_api_error(const APIError *err);
void clear_last_api_error(void);

/* 1 when a request failed or came back empty because the prompt filled the
 * context window: error_text (a response body or in-band stream error) names
 * an overflow, or the response stopped on a length limit without producing
 * text or tool calls. Either argument may be NULL. */
int api_is_context_overflow(const char *error_text, const char *stop_reason,
                            int produced_output);

#endif /* API_ERROR_H */
