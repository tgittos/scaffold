#include "llm_client.h"
#include "llm_provider.h"
#include "../network/http_client.h"
#include <curl/curl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static bool s_curl_initialized = false;

int llm_client_init(void) {
    if (!s_curl_initialized) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK) {
            s_curl_initialized = true;
        }
    }
    return s_curl_initialized ? 0 : -1;
}

void llm_client_cleanup(void) {
    if (s_curl_initialized) {
        curl_global_cleanup();
        s_curl_initialized = false;
    }
}

int llm_client_send(const char* api_url, const char** headers,
                    const char* payload, struct HTTPResponse* response) {
    if (!s_curl_initialized) return -1;
    return http_post_with_headers(api_url, payload, headers, response);
}

int llm_client_send_streaming(const char* api_url, const char** headers,
                              const char* payload,
                              struct StreamingHTTPConfig* config) {
    if (!s_curl_initialized) return -1;
    return http_post_streaming(api_url, payload, headers, config);
}
