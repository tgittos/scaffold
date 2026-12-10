#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../util/log.h"
#include "api_round_trip.h"
#include "message_dispatcher.h"
#include "../network/api_common.h"
#include "../network/api_error.h"
#include "../llm/llm_client.h"
#include "../llm/llm_provider.h"
#include "../llm/model_capabilities.h"
#include "../network/http_client.h"
#include "../tools/tool_format.h"
#include "../ui/status_line.h"
#include "../ui/tui/app/ui.h"
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* finish_reason (OpenAI-compatible) or stop_reason (Anthropic); caller frees. */
static char* response_stop_reason(const char* body) {
    cJSON* root = cJSON_Parse(body);
    if (root == NULL) return NULL;
    const cJSON* reason = cJSON_GetObjectItem(root, "stop_reason");
    if (!cJSON_IsString(reason)) {
        const cJSON* choice = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "choices"), 0);
        reason = cJSON_GetObjectItem(choice, "finish_reason");
    }
    char* out = cJSON_IsString(reason) ? strdup(reason->valuestring) : NULL;
    cJSON_Delete(root);
    return out;
}

static int round_trip_once(AgentSession* session, const char* user_message,
                           int max_tokens, const char* status_line,
                           LLMRoundTripResult* result,
                           int* overflowed) {
    *overflowed = 0;
    memset(result, 0, sizeof(*result));

    char* post_data = message_dispatcher_build_payload(session, user_message, max_tokens);

    if (post_data == NULL) {
        return -1;
    }

    char* with_status = api_common_append_status(post_data, status_line);
    if (with_status != NULL) {
        free(post_data);
        post_data = with_status;
    }

    status_line_set_busy("Requesting...");

    LOG_DEBUG("POST data length: %zu", strlen(post_data));

    struct HTTPResponse response = {0};

    /* Refresh credential before building headers if a provider is registered */
    char refreshed_key[4096];
    if (llm_client_refresh_credential(refreshed_key, sizeof(refreshed_key)) == 0) {
        free(session->session_data.config.api_key);
        session->session_data.config.api_key = strdup(refreshed_key);
    }

    const char* hdrs[8] = {0};
    ProviderRegistry* provider_reg = get_provider_registry();
    LLMProvider* provider = provider_reg
        ? detect_provider_for_url(provider_reg, session->session_data.config.api_url)
        : NULL;
    if (provider && provider->build_headers) {
        provider->build_headers(provider, session->session_data.config.api_key, hdrs, 8);
    } else {
        static _Thread_local char auth_hdr[512];
        if (session->session_data.config.api_key) {
            snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s",
                     session->session_data.config.api_key);
            hdrs[0] = auth_hdr;
        }
    }

    if (llm_client_send(session->session_data.config.api_url,
                        hdrs,
                        post_data, &response) != 0) {
        status_line_set_idle();

        APIError err;
        get_last_api_error(&err);
        ui_printf(UI_ERR, "%s\n", api_error_user_message(&err));
        *overflowed = api_is_context_overflow(
            response.data != NULL ? response.data : err.provider_body, NULL, 0);

        if (err.attempts_made > 1) {
            ui_printf(UI_ERR, "   (Retried %d times)\n", err.attempts_made);
        }

        LOG_DEBUG("HTTP status: %ld, Error: %s",
                    err.http_status, err.error_message);
        if (response.data != NULL) {
            LOG_DEBUG("Response body: %s", response.data);
        }

        cleanup_response(&response);
        free(post_data);
        return -1;
    }

    if (response.data == NULL) {
        status_line_set_idle();
        ui_notice(UI_ERROR, "Error: Empty response from API");
        cleanup_response(&response);
        free(post_data);
        return -1;
    }

    int parse_result;
    if (session->session_data.config.api_type == API_TYPE_ANTHROPIC) {
        parse_result = parse_anthropic_response(response.data, &result->parsed);
    } else {
        parse_result = parse_api_response(response.data, &result->parsed);
    }

    if (parse_result != 0) {
        status_line_set_idle();
        *overflowed = api_is_context_overflow(response.data, NULL, 0);

        if (strstr(response.data, "didn't provide an API key") != NULL ||
            strstr(response.data, "Incorrect API key") != NULL ||
            strstr(response.data, "invalid_api_key") != NULL) {
            ui_printf(UI_ERR, "API key missing or invalid.\n");
            ui_printf(UI_ERR, "   Please set OPENAI_API_KEY or ANTHROPIC_API_KEY environment variable\n");
        } else if (strstr(response.data, "\"error\"") != NULL) {
            ui_printf(UI_ERR, "API request failed.\n");
            LOG_DEBUG("API error response: %s", response.data);
        } else {
            ui_notice(UI_ERROR, "Error: Failed to parse API response");
            ui_printf(UI_OUT, "%s\n", response.data);
        }
        cleanup_response(&response);
        free(post_data);
        return -1;
    }

    status_line_set_idle();

    const char* content = result->parsed.response_content ?
                          result->parsed.response_content :
                          result->parsed.thinking_content;

    int is_anthropic = (session->session_data.config.api_type == API_TYPE_ANTHROPIC);
    const ToolFormatStrategy* fmt = is_anthropic ? &tool_format_anthropic : &tool_format_openai;

    int tool_parse_result = fmt->parse_tool_calls(
        response.data, &result->tool_calls, &result->tool_call_count);

    if (tool_parse_result != 0 || result->tool_call_count == 0) {
        if (content != NULL &&
            fmt->parse_tool_calls(content, &result->tool_calls,
                                  &result->tool_call_count) == 0 &&
            result->tool_call_count > 0) {
            LOG_DEBUG("Found %d tool calls in message content (custom format)",
                        result->tool_call_count);
        }
    }

    const char* text = result->parsed.response_content;
    char* stop_reason = response_stop_reason(response.data);
    *overflowed = api_is_context_overflow(
        NULL, stop_reason, (text != NULL && *text != '\0') || result->tool_call_count > 0);
    free(stop_reason);

    cleanup_response(&response);
    free(post_data);
    return 0;
}

int api_round_trip_execute(AgentSession* session, const char* user_message,
                           int max_tokens, const char* status_line,
                           LLMRoundTripResult* result) {
    if (session == NULL || result == NULL) {
        return -1;
    }

    int overflowed = 0;
    int rc = round_trip_once(session, user_message, max_tokens, status_line, result, &overflowed);
    if (!overflowed || !session_compact_for_overflow(session)) {
        return rc;
    }
    api_round_trip_cleanup(result);
    return round_trip_once(session, user_message,
                           session_response_token_budget(session, user_message),
                           status_line, result, &overflowed);
}

void api_round_trip_cleanup(LLMRoundTripResult* result) {
    if (result == NULL) {
        return;
    }

    cleanup_parsed_response(&result->parsed);

    if (result->tool_calls != NULL) {
        cleanup_tool_calls(result->tool_calls, result->tool_call_count);
        result->tool_calls = NULL;
        result->tool_call_count = 0;
    }
}
