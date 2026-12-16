#define LOG_MODULE     LOG_MOD_CONTEXT
#define LOG_MODULE_STR "context"
#include "../util/log.h"
#include "conversation_compactor.h"
#include "rolling_summary.h"
#include "token_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_PRESERVE_RECENT_MESSAGES 10
#define ESTIMATED_TOKENS_PER_MESSAGE 50
#define MIN_MESSAGES_FOR_SUMMARY 3

void compaction_config_init(CompactionConfig* config) {
    if (config == NULL) return;
    
    config->preserve_recent_messages = DEFAULT_PRESERVE_RECENT_MESSAGES;
    /* Default 8K context; callers with larger windows should reconfigure */
    config->background_threshold = (int)(8192 * COMPACTION_TRIGGER_THRESHOLD);
    config->summarize = 0;
}

int should_background_compact(const ConversationHistory* conversation,
                             const CompactionConfig* config,
                             int current_token_count) {
    if (conversation == NULL || config == NULL) {
        return 0;
    }
    
    if (conversation->count <= (size_t)config->preserve_recent_messages + 5) {
        return 0;
    }
    
    if (current_token_count >= config->background_threshold) {
        LOG_INFO("Background trimming triggered: %d tokens >= %d threshold",
                    current_token_count, config->background_threshold);
        return 1;
    }
    
    return 0;
}

/* Length of the oldest prefix that trim_conversation_for_tokens() will cut
 * into to reach target_tokens, counted the way it counts. */
static int estimate_messages_to_trim(const ConversationHistory* conversation,
                                     const TokenConfig* token_config,
                                     int target_tokens,
                                     const char* system_prompt) {
    if (conversation == NULL || token_config == NULL) return 0;

    int total = system_prompt ? estimate_token_count(system_prompt, token_config) : 0;
    for (size_t i = 0; i < conversation->count; i++) {
        total += estimate_token_count(conversation->data[i].content, token_config) + 10;
    }

    int removed = 0;
    size_t i = 0;
    while (i < conversation->count && removed < total - target_tokens) {
        if (conversation->data[i].role != NULL &&
            strcmp(conversation->data[i].role, "tool") != 0) {
            removed += estimate_token_count(conversation->data[i].content, token_config) + 10;
        }
        i++;
    }
    return (int)i;
}

/* Length of the longest prefix of the first `count` messages whose content
 * fits in `budget` tokens. */
static int messages_within_tokens(const ConversationHistory* conversation,
                                  const TokenConfig* token_config,
                                  int count, int budget) {
    int tokens = 0;
    int fit = 0;
    while (fit < count && (size_t)fit < conversation->count) {
        tokens += estimate_token_count(conversation->data[fit].content, token_config);
        if (tokens > budget) break;
        fit++;
    }
    return fit;
}

static int summarize_oldest(SessionData* session, int count) {
    if (session->config.api_url == NULL || session->config.model == NULL) {
        return -1;
    }
    LOG_INFO("Generating rolling summary for %d messages before trimming", count);

    char* new_summary = NULL;
    if (generate_rolling_summary(session->config.api_url, session->config.api_key,
                                 session->config.api_type, session->config.model,
                                 session->conversation.data, count,
                                 session->rolling_summary.summary_text, &new_summary) != 0 ||
        new_summary == NULL) {
        LOG_ERROR("Failed to generate rolling summary, proceeding with trim anyway");
        return -1;
    }

    free(session->rolling_summary.summary_text);
    session->rolling_summary.summary_text = new_summary;
    session->rolling_summary.messages_summarized += count;

    TokenConfig token_config;
    token_config_init(&token_config, session->config.context_window);
    session->rolling_summary.estimated_tokens = estimate_token_count(new_summary, &token_config);

    LOG_DEBUG("Rolling summary updated (%d total messages summarized, ~%d tokens)",
              session->rolling_summary.messages_summarized,
              session->rolling_summary.estimated_tokens);
    return 0;
}

int background_compact_conversation(SessionData* session,
                                   const CompactionConfig* config,
                                   CompactionResult* result) {
    if (session == NULL || config == NULL || result == NULL) {
        return COMPACT_ERROR;
    }

    memset(result, 0, sizeof(CompactionResult));

    TokenConfig token_config;
    token_config_init(&token_config, session->config.context_window);

    int current_tokens = 0;
    for (size_t i = 0; i < session->conversation.count; i++) {
        current_tokens += estimate_token_count(session->conversation.data[i].content, &token_config);
    }

    if (!should_background_compact(&session->conversation, config, current_tokens)) {
        return COMPACT_SUCCESS_NO_WORK;
    }

    LOG_INFO("Background conversation trimming (%d tokens >= %d threshold)",
                current_tokens, config->background_threshold);
    LOG_INFO("Removing oldest messages to maintain performance (full history preserved in vector DB)");

    int target_tokens = (int)(session->config.context_window * COMPACTION_TARGET_THRESHOLD);

    int messages_to_trim = estimate_messages_to_trim(
        &session->conversation,
        &token_config,
        target_tokens,
        session->config.system_prompt
    );

    rolling_summary_track_files(&session->rolling_summary,
                                session->conversation.data, messages_to_trim);

    int summarized = 0;
    if (messages_to_trim >= MIN_MESSAGES_FOR_SUMMARY) {
        summarized = summarize_oldest(session, messages_to_trim) == 0;
    }

    int messages_trimmed = trim_conversation_for_tokens(&session->conversation, &token_config, target_tokens, session->config.system_prompt);

    if (messages_trimmed > 0) {
        int tokens_saved = messages_trimmed * ESTIMATED_TOKENS_PER_MESSAGE;

        result->messages_trimmed = messages_trimmed;
        result->messages_after_trimming = session->conversation.count;
        result->tokens_saved = tokens_saved;
        result->summarized = summarized;

        LOG_DEBUG("Background trimming complete: removed %d messages (saved ~%d tokens)",
                    messages_trimmed, tokens_saved);
        LOG_DEBUG("Full conversation history remains available in vector database");

        LOG_DEBUG("Background trimming: removed %d messages, %d remaining",
                    messages_trimmed, (int)session->conversation.count);

        return COMPACT_SUCCESS_TRIMMED;
    }

    return COMPACT_SUCCESS_NO_WORK;
}

int compact_conversation(SessionData* session,
                        const CompactionConfig* config,
                        int target_token_count,
                        CompactionResult* result) {
    if (session == NULL || config == NULL || result == NULL) {
        return COMPACT_ERROR;
    }

    memset(result, 0, sizeof(CompactionResult));

    TokenConfig token_config;
    token_config_init(&token_config, session->config.context_window);

    int current_tokens = 0;
    for (size_t i = 0; i < session->conversation.count; i++) {
        current_tokens += estimate_token_count(session->conversation.data[i].content, &token_config);
    }

    if (current_tokens <= target_token_count) {
        return COMPACT_SUCCESS_NO_WORK;
    }

    LOG_INFO("Context window approaching limit (%d/%d tokens)", current_tokens, target_token_count);
    LOG_INFO("Trimming conversation to maintain performance (full history preserved in vector DB)");

    int messages_to_trim = estimate_messages_to_trim(&session->conversation, &token_config,
                                                     target_token_count,
                                                     session->config.system_prompt);
    rolling_summary_track_files(&session->rolling_summary, session->conversation.data,
                                messages_to_trim);

    /* The summary request must fit in the window it is relieving, so only the
     * oldest messages that fit in the target are summarized. */
    int summarized = 0;
    if (config->summarize) {
        int fit = messages_within_tokens(&session->conversation, &token_config,
                                         messages_to_trim, target_token_count);
        summarized = fit > 0 && summarize_oldest(session, fit) == 0;
    }

    int messages_trimmed = trim_conversation_for_tokens(&session->conversation, &token_config, target_token_count, session->config.system_prompt);

    if (messages_trimmed > 0) {
        int tokens_saved = messages_trimmed * ESTIMATED_TOKENS_PER_MESSAGE;

        result->messages_trimmed = messages_trimmed;
        result->messages_after_trimming = session->conversation.count;
        result->tokens_saved = tokens_saved;
        result->summarized = summarized;

        LOG_DEBUG("Emergency trimming complete: removed %d messages (saved ~%d tokens)",
                    messages_trimmed, tokens_saved);
        LOG_DEBUG("Full conversation history remains available in vector database");

        LOG_DEBUG("Emergency trimming: removed %d messages, %zu remaining",
                    messages_trimmed, session->conversation.count);

        return COMPACT_SUCCESS_TRIMMED;
    }

    return COMPACT_SUCCESS_NO_WORK;
}

int compact_conversation_to_recent(SessionData* session,
                                   const CompactionConfig* config,
                                   CompactionResult* result) {
    if (session == NULL || config == NULL || result == NULL) {
        return COMPACT_ERROR;
    }
    memset(result, 0, sizeof(CompactionResult));

    ConversationHistory* conversation = &session->conversation;
    int drop = (int)conversation->count - config->preserve_recent_messages;
    while (drop > 0 && conversation->data[drop].role != NULL &&
           strcmp(conversation->data[drop].role, "tool") == 0) {
        drop--;
    }
    if (drop <= 0) {
        return COMPACT_SUCCESS_NO_WORK;
    }

    rolling_summary_track_files(&session->rolling_summary, conversation->data, drop);
    result->summarized = summarize_oldest(session, drop) == 0;

    for (int i = 0; i < drop; i++) {
        free(conversation->data[i].role);
        free(conversation->data[i].content);
        free(conversation->data[i].tool_call_id);
        free(conversation->data[i].tool_name);
    }
    memmove(conversation->data, conversation->data + drop,
            (conversation->count - (size_t)drop) * sizeof(ConversationMessage));
    conversation->count -= (size_t)drop;

    result->messages_trimmed = drop;
    result->messages_after_trimming = (int)conversation->count;
    return COMPACT_SUCCESS_TRIMMED;
}

void cleanup_compaction_result(CompactionResult* result) {
    if (result == NULL) {
        return;
    }
    
    memset(result, 0, sizeof(CompactionResult));
}