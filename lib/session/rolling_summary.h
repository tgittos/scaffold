#ifndef ROLLING_SUMMARY_H
#define ROLLING_SUMMARY_H

#include "conversation_tracker.h"

#define ROLLING_SUMMARY_MAX_TOKENS 800
#define ROLLING_SUMMARY_TARGET_TOKENS 600

// Compaction thresholds as fractions of context window
#define COMPACTION_TRIGGER_THRESHOLD 0.75f   // Trigger when context reaches 75%
#define COMPACTION_TARGET_THRESHOLD 0.35f    // Trim down to 35% of context
#define CONTEXT_FULL_THRESHOLD 0.92f         // Context nearly full (above compaction trigger)

typedef struct {
    char* summary_text;
    int estimated_tokens;
    int messages_summarized;
    char* files_read;       // newline-separated, deduplicated; NULL when empty
    char* files_modified;   // newline-separated, deduplicated; NULL when empty
} RollingSummary;

void rolling_summary_init(RollingSummary* summary);
void rolling_summary_cleanup(RollingSummary* summary);

/* Add the paths that tool calls in messages read (read_file, search_files) or
 * modified (write_file, apply_patch) to the summary's cumulative lists. */
void rolling_summary_track_files(RollingSummary* summary,
                                 const ConversationMessage* messages,
                                 int message_count);

/* Summary text followed by "Files read:"/"Files modified:" lines, or NULL
 * when there is nothing to show. Caller frees. */
char* rolling_summary_render(const RollingSummary* summary);

/**
 * Generate or update a rolling summary of messages about to be trimmed.
 *
 * @param api_url The LLM API URL to use for summarization
 * @param api_key The API key for authentication
 * @param api_type The API type (0=OpenAI, 1=Anthropic, 2=Local)
 * @param model The model to use for summarization
 * @param messages The messages to summarize (oldest messages being trimmed)
 * @param message_count Number of messages to summarize
 * @param existing_summary Previous rolling summary to merge with (may be NULL)
 * @param out_summary Output: newly allocated summary text (caller must free)
 * @return 0 on success, -1 on failure
 */
int generate_rolling_summary(
    const char* api_url,
    const char* api_key,
    int api_type,
    const char* model,
    const ConversationMessage* messages,
    int message_count,
    const char* existing_summary,
    char** out_summary
);

#endif // ROLLING_SUMMARY_H
